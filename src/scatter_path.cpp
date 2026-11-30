#include "scatter_path.h"

#include <algorithm>
#include <cmath>

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/surface_tool.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>

#include "core/outline_edit.h"
#include "core/path_field.h"
#include "core/river_sim.h"
#include "scatter_editor_plugin.h"
#include <godot_cpp/classes/editor_undo_redo_manager.hpp>

#include <atomic>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include "terrain_scatter.h"

using namespace godot;

// P4: a running river simulation (worker thread) and what the main thread reads from it
struct ScatterPath::SimJob {
	sc::RiverSim sim;
	std::atomic<bool> cancel{ false };
	std::atomic<bool> done{ false };
	std::atomic<float> progress{ 0.f };
	std::atomic<float> time{ 0.f };
	float max_time = 900.f;
	int cells = 0;
	// confluences: the rivers simulated together (the first started it and finishes it), and per cell the nearest one
	std::vector<uint64_t> members;
	std::vector<String> signatures;
	std::vector<float> inflow;
	std::vector<int> owner; // nearest river per cell (spill, overflow)
	std::vector<int> mesh_owner; // the river whose mesh the cell goes to (a network's main river for all of it)
	std::vector<int> merged; // per member: the member whose mesh carries its water (-1 = its own)
};

void ScatterPath::set_curve_slot(Ref<Curve> &r_slot, const Ref<Curve> &p_value) {
	const Callable cb = callable_mp(this, &ScatterPath::on_sub_changed);
	if (r_slot.is_valid() && r_slot->is_connected("changed", cb)) r_slot->disconnect("changed", cb);
	r_slot = p_value;
	if (r_slot.is_valid() && !r_slot->is_connected("changed", cb)) r_slot->connect("changed", cb);
	notify_changed();
	update_gizmos();
}

// Road and River are starting points: picking one sets the depth and the downhill rule; everything stays editable.
void ScatterPath::set_path_mode(int v) {
	v = std::min(2, std::max(0, v));
	if (v == path_mode) return;
	path_mode = v;
	if (v == 0) {
		depth = 0.f;
		downhill = false;
	} else if (v == 1) {
		if (depth <= 0.f) depth = 1.5f;
		downhill = true;
		height_mode = 0;
		if (steep_narrowing <= 0.f) steep_narrowing = 0.5f; // P5: rapids on steep stretches
		// bed_steps stays as it is (off by default): a stepped bed is opt-in
	}
	notify_property_list_changed();
	notify_changed();
	update_gizmos();
}

void ScatterPath::set_height_mode(int v) {
	height_mode = std::min(1, std::max(0, v));
	notify_property_list_changed();
	if (height_mode == 0) drape_on_terrain();
	if (is_inside_tree() && get_curve().is_valid()) set_curve_data(get_curve_data()); // P2: Auto handles flat or 3D (notifies)
	else notify_changed();
}

float ScatterPath::width_at(float p_t) const {
	if (width_curve.is_null() || width_curve->get_point_count() == 0) return 1.f;
	const float a = width_curve->get_min_domain(), b = width_curve->get_max_domain();
	return std::min(10.f, std::max(0.f, (float)width_curve->sample_baked(a + (b - a) * std::min(1.f, std::max(0.f, p_t)))));
}

float ScatterPath::get_bounds_margin() const {
	float m = 1.f;
	if (width_curve.is_valid() && width_curve->get_point_count() > 0) {
		for (int i = 0; i <= 16; i++) m = std::max(m, width_at(i / 16.f));
	}
	float extra = std::max(0.f, std::max(width_random_min, width_random_max));
	float po = 0.f;
	for (int i = 0; i < point_width_offsets.size(); i++) po = std::max(po, (float)point_width_offsets[i]);
	return 0.5f * (width * m + po + extra) + shoulder_width + clearance + edge_noise + 0.5f * center_falloff + get_slope_reach() + 1.f;
}

float ScatterPath::get_slope_reach() const {
	if (bank_angle <= 0.f) return 0.f;
	// enough for the deepest cut the path allows (max_cut + depth) plus a margin, at the bank angle; at most 40 m
	const float t = std::tan(std::min(89.f, bank_angle) * 0.017453293f);
	float deepest = 0.f; // P8
	for (int i = 0; i < point_depth_offsets.size(); i++) deepest = std::max(deepest, (float)point_depth_offsets[i]);
	float steps = 0.f; // a stepped reach cuts up to a fall's height, and its pool deeper
	if (uses_bed_steps()) {
		steps = std::max(0.f, step_max_height) * (1.f + std::max(0.f, step_pool_depth));
		const Ref<Curve3D> c = get_curve();
		for (int i = 0; c.is_valid() && i < c->get_point_count(); i++)
			if (get_point_step(i) == STEP_MODE_FALL) steps = std::max(steps, get_point_step_value_used(i, STEP_VALUE_HEIGHT) + get_point_step_value_used(i, STEP_VALUE_POOL_DEPTH));
	}
	return std::min(40.f, (std::max(0.f, max_cut) + std::fabs(depth) + deepest + steps + 2.f) / std::max(0.02f, t));
}

void ScatterPath::set_width_random_scale(float v) {
	width_random_scale = std::max(0.5f, v);
	notify_changed();
	update_gizmos();
}

void ScatterPath::set_point_width_offsets(const PackedFloat32Array &v) {
	point_width_offsets = v;
	notify_changed();
	update_gizmos();
}

float ScatterPath::get_point_width_offset(int p_index) const {
	return p_index >= 0 && p_index < point_width_offsets.size() ? (float)point_width_offsets[p_index] : 0.f;
}

void ScatterPath::set_point_width_offset(int p_index, float p_offset) {
	if (p_index < 0) return;
	if (point_width_offsets.size() <= p_index) {
		const int old = point_width_offsets.size();
		point_width_offsets.resize(p_index + 1);
		for (int i = old; i <= p_index; i++) point_width_offsets.set(i, 0.f);
	}
	point_width_offsets.set(p_index, p_offset);
	notify_changed();
	update_gizmos();
}

Array ScatterPath::get_curve_data() const {
	Array a = TerrainArea::get_curve_data();
	PackedFloat32Array w;
	PackedInt32Array m;
	const Ref<Curve3D> c = get_curve();
	const int n = c.is_valid() ? (int)c->get_point_count() : 0;
	w.resize(n);
	m.resize(n);
	for (int i = 0; i < n; i++) {
		w.set(i, get_point_width_offset(i));
		m.set(i, get_point_handle_mode(i));
	}
	a.push_back(w);
	a.push_back(m); // P2
	PackedFloat32Array dep; // P8
	dep.resize(n);
	for (int i = 0; i < n; i++) dep.set(i, get_point_depth_offset(i));
	a.push_back(dep);
	PackedInt32Array stp; // stepped bed: Auto / Fall / No fall per point, and a Fall's height and pool
	stp.resize(n);
	for (int i = 0; i < n; i++) stp.set(i, get_point_step(i));
	a.push_back(stp);
	for (int w = STEP_VALUE_HEIGHT; w <= STEP_VALUE_POOL_LENGTH; w++) {
		PackedFloat32Array v;
		v.resize(n);
		for (int i = 0; i < n; i++) v.set(i, get_point_step_value(i, w));
		a.push_back(v);
	}
	return a;
}

float ScatterPath::get_point_depth_offset(int p_index) const {
	return p_index >= 0 && p_index < point_depth_offsets.size() ? (float)point_depth_offsets[p_index] : 0.f;
}

void ScatterPath::set_point_depth_offset(int p_index, float p_offset) {
	if (p_index < 0) return;
	if (point_depth_offsets.size() <= p_index) {
		const int old = point_depth_offsets.size();
		point_depth_offsets.resize(p_index + 1);
		for (int i = old; i <= p_index; i++) point_depth_offsets.set(i, 0.f);
	}
	point_depth_offsets.set(p_index, p_offset);
	notify_changed();
	update_gizmos();
}

void ScatterPath::set_point_depth_offsets(const PackedFloat32Array &v) {
	point_depth_offsets = v;
	notify_changed();
	update_gizmos();
}

std::vector<float> ScatterPath::blend_point_values(const PackedFloat32Array &p_values, int p_count) const {
	std::vector<float> out(std::max(0, p_count), 0.f);
	Ref<Curve3D> c = get_curve();
	if (p_count <= 0 || c.is_null() || c->get_point_count() < 2) return out;
	const int pc = (int)c->get_point_count();
	bool any = false;
	for (int i = 0; i < pc && i < p_values.size(); i++) any = any || p_values[i] != 0.f;
	if (!any) return out;
	auto val = [&](int i) { return i < p_values.size() ? (float)p_values[i] : 0.f; };
	const float len = (float)c->get_baked_length();
	std::vector<float> offs(pc, 0.f);
	for (int i = 0; i < pc; i++) {
		offs[i] = i == 0 ? 0.f : (i == pc - 1 ? len : (float)c->get_closest_offset(c->get_point_position(i)));
		if (i > 0) offs[i] = std::max(offs[i], offs[i - 1]);
	}
	int seg = 0;
	for (int k = 0; k < p_count; k++) {
		const float d = p_count > 1 ? len * (float)k / (float)(p_count - 1) : 0.f;
		while (seg < pc - 2 && d > offs[seg + 1]) seg++;
		const float span = offs[seg + 1] - offs[seg];
		float u = span > 1e-5f ? std::min(1.f, std::max(0.f, (d - offs[seg]) / span)) : 0.f;
		u = u * u * (3.f - 2.f * u);
		out[k] = val(seg) + (val(seg + 1) - val(seg)) * u;
	}
	return out;
}

std::vector<float> ScatterPath::depth_offsets_along(int p_count) const {
	return blend_point_values(point_depth_offsets, p_count);
}

std::vector<float> ScatterPath::bed_offsets_along(int p_count) const {
	std::vector<float> out = depth_offsets_along(p_count);
	const int m = (int)step_pools.size();
	if (!uses_bed_steps() || m < 2 || p_count < 1) return out;
	for (int k = 0; k < p_count; k++) { // the pools were made on the 1 m centre line: the same length, other spacing
		const float f = p_count > 1 ? (float)k / (float)(p_count - 1) * (float)(m - 1) : 0.f;
		const int a = std::min(m - 2, (int)f);
		const float u = f - (float)a;
		out[k] += step_pools[a] + (step_pools[a + 1] - step_pools[a]) * u;
	}
	return out;
}

int ScatterPath::get_point_step(int p_index) const {
	return p_index >= 0 && p_index < point_steps.size() ? std::min(2, std::max(0, (int)point_steps[p_index])) : STEP_MODE_AUTO;
}

void ScatterPath::set_point_step(int p_index, int p_mode) {
	if (p_index < 0) return;
	if (point_steps.size() <= p_index) {
		const int old = point_steps.size();
		point_steps.resize(p_index + 1);
		for (int i = old; i <= p_index; i++) point_steps.set(i, 0);
	}
	point_steps.set(p_index, std::min(2, std::max(0, p_mode)));
	notify_changed();
	update_gizmos();
}

void ScatterPath::set_point_steps(const PackedInt32Array &v) {
	point_steps = v;
	notify_changed();
	update_gizmos();
}

PackedFloat32Array &ScatterPath::step_values(int p_which) {
	return p_which == STEP_VALUE_POOL_DEPTH ? point_pool_depths : (p_which == STEP_VALUE_POOL_LENGTH ? point_pool_lengths : point_fall_heights);
}

float ScatterPath::get_point_step_value(int p_index, int p_which) const {
	const PackedFloat32Array &v = const_cast<ScatterPath *>(this)->step_values(p_which);
	return p_index >= 0 && p_index < v.size() ? (float)v[p_index] : -1.f;
}

void ScatterPath::set_point_step_value(int p_index, int p_which, float p_value) {
	if (p_index < 0 || !std::isfinite(p_value)) return;
	PackedFloat32Array &v = step_values(p_which);
	if (v.size() <= p_index) {
		const int old = v.size();
		v.resize(p_index + 1);
		for (int i = old; i <= p_index; i++) v.set(i, -1.f);
	}
	v.set(p_index, p_value < 0.f ? -1.f : p_value);
	notify_changed();
	update_gizmos();
}

float ScatterPath::get_point_step_value_used(int p_index, int p_which) const {
	const float v = get_point_step_value(p_index, p_which);
	if (v >= 0.f) return v;
	if (p_which == STEP_VALUE_HEIGHT) return std::max(0.05f, step_max_height);
	if (p_which == STEP_VALUE_POOL_DEPTH) return std::max(0.f, step_pool_depth) * get_point_step_value_used(p_index, STEP_VALUE_HEIGHT);
	return std::max(2.f, 0.75f * std::max(1.f, width + get_point_width_offset(p_index))); // the pool: about the river's width
}

#define SP_STEP_ARRAY(N)                                       \
	void ScatterPath::set_##N(const PackedFloat32Array &v) { \
		N = v;                                               \
		notify_changed();                                    \
		update_gizmos();                                     \
	}
SP_STEP_ARRAY(point_fall_heights)
SP_STEP_ARRAY(point_pool_depths)
SP_STEP_ARRAY(point_pool_lengths)
#undef SP_STEP_ARRAY

// The centre-line sample nearest each curve point (p_count samples, as get_centerline).
std::vector<int> ScatterPath::point_samples(int p_count) const {
	Ref<Curve3D> c = get_curve();
	if (p_count < 2 || c.is_null() || c->get_point_count() < 2) return {};
	const int pc = (int)c->get_point_count();
	const float len = (float)c->get_baked_length();
	std::vector<int> at(pc, 0);
	for (int i = 0; i < pc; i++) {
		const float o = i == 0 ? 0.f : (i == pc - 1 ? len : (float)c->get_closest_offset(c->get_point_position(i)));
		at[i] = std::min(p_count - 1, std::max(0, (int)std::lround(len > 1e-4f ? o / len * (float)(p_count - 1) : 0.f)));
		if (i > 0) at[i] = std::max(at[i], at[i - 1]);
	}
	return at;
}

std::vector<uint8_t> ScatterPath::step_flags_along(int p_count) const {
	std::vector<uint8_t> f(std::max(0, p_count), sc::STEP_AUTO);
	const std::vector<int> at = point_samples(p_count);
	const int pc = (int)at.size();
	for (int i = 0; i < pc; i++) { // No fall: half way to each neighbour
		if (get_point_step(i) != STEP_MODE_NONE) continue;
		const int a = i > 0 ? (at[i - 1] + at[i]) / 2 : 0, b = i + 1 < pc ? (at[i] + at[i + 1]) / 2 : p_count - 1;
		for (int k = a; k <= b; k++) f[k] = sc::STEP_NONE;
	}
	return f;
}

std::vector<sc::StepMark> ScatterPath::step_marks_along(int p_count) const {
	std::vector<sc::StepMark> marks;
	const std::vector<int> at = point_samples(p_count);
	for (int i = 0; i + 1 < (int)at.size(); i++) { // the last point is the mouth: nothing below it to fall to
		if (get_point_step(i) != STEP_MODE_FALL) continue;
		sc::StepMark m;
		m.i = std::min(p_count - 2, at[i]);
		m.height = get_point_step_value_used(i, STEP_VALUE_HEIGHT);
		m.pool_depth = get_point_step_value_used(i, STEP_VALUE_POOL_DEPTH);
		m.pool_length = get_point_step_value_used(i, STEP_VALUE_POOL_LENGTH);
		marks.push_back(m);
	}
	return marks;
}

void ScatterPath::step_params(float p_mean_width, float &r_slope, float &r_max, float &r_min, float &r_spacing, float &r_pool, float &r_pool_len) const {
	r_slope = std::max(0.f, step_reach_slope) * 0.01f;
	r_max = std::max(0.05f, step_max_height);
	r_min = std::min(r_max, std::max(0.f, step_min_height));
	r_spacing = step_spacing > 0.f ? step_spacing : 3.f * std::max(1.f, p_mean_width); // step-pool streams: 2-4 widths
	r_pool = std::max(0.f, step_pool_depth);
	r_pool_len = std::max(2.f, 0.75f * std::max(1.f, p_mean_width));
}

void ScatterPath::store_step_result(const std::vector<float> &p_pools, const PackedVector3Array &p_marks, const PackedFloat32Array &p_heights) const {
	step_pools = p_pools;
	if (p_marks != step_fall_marks) {
		step_fall_marks = p_marks;
		step_fall_heights = p_heights;
		const_cast<ScatterPath *>(this)->update_gizmos();
	} else {
		step_fall_heights = p_heights;
	}
}

int ScatterPath::get_point_handle_mode(int p_index) const {
	if (p_index >= 0 && p_index < point_handle_modes.size()) return std::min(3, std::max(0, (int)point_handle_modes[p_index]));
	const Ref<Curve3D> c = get_curve();
	if (c.is_null() || p_index < 0 || p_index >= c->get_point_count()) return HANDLE_SHARP;
	const bool smooth = c->get_point_in(p_index).length_squared() > 1e-8f || c->get_point_out(p_index).length_squared() > 1e-8f;
	return smooth ? HANDLE_ALIGNED : HANDLE_SHARP;
}

void ScatterPath::set_point_handle_modes(const PackedInt32Array &v) {
	point_handle_modes = v;
	update_gizmos();
}

void ScatterPath::auto_tangent(const PackedVector3Array &p_pos, int p_index, bool p_flat, Vector3 &r_in, Vector3 &r_out) {
	r_in = r_out = Vector3();
	const int n = p_pos.size();
	if (n < 2 || p_index < 0 || p_index >= n) return;
	const Vector3 prev = p_pos[std::max(0, p_index - 1)], next = p_pos[std::min(n - 1, p_index + 1)], p = p_pos[p_index];
	auto flat = [&](Vector3 v) {
		if (p_flat) v.y = 0.f;
		return v;
	};
	Vector3 dir = flat(next - prev);
	if (dir.length() < 1e-6f) return;
	dir = dir.normalized();
	float lo = flat(next - p).length() / 3.f, li = flat(p - prev).length() / 3.f;
	if (p_index == 0) li = lo; // the end points: one neighbour, same length both sides (only one side shapes the curve)
	if (p_index == n - 1) lo = li;
	r_out = dir * lo;
	r_in = -dir * li;
}

void ScatterPath::set_curve_data(const Array &p_data) {
	if (p_data.size() > 3) point_width_offsets = p_data[3]; // set first: the base re-scatters once at its end
	if (p_data.size() > 4) point_handle_modes = p_data[4];
	if (p_data.size() > 5) point_depth_offsets = p_data[5]; // P8
	if (p_data.size() > 6) point_steps = p_data[6];
	if (p_data.size() > 7) point_fall_heights = p_data[7];
	if (p_data.size() > 8) point_pool_depths = p_data[8];
	if (p_data.size() > 9) point_pool_lengths = p_data[9];
	Array d = p_data;
	if (p_data.size() >= 3) {
		// P2: Auto points follow their neighbours, so dragging one point bends the curve smoothly around it
		const PackedVector3Array pos = p_data[0];
		PackedVector3Array in = p_data[1], out = p_data[2];
		bool any = false;
		for (int i = 0; i < pos.size() && i < in.size() && i < out.size(); i++) {
			const int mode = i < point_handle_modes.size() ? (int)point_handle_modes[i] : -1;
			if (mode == HANDLE_SHARP) {
				in.set(i, Vector3());
				out.set(i, Vector3());
				any = true;
			} else if (mode == HANDLE_AUTO) {
				Vector3 ti, to;
				auto_tangent(pos, i, flat_tangents(), ti, to);
				in.set(i, ti);
				out.set(i, to);
				any = true;
			}
		}
		if (any) {
			d = p_data.duplicate();
			d[1] = in;
			d[2] = out;
		}
	}
	TerrainArea::set_curve_data(d);
	update_gizmos();
}

void ScatterPath::on_shape_reset() {
	// P2: a new path is a smooth curve with handles you can grab
	Ref<Curve3D> c = get_curve();
	if (c.is_null()) return;
	const int n = (int)c->get_point_count();
	PackedVector3Array pos;
	for (int i = 0; i < n; i++) pos.push_back(c->get_point_position(i));
	point_handle_modes.resize(n);
	for (int i = 0; i < n; i++) {
		point_handle_modes.set(i, HANDLE_AUTO);
		Vector3 ti, to;
		auto_tangent(pos, i, flat_tangents(), ti, to);
		c->set_point_in(i, ti);
		c->set_point_out(i, to);
	}
}

static inline uint64_t sp_mix(uint64_t x) {
	x += 0x9E3779B97F4A7C15ull;
	x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
	x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
	return x ^ (x >> 31);
}

// 0..1, smooth along p_x (value noise with smoothstep between integer knots)
static float sp_noise1(uint64_t p_seed, float p_x) {
	const float f = std::floor(p_x);
	const int64_t i = (int64_t)f;
	auto knot = [&](int64_t k) { return (float)(sp_mix(p_seed ^ (uint64_t)k * 0xD1B54A32D192ED03ull) >> 40) / (float)(1ull << 24); };
	float u = p_x - f;
	u = u * u * (3.f - 2.f * u);
	return knot(i) + (knot(i + 1) - knot(i)) * u;
}

std::vector<float> ScatterPath::widths_along(int p_count) const {
	std::vector<float> out;
	if (p_count <= 0) return out;
	out.assign(p_count, std::max(0.1f, width));
	Ref<Curve3D> c = get_curve();
	if (c.is_null() || c->get_point_count() < 2) return out;
	const float len = (float)c->get_baked_length();
	const int pc = (int)c->get_point_count();
	// where each point sits along the line (metres), never going backwards
	std::vector<float> offs(pc, 0.f);
	bool any_offset = false;
	for (int i = 0; i < pc; i++) {
		offs[i] = i == 0 ? 0.f : (i == pc - 1 ? len : (float)c->get_closest_offset(c->get_point_position(i)));
		if (i > 0) offs[i] = std::max(offs[i], offs[i - 1]);
		any_offset = any_offset || get_point_width_offset(i) != 0.f;
	}
	const bool random = width_random_min != 0.f || width_random_max != 0.f;
	const uint64_t seed = sp_mix((uint64_t)(int64_t)width_random_seed ^ ((uint64_t)String(get_name()).hash() << 32));
	int seg = 0;
	for (int k = 0; k < p_count; k++) {
		const float t = p_count > 1 ? (float)k / (float)(p_count - 1) : 0.f;
		const float d = len * t;
		float w = width * width_at(t);
		if (any_offset) {
			while (seg < pc - 2 && d > offs[seg + 1]) seg++;
			const float span = offs[seg + 1] - offs[seg];
			float u = span > 1e-5f ? std::min(1.f, std::max(0.f, (d - offs[seg]) / span)) : 0.f;
			u = u * u * (3.f - 2.f * u); // eases into each point, so the point's width is reached exactly there
			w += get_point_width_offset(seg) + (get_point_width_offset(seg + 1) - get_point_width_offset(seg)) * u;
		}
		if (random) w += width_random_min + (width_random_max - width_random_min) * sp_noise1(seed, d / std::max(0.5f, width_random_scale));
		out[k] = std::max(0.1f, w);
	}
	if (steep_narrowing > 0.f && p_count >= 3) { // P5: narrower where the line is steep (the curve's own height: draped or set)
		std::vector<float> xs(p_count), ys(p_count), zs(p_count);
		for (int k = 0; k < p_count; k++) {
			const Vector3 q = c->sample_baked(len * (float)k / (float)(p_count - 1), true);
			xs[k] = q.x;
			ys[k] = q.y;
			zs[k] = q.z;
		}
		const int win = std::max(1, (int)std::lround(3.f * (float)(p_count - 1) / std::max(1.f, len))); // about +-3 m
		const std::vector<float> f = sc::steep_width_factors(xs, ys, zs, steep_narrowing, win);
		for (int k = 0; k < p_count; k++) out[k] = std::max(0.1f, out[k] * f[k]);
	}
	return out;
}

bool ScatterPath::point_frame(int p_index, Vector3 &r_world, Vector2 &r_normal, float &r_width) const {
	Ref<Curve3D> c = get_curve();
	if (c.is_null() || p_index < 0 || p_index >= c->get_point_count() || c->get_point_count() < 2) return false;
	const Transform3D xf = is_inside_tree() ? get_global_transform() : get_transform();
	const float len = (float)c->get_baked_length();
	if (len <= 1e-4f) return false;
	const int pc = (int)c->get_point_count();
	const float d = p_index == 0 ? 0.f : (p_index == pc - 1 ? len : (float)c->get_closest_offset(c->get_point_position(p_index)));
	const Vector3 a = xf.xform(c->sample_baked(std::max(0.f, d - 0.5f), true)), b = xf.xform(c->sample_baked(std::min(len, d + 0.5f), true));
	Vector2 dir(b.x - a.x, b.z - a.z);
	if (dir.length() < 1e-6f) return false;
	dir = dir.normalized();
	r_normal = Vector2(-dir.y, dir.x);
	r_world = xf.xform(c->get_point_position(p_index));
	// the same sampling as the carve, so the knob sits exactly on the drawn edge
	const int n = std::max(2, std::min(20000, (int)std::ceil(len) + 1));
	const std::vector<float> w = widths_along(n);
	const float f = d / len * (float)(n - 1);
	const int i0 = std::min(n - 2, (int)f);
	r_width = w[i0] + (w[i0 + 1] - w[i0]) * (f - (float)i0);
	return true;
}

PackedVector3Array ScatterPath::get_centerline(float p_spacing) const {
	PackedVector3Array out;
	Ref<Curve3D> c = get_curve();
	if (c.is_null() || c->get_point_count() < 2) return out;
	const Transform3D xf = is_inside_tree() ? get_global_transform() : get_transform();
	const float len = (float)c->get_baked_length();
	if (len <= 1e-4f) return out;
	const int n = std::max(2, std::min(20000, (int)std::ceil(len / std::max(0.1f, p_spacing)) + 1));
	for (int i = 0; i < n; i++) out.push_back(xf.xform(c->sample_baked(len * (float)i / (float)(n - 1), true)));
	return out;
}

float ScatterPath::get_length() const {
	const PackedVector3Array cl = get_centerline(1.f);
	float l = 0.f;
	for (int i = 1; i < cl.size(); i++) l += Vector2(cl[i].x - cl[i - 1].x, cl[i].z - cl[i - 1].z).length();
	return l;
}

Dictionary ScatterPath::get_cross_section_at(float p_offset) const {
	Dictionary d;
	const PackedVector3Array cl = get_centerline(0.5f);
	if (cl.size() < 2) return d;
	float acc = 0.f;
	int i = 1;
	for (; i < cl.size(); i++) {
		const float seg = Vector2(cl[i].x - cl[i - 1].x, cl[i].z - cl[i - 1].z).length();
		if (acc + seg >= p_offset || i == cl.size() - 1) {
			const float u = seg > 1e-6f ? std::min(1.f, std::max(0.f, (p_offset - acc) / seg)) : 0.f;
			Vector3 p = cl[i - 1].lerp(cl[i], u);
			Vector3 tan = cl[i] - cl[i - 1];
			tan.y = 0.f;
			TerrainScatter *ts = get_scatter();
			const float h = ts ? ts->get_terrain_height(p) : NAN;
			if (std::isfinite(h)) p.y = h;
			const std::vector<float> ws = widths_along((int)cl.size());
			d["position"] = p;
			d["tangent"] = tan.normalized();
			d["half_width"] = 0.5f * (ws[i - 1] + (ws[i] - ws[i - 1]) * u);
			d["shoulder_width"] = shoulder_width;
			d["depth"] = depth;
			return d;
		}
		acc += seg;
	}
	return d;
}

void ScatterPath::get_draped_edges(float p_spacing, PackedVector3Array &r_left, PackedVector3Array &r_right) const {
	r_left.clear();
	r_right.clear();
	const PackedVector3Array cl = get_centerline(p_spacing);
	const float fallback = is_inside_tree() ? get_global_position().y : get_position().y;
	const std::vector<float> ws = widths_along((int)cl.size());
	for (int i = 0; i < cl.size(); i++) {
		const Vector3 a = cl[std::max(0, i - 1)], b = cl[std::min((int)cl.size() - 1, i + 1)];
		Vector2 dir(b.x - a.x, b.z - a.z);
		if (dir.length() < 1e-6f) continue;
		dir = dir.normalized();
		const Vector2 nrm(-dir.y, dir.x);
		const float hw = 0.5f * ws[i];
		const Vector2 l(cl[i].x + nrm.x * hw, cl[i].z + nrm.y * hw), r(cl[i].x - nrm.x * hw, cl[i].z - nrm.y * hw);
		const bool own = height_mode == 1; // the path's own heights: the edges are level with the centre line
		r_left.push_back(Vector3(l.x, own ? cl[i].y : draped_height(l.x, l.y, fallback), l.y));
		r_right.push_back(Vector3(r.x, own ? cl[i].y : draped_height(r.x, r.y, fallback), r.y));
	}
}

// ------------------------------------------------------------------ E1: road / water surface mesh
void ScatterPath::_notification(int p_what) {
	if (p_what == NOTIFICATION_PROCESS) { // P4: a simulation is running; pick its result up on the main thread
		if (sim_job && sim_job->done.load()) finish_simulation();
		return;
	}
	if (p_what == NOTIFICATION_EXIT_TREE) {
		free_mesh_instance(); // out of the world (it is made again on entering)
		if (sim_job) { // removed while simulating: stop it (the river that runs it waits and frees the others)
			std::shared_ptr<SimJob> job = sim_job;
			job->cancel.store(true);
			if (sim_task >= 0) {
				WorkerThreadPool::get_singleton()->wait_for_task_completion(sim_task);
				for (uint64_t id : job->members)
					if (ScatterPath *p = Object::cast_to<ScatterPath>(UtilityFunctions::instance_from_id((int64_t)id))) p->sim_job.reset();
			}
			sim_job.reset();
			sim_task = -1;
			set_process(false);
		}
		return;
	}
	if (p_what == NOTIFICATION_ENTER_TREE && is_node_ready()) { // moved in the tree, or the scene came back
		ensure_mesh_node();
		show_mesh();
		return;
	}
	if (p_what == NOTIFICATION_VISIBILITY_CHANGED) { // hiding the path hides its mesh
		show_mesh();
		return;
	}
	if (p_what == NOTIFICATION_READY) {
		ensure_mesh_node();
		show_mesh();
		// nothing saved yet (older scene or a new path): build it once the terrain is loaded
		if (mesh_type != 0 && surface_mesh.is_null() && Engine::get_singleton()->is_editor_hint()) call_deferred("rebuild_surface_mesh");
		else if (mesh_type == 2 && Engine::get_singleton()->is_editor_hint()) call_deferred("compute_bank_report"); // P6, once the terrain is loaded
	}
}

void ScatterPath::ensure_mesh_node() {
	if (mesh_instance.is_valid() || !is_inside_tree()) return;
	RenderingServer *rs = RenderingServer::get_singleton();
	Ref<World3D> world = get_world_3d();
	if (!rs || world.is_null()) return;
	mesh_instance = rs->instance_create();
	rs->instance_set_scenario(mesh_instance, world->get_scenario());
	rs->instance_set_transform(mesh_instance, Transform3D()); // the vertices are in world space
	rs->instance_attach_object_instance_id(mesh_instance, get_instance_id()); // clicking the water or road selects this path
}

void ScatterPath::free_mesh_instance() {
	if (!mesh_instance.is_valid()) return;
	if (RenderingServer *rs = RenderingServer::get_singleton()) rs->free_rid(mesh_instance);
	mesh_instance = RID();
}

void ScatterPath::show_mesh() {
	if (!mesh_instance.is_valid()) return;
	RenderingServer *rs = RenderingServer::get_singleton();
	const bool on = mesh_type != 0 && get_enabled() && surface_mesh.is_valid();
	rs->instance_set_base(mesh_instance, on ? surface_mesh->get_rid() : RID());
	rs->instance_geometry_set_cast_shadows_setting(mesh_instance, mesh_cast_shadows ? RenderingServer::SHADOW_CASTING_SETTING_ON : RenderingServer::SHADOW_CASTING_SETTING_OFF);
	rs->instance_set_visible(mesh_instance, on && is_visible_in_tree());
	push_water_params();
}

// P3: colour presets for the water shader: absorption per metre (r, g, b), scattered colour (sRGB), turbidity
namespace {
struct WaterPreset {
	Vector3 absorption;
	Color scatter;
	float turbidity;
};
const WaterPreset WATER_PRESETS[] = {
	{ Vector3(0.42f, 0.11f, 0.075f), Color(0.035f, 0.11f, 0.095f), 0.8f }, // 0 (material: not used)
	{ Vector3(0.45f, 0.06f, 0.035f), Color(0.02f, 0.08f, 0.075f), 0.15f }, // 1 Clear stream: only red goes, you see far
	{ Vector3(0.6f, 0.12f, 0.08f), Color(0.07f, 0.28f, 0.3f), 1.3f }, // 2 Turquoise: glacial rock flour scatters blue-green
	{ Vector3(0.45f, 0.14f, 0.2f), Color(0.04f, 0.13f, 0.06f), 0.9f }, // 3 Green river: algae take some blue
	{ Vector3(0.35f, 0.65f, 1.3f), Color(0.06f, 0.035f, 0.012f), 0.5f }, // 4 Dark forest creek: tannins take the blue (tea-brown)
	{ Vector3(0.5f, 0.7f, 1.0f), Color(0.3f, 0.22f, 0.12f), 3.f }, // 5 Muddy: silt scatters brown, you see little
};
} // namespace

void ScatterPath::push_water_params() {
	if (!mesh_instance.is_valid() || mesh_type != 2) return;
	// only for a material that uses this addon's water shader (its instance uniforms); other materials are left alone
	Ref<Material> mat = surface_mesh.is_valid() && surface_mesh->get_surface_count() > 0 ? surface_mesh->surface_get_material(0) : Ref<Material>();
	Ref<ShaderMaterial> sm = mat;
	if (sm.is_null() || sm->get_shader().is_null() || !sm->get_shader()->get_code().contains("flow_speed_mult")) return;
	RenderingServer *rs = RenderingServer::get_singleton();
	auto set = [&](const char *p_name, const Variant &p_value) { rs->instance_geometry_set_shader_parameter(mesh_instance, p_name, p_value); };
	set("flow_speed_mult", water_flow_speed);
	set("flow_turn", water_flow_turn);
	set("wave_strength_mult", water_wave_strength);
	set("wave_size_mult", water_wave_size);
	set("foam_mult", water_foam);
	set("rapids_mult", water_rapids);
	set("refraction_mult", water_refraction);
	set("reflectivity_mult", water_reflectivity);
	set("caustics_mult", water_caustics);
	set("shore_mult", water_shore_softness);
	if (water_preset == 0) { // the material's colour
		set("river_absorption", Vector3(-1.f, -1.f, -1.f));
		set("river_scatter", Vector3(-1.f, -1.f, -1.f));
		set("river_turbidity", -1.f);
	} else {
		const Color lin = water_scatter_color.srgb_to_linear(); // the shader's instance value is linear
		set("river_absorption", Vector3(std::max(0.f, water_absorption.x), std::max(0.f, water_absorption.y), std::max(0.f, water_absorption.z)));
		set("river_scatter", Vector3(lin.r, lin.g, lin.b));
		set("river_turbidity", std::max(0.f, water_turbidity));
	}
}

void ScatterPath::set_water_preset(int v) {
	v = std::min(6, std::max(0, v));
	water_preset = v;
	if (v >= 1 && v <= 5) { // fill the custom values from the preset, so switching to Custom starts from it
		water_absorption = WATER_PRESETS[v].absorption;
		water_scatter_color = WATER_PRESETS[v].scatter;
		water_turbidity = WATER_PRESETS[v].turbidity;
	}
	notify_property_list_changed();
	push_water_params();
}

void ScatterPath::set_water_flow_direction(int v) {
	water_flow_direction = std::min(1, std::max(0, v));
	on_mesh_setting_changed(); // the direction is in the mesh
}

void ScatterPath::on_mesh_setting_changed() {
	if (is_inside_tree() && Engine::get_singleton()->is_editor_hint()) rebuild_surface_mesh(); // the terrain is unchanged: no re-scatter
	else show_mesh();
}

void ScatterPath::set_mesh_type(int v) {
	v = std::min(2, std::max(0, v));
	if (v == mesh_type) return;
	mesh_type = v;
	// starting points, like path_mode (a saved mesh_cast_shadows loads after this and wins)
	if (v == 2) mesh_cast_shadows = false; // water usually casts no shadow
	if (v == 1) mesh_cast_shadows = true;
	notify_property_list_changed();
	on_mesh_setting_changed();
}

void ScatterPath::set_mesh_material(const Ref<Material> &v) {
	mesh_material = v;
	if (surface_mesh.is_valid() && surface_mesh->get_surface_count() > 0) {
		surface_mesh->surface_set_material(0, surface_material());
		show_mesh();
	} else {
		on_mesh_setting_changed();
	}
}

void ScatterPath::set_surface_mesh(const Ref<ArrayMesh> &v) {
	surface_mesh = v;
	show_mesh();
}

// The material for the surface mesh: yours, or the default (the addon's river shader for water, plain grey for roads).
Ref<Material> ScatterPath::surface_material() {
	if (mesh_material.is_valid()) return mesh_material;
	if (mesh_type <= 0 || mesh_type > 2) return Ref<Material>();
	const bool water = mesh_type == 2;
	if (default_material[mesh_type].is_null()) {
		static const char *WATER_PATH = "res://addons/terrain3d_scatter/materials/river_water.tres";
		if (water && ResourceLoader::get_singleton()->exists(WATER_PATH)) {
			// the river shader that ships with the addon (absorption, refraction, flowing waves, foam, caustics)
			Ref<Material> wm = ResourceLoader::get_singleton()->load(WATER_PATH);
			if (wm.is_valid()) default_material[mesh_type] = wm;
		}
	}
	if (default_material[mesh_type].is_null()) { // plain fallbacks (road; water when the addon's material is missing)
		Ref<StandardMaterial3D> dm;
		dm.instantiate();
		if (water) {
			dm->set_albedo(Color(0.16f, 0.36f, 0.45f, 0.72f));
			dm->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
			dm->set_roughness(0.05f);
			dm->set_metallic(0.1f);
			dm->set_specular(0.6f);
			dm->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
		} else {
			dm->set_albedo(Color(0.42f, 0.4f, 0.37f));
			dm->set_roughness(0.95f);
		}
		default_material[mesh_type] = dm;
	}
	return default_material[mesh_type];
}

void ScatterPath::rebuild_surface_mesh() {
	if (!is_inside_tree()) return;
	ensure_mesh_node();
	if (sim_active && mesh_type == 2 && get_enabled() && surface_mesh.is_valid()) {
		// P4: the simulated water stays; if what it was made for changed, it is flagged (and re-run if asked)
		const bool was = sim_stale;
		sim_stale = compute_sim_signature() != sim_signature;
		if (sim_stale != was) refresh_warnings();
		if (sim_stale && sim_resimulate_on_change && !sim_job && Engine::get_singleton()->is_editor_hint()) call_deferred("start_simulation");
		show_mesh();
		compute_bank_report();
		return;
	}
	if (sim_active && sim_in_master && mesh_type == 2 && get_enabled()) { // a branch shown by its main river's mesh
		const bool was = sim_stale;
		sim_stale = compute_sim_signature() != sim_signature;
		if (sim_stale != was) refresh_warnings();
		show_mesh();
		compute_bank_report();
		return;
	}
	if (sim_active && (mesh_type != 2 || surface_mesh.is_null())) { // the simulated mesh is gone: back to fixed level
		sim_active = false;
		sim_in_master = false;
		sim_stale = false;
		refresh_warnings();
	}
	if (mesh_type == 0 || !get_enabled()) {
		surface_mesh.unref();
		bank.clear();
		show_mesh();
		return;
	}
	TerrainScatter *ts = get_scatter();
	const PackedVector3Array cl = get_centerline(std::max(0.25f, mesh_spacing));
	const int n = cl.size();
	if (n < 2) {
		surface_mesh.unref();
		show_mesh();
		return;
	}
	const std::vector<float> ws = widths_along(n);
	const int segs = std::max(1, std::min(64, mesh_cross_segments));
	const bool water = mesh_type == 2;
	auto H = [&](float x, float z, float fb) {
		const float h = ts ? ts->get_terrain_height(Vector3(x, 0.f, z)) : NAN;
		return std::isfinite(h) ? h : fb;
	};
	// frame per row: unit normal to the left, distance along. The rows' direction is averaged over about half a channel
	// width: at a sharp corner of the line (a fall's lip and foot are corners) rows square to the line would swing
	// abruptly and cross each other on the inside, folding the surface into steps.
	std::vector<Vector2> nrm(n, Vector2(1.f, 0.f)), dirs(n, Vector2(0.f, 1.f));
	std::vector<float> along(n, 0.f);
	for (int i = 0; i < n; i++) {
		const Vector3 a = cl[std::max(0, i - 1)], b = cl[std::min(n - 1, i + 1)];
		Vector2 dir(b.x - a.x, b.z - a.z);
		if (dir.length() > 1e-6f) dirs[i] = dir.normalized();
		else if (i > 0) dirs[i] = dirs[i - 1];
		if (i > 0) along[i] = along[i - 1] + Vector2(cl[i].x - cl[i - 1].x, cl[i].z - cl[i - 1].z).length();
	}
	{
		float wmax = 0.f;
		for (float w : ws) wmax = std::max(wmax, w);
		const float spacing = n > 1 ? std::max(0.05f, along[n - 1] / (float)(n - 1)) : 1.f;
		const int k = std::max(1, (int)std::lround(0.5f * wmax / spacing));
		for (int i = 0; i < n; i++) {
			Vector2 sum;
			for (int j = std::max(0, i - k); j <= std::min(n - 1, i + k); j++) sum += dirs[j];
			const Vector2 d = sum.length() > 1e-6f ? sum.normalized() : dirs[i];
			nrm[i] = Vector2(-d.y, d.x);
		}
	}
	// extent to each side (left, right) and, for water, the level
	std::vector<float> el(n), er(n), lvl(n, 0.f);
	const std::vector<float> dd_mesh = bed_offsets_along(n); // P8 + plunge pools
	std::vector<float> bed(n, 0.f);
	if (water) {
		for (int i = 0; i < n; i++) {
			const float fb = cl[i].y - get_surface_offset();
			if (preview_build) { // P6: dragging: the channel isn't carved here yet; the bed it will get
				const float base = ts ? ts->get_base_height(Vector3(cl[i].x, 0.f, cl[i].z)) : NAN;
				bed[i] = (std::isfinite(base) ? base : fb) - depth;
				lvl[i] = bed[i] + water_level;
			} else {
				bed[i] = H(cl[i].x, cl[i].z, fb);
				lvl[i] = bed[i] + dd_mesh[i] + water_level; // the carved bed at the centre (a pool's extra depth added back: same level), plus the water depth
			}
		}
	}
	if (water && is_branch()) {
		// A branch joins its main river without a simulation: near the junction its level eases into the main river's
		// level there, and inside the main river's water it runs a few cm under the main surface (the main water,
		// drawn over it and opaque where deep, hides it), so there is no edge, gap or step where they meet. Where its
		// bed lies under the main level the main water backs up into it (backwater).
		PackedVector3Array pcl;
		std::vector<float> phw;
		parent_channel(pcl, phw);
		const ScatterPath *par = get_parent_river();
		if (par && pcl.size() >= 2) {
			const std::vector<float> pdd = par->bed_offsets_along(pcl.size());
			auto nearest = [&](float x, float z, float &r_d) {
				int k = 0;
				r_d = 1e30f;
				for (int j = 0; j < pcl.size(); j++) {
					const float d = Vector2(pcl[j].x - x, pcl[j].z - z).length();
					if (d < r_d) {
						r_d = d;
						k = j;
					}
				}
				return k;
			};
			float dj;
			const int kj = nearest(cl[n - 1].x, cl[n - 1].z, dj); // the junction: the main centre nearest the mouth
			float main_lvl;
			if (par->uses_simulated_levels()) {
				const PackedFloat32Array &sl = par->sim_levels;
				main_lvl = sl[std::min(sl.size() - 1, (int64_t)std::lround((float)kj / (float)std::max(1, (int)pcl.size() - 1) * (float)(sl.size() - 1)))];
			} else {
				const float pfb = pcl[kj].y - par->get_surface_offset();
				const float pb = preview_build ? (ts ? ts->get_base_height(Vector3(pcl[kj].x, 0.f, pcl[kj].z)) : NAN) - par->get_depth() : H(pcl[kj].x, pcl[kj].z, pfb);
				main_lvl = (std::isfinite(pb) ? pb : pfb) + (preview_build ? 0.f : pdd[kj]) + par->get_water_level();
			}
			const float reach = phw[kj] + std::max(0.f, par->get_shoulder_width()) + 1.f; // as far as the main water can spread
			const float tuck = 0.015f; // under the main surface at its edge (no visible step), deeper toward its middle
			// the first row (from the mouth up) outside the main river's water
			int e = n - 1;
			while (e > 0) {
				float d;
				nearest(cl[e].x, cl[e].z, d);
				if (d >= reach) break;
				e--;
			}
			const float blend = std::max(6.f, 3.f * ws[e]);
			const float own_e = lvl[e];
			bool backwater = true;
			for (int i = n - 1; i >= 0; i--) {
				if (i > e) { // inside the main water: just under it, a little deeper toward the middle
					float d;
					nearest(cl[i].x, cl[i].z, d);
					lvl[i] = main_lvl - tuck - 0.045f * std::min(1.f, std::max(0.f, (reach - d) / 1.5f));
					continue;
				}
				const float t = (along[e] - along[i]) / blend;
				const float w = t >= 1.f ? 0.f : 1.f - t * t * (3.f - 2.f * t);
				float l = lvl[i] + (main_lvl - tuck - own_e) * w;
				backwater = backwater && bed[i] < main_lvl - tuck; // a bed below the main level: the main water reaches in
				if (backwater) l = std::max(l, main_lvl - tuck);
				lvl[i] = std::max(l, bed[i] + 0.03f); // never under its own bed (a branch higher up steps down to it)
				if (w <= 0.f && !backwater) break;
			}
		}
	}
	for (int i = 0; i < n; i++) {
		const float hw = 0.5f * ws[i];
		if (!water || preview_build) { // P6 preview: the channel isn't carved here yet, a fixed width
			el[i] = er[i] = hw + mesh_extra_width;
			continue;
		}
		const float reach = hw + shoulder_width + 1.f;
		for (int side = 0; side < 2; side++) {
			const float sg = side == 0 ? 1.f : -1.f;
			float e = reach;
			for (float d = 0.25f; d <= reach; d += 0.25f) { // out from the centre until the bank rises above the water
				if (H(cl[i].x + sg * nrm[i].x * d, cl[i].z + sg * nrm[i].y * d, -1e30f) >= lvl[i]) {
					e = d;
					break;
				}
			}
			(side == 0 ? el : er)[i] = e + mesh_extra_width; // a little under the bank, so no gap shows
		}
	}
	if (water) { // calm the edges a little along the path
		auto smooth = [&](std::vector<float> &v) {
			std::vector<float> o(v.size());
			for (int i = 0; i < n; i++) {
				float s = 0.f;
				int c = 0;
				for (int k = std::max(0, i - 2); k <= std::min(n - 1, i + 2); k++, c++) s += v[k];
				o[i] = std::max(v[i], s / (float)c); // never narrower than measured: no gaps at the banks
			}
			v.swap(o);
		};
		smooth(el);
		smooth(er);
	}
	// on the inside of a bend, a row may not reach past where it would cross its neighbours (the bend's radius there)
	for (int i = 1; i + 1 < n; i++) {
		const float turn = std::atan2(nrm[i - 1].x * nrm[i + 1].y - nrm[i - 1].y * nrm[i + 1].x, nrm[i - 1].dot(nrm[i + 1])); // > 0: turning left
		const float seg = 0.5f * (along[i + 1] - along[i - 1]);
		if (std::fabs(turn) < 1e-4f || seg <= 0.f) continue;
		const float radius = 2.f * seg / std::fabs(turn) * 0.9f;
		if (turn > 0.f) el[i] = std::min(el[i], radius);
		else er[i] = std::min(er[i], radius);
	}
	// P3: how steep the water is along the path (rapids, waterfalls): grade of the level, 1 at 45 degrees
	std::vector<float> steep(n, 0.f);
	if (water) {
		std::vector<float> g(n, 0.f);
		for (int i = 0; i < n; i++) {
			const int a = std::max(0, i - 1), b = std::min(n - 1, i + 1);
			const float run = along[b] - along[a];
			g[i] = run > 1e-4f ? std::fabs(lvl[b] - lvl[a]) / run : 0.f;
		}
		const int win = std::max(1, (int)std::lround(2.f / std::max(0.25f, mesh_spacing))); // about +-2 m
		for (int i = 0; i < n; i++) {
			float s = 0.f;
			int c = 0;
			for (int k = std::max(0, i - win); k <= std::min(n - 1, i + win); k++, c++) s += g[k];
			steep[i] = std::min(1.f, s / (float)c); // a 100 % grade (45 degrees) = 1
		}
	}
	const float flow_sign = water_flow_direction == 1 ? -1.f : 1.f; // UV2.y runs downstream (the drawing direction)
	Ref<SurfaceTool> st;
	st.instantiate();
	st->begin(Mesh::PRIMITIVE_TRIANGLES);
	if (water) st->set_custom_format(0, SurfaceTool::CUSTOM_RGBA_FLOAT); // flow x, flow y (UV2 space), speed, steepness
	const float uvs = std::max(0.01f, uv_scale);
	for (int i = 0; i < n; i++) {
		for (int j = 0; j <= segs; j++) {
			const float q = (float)j / (float)segs;
			const float lat = el[i] + (-er[i] - el[i]) * q; // +left ... -right
			const float x = cl[i].x + nrm[i].x * lat, z = cl[i].z + nrm[i].y * lat;
			const float y = water ? lvl[i] : H(x, z, cl[i].y - get_surface_offset()) + mesh_offset;
			st->set_uv(Vector2(q, along[i] / uvs));
			st->set_uv2(Vector2(-lat, along[i])); // metres: across (+ right, the same way as UV.x) and along, for flow shaders
			st->set_color(Color(1.f, 1.f, 1.f, 1.f - std::fabs(2.f * q - 1.f))); // alpha 1 at the centre, 0 at the edges
			if (water) st->set_custom(0, Color(0.f, flow_sign, 1.f, steep[i]));
			st->add_vertex(Vector3(x, y, z));
		}
	}
	const int row = segs + 1;
	for (int i = 0; i + 1 < n; i++) {
		for (int j = 0; j < segs; j++) {
			const int a = i * row + j, b = (i + 1) * row + j, c = i * row + j + 1, d = (i + 1) * row + j + 1;
			st->add_index(a); // clockwise seen from above = front face in Godot
			st->add_index(c);
			st->add_index(b);
			st->add_index(c);
			st->add_index(d);
			st->add_index(b);
		}
	}
	st->generate_normals();
	st->generate_tangents();
	Ref<ArrayMesh> m = st->commit();
	if (m.is_null() || m->get_surface_count() == 0) return;
	m->surface_set_material(0, surface_material());
	surface_mesh = m;
	show_mesh();
	if (!preview_build) compute_bank_report(); // P6
}

void ScatterPath::preview_surface_mesh() {
	if (!is_inside_tree() || mesh_type == 0 || sim_active || !get_enabled()) return;
	preview_build = true;
	rebuild_surface_mesh();
	preview_build = false;
}

Dictionary ScatterPath::sim_snapshot() const {
	Dictionary d;
	d["surface_mesh"] = surface_mesh;
	d["sim_active"] = sim_active;
	d["sim_signature"] = sim_signature;
	d["sim_spill"] = sim_spill;
	d["sim_overflow_points"] = sim_overflow_points;
	d["sim_levels"] = sim_levels;
	d["sim_in_master"] = sim_in_master;
	return d;
}

void ScatterPath::commit_sim_change(const String &p_action, const Dictionary &p_before) {
	ScatterEditorPlugin *pl = ScatterEditorPlugin::get_singleton();
	EditorUndoRedoManager *ur = pl ? pl->get_undo_redo_manager() : nullptr;
	if (!ur) return;
	const Dictionary after = sim_snapshot();
	ur->create_action(p_action, UndoRedo::MERGE_DISABLE, this);
	const Array keys = after.keys();
	for (int i = 0; i < keys.size(); i++) {
		ur->add_do_property(this, keys[i], after[keys[i]]);
		ur->add_undo_property(this, keys[i], p_before[keys[i]]);
	}
	ur->add_do_method(this, "_on_sim_result_changed");
	ur->add_undo_method(this, "_on_sim_result_changed");
	ur->commit_action(false); // already applied
}

void ScatterPath::_on_sim_result_changed() {
	sim_stale = sim_active && compute_sim_signature() != sim_signature;
	if (!sim_active && mesh_type != 0 && surface_mesh.is_null()) rebuild_surface_mesh();
	show_mesh();
	compute_bank_report();
	refresh_warnings();
	update_gizmos();
}

// ------------------------------------------------------------------ P4: river simulation

ScatterPath::~ScatterPath() {
	free_mesh_instance();
	if (sim_job) {
		sim_job->cancel.store(true);
		if (sim_task >= 0) WorkerThreadPool::get_singleton()->wait_for_task_completion(sim_task);
	}
}

String ScatterPath::compute_sim_signature() const {
	// the path, its settings and the ground along it: if any of these change, the result no longer fits
	Array cd = get_curve_data();
	bool steps_set = false; // all-Auto step modes: their entries (and a Fall's settings) don't count
	if (cd.size() > 6) {
		const PackedInt32Array stp = cd[6];
		for (int i = 0; i < stp.size(); i++) steps_set = steps_set || stp[i] != 0;
		if (!steps_set || !uses_bed_steps()) cd.resize(6);
	}
	String s = UtilityFunctions::var_to_str(cd);
	s += UtilityFunctions::var_to_str(is_inside_tree() ? get_global_transform() : get_transform());
	const float vals[] = { width, shoulder_width, depth, water_level, sim_discharge, sim_resolution, sim_corridor, max_cut, bank_angle, smoothing_length,
		(float)height_mode, (float)downhill, (float)carve, steep_narrowing, width_random_min, width_random_max, sim_roughness };
	for (float v : vals) s += String::num(v, 4) + ",";
	if (uses_bed_steps()) {
		const float sv[] = { step_reach_slope, step_max_height, step_min_height, step_spacing, step_pool_depth };
		s += "steps:";
		for (float v : sv) s += String::num(v, 4) + ",";
	}
	TerrainScatter *ts = is_inside_tree() ? get_scatter() : nullptr;
	const PackedVector3Array cl = get_centerline(5.f);
	if (ts) {
		for (int i = 0; i < cl.size(); i++) {
			const float h = ts->get_terrain_height(cl[i]);
			s += std::isfinite(h) ? String::num(std::round(h * 50.f) / 50.f, 2) : String("n"); // 2 cm
			s += ";";
		}
	}
	return String::num_int64((int64_t)s.hash());
}

// ------------------------------------------------------------------ river networks
ScatterPath *ScatterPath::get_parent_river() const {
	ScatterPath *p = Object::cast_to<ScatterPath>(get_parent());
	return p && p->get_path_mode() == 1 && get_path_mode() == 1 ? p : nullptr;
}

ScatterPath *ScatterPath::get_network_root() {
	ScatterPath *r = this;
	for (int guard = 0; guard < 64; guard++) {
		ScatterPath *p = r->get_parent_river();
		if (!p) break;
		r = p;
	}
	return r;
}

bool ScatterPath::has_branches() const {
	for (int i = 0; i < get_child_count(); i++) {
		const ScatterPath *c = Object::cast_to<ScatterPath>(get_child(i));
		if (c && c->get_parent_river() == this) return true;
	}
	return false;
}

void ScatterPath::collect_network(std::vector<ScatterPath *> &r_out) {
	if (std::find(r_out.begin(), r_out.end(), this) == r_out.end()) r_out.push_back(this);
	for (int i = 0; i < get_child_count(); i++) {
		ScatterPath *c = Object::cast_to<ScatterPath>(get_child(i));
		if (c && c->get_parent_river() == this && c->get_enabled()) c->collect_network(r_out);
	}
}

void ScatterPath::parent_channel(PackedVector3Array &r_cl, std::vector<float> &r_hw) const {
	r_cl.clear();
	r_hw.clear();
	const ScatterPath *p = get_parent_river();
	if (!p) return;
	r_cl = p->get_centerline(2.f);
	const std::vector<float> w = p->widths_along(r_cl.size());
	for (float v : w) r_hw.push_back(0.5f * v);
}

bool ScatterPath::nearest_on_parent(const Vector3 &p_world, Vector3 &r_point, float &r_half_width) const {
	PackedVector3Array cl;
	std::vector<float> hw;
	parent_channel(cl, hw);
	if (cl.size() < 2) return false;
	float best = 1e30f;
	for (int i = 0; i + 1 < cl.size(); i++) {
		const Vector2 a(cl[i].x, cl[i].z), b(cl[i + 1].x, cl[i + 1].z), q(p_world.x, p_world.z);
		const Vector2 ab = b - a;
		const float l2 = ab.length_squared();
		const float t = l2 > 1e-9f ? std::min(1.f, std::max(0.f, (q - a).dot(ab) / l2)) : 0.f;
		const Vector2 c = a + ab * t;
		const float d = c.distance_to(q);
		if (d < best) {
			best = d;
			r_point = Vector3(c.x, cl[i].y + (cl[i + 1].y - cl[i].y) * t, c.y);
			r_half_width = hw[i] + (hw[i + 1] - hw[i]) * t;
		}
	}
	return best < 1e29f;
}

ScatterPath *ScatterPath::add_branch(const Vector3 &p_world) {
	if (!is_inside_tree() || get_path_mode() != 1) return nullptr;
	Node *owner = get_owner() ? get_owner() : get_tree()->get_edited_scene_root();
	ScatterPath *b = memnew(ScatterPath);
	b->set_name("Branch");
	b->set_path_mode(1);
	b->set_width(std::max(1.f, std::round(width * 0.6f * 10.f) / 10.f));
	b->set_depth(depth);
	b->set_water_level(water_level);
	b->set_mesh_type(mesh_type);
	if (sim_discharge > 0.f) b->set_sim_discharge(std::max(0.05f, std::round(sim_discharge * 0.4f * 100.f) / 100.f));
	// the mouth on this river's centre line near p_world; the spring 30 m off to the side it was picked on
	Vector3 mouth;
	float hw = 0.5f * width;
	{
		const PackedVector3Array cl = get_centerline(2.f);
		float best = 1e30f;
		int bi = 0;
		for (int i = 0; i < cl.size(); i++) {
			const float d = Vector2(cl[i].x - p_world.x, cl[i].z - p_world.z).length();
			if (d < best) {
				best = d;
				bi = i;
			}
		}
		if (cl.size() < 2) return nullptr;
		mouth = cl[bi];
		const Vector3 a = cl[std::max(0, bi - 1)], c = cl[std::min((int)cl.size() - 1, bi + 1)];
		Vector2 dir(c.x - a.x, c.z - a.z);
		dir = dir.length() > 1e-6f ? dir.normalized() : Vector2(1.f, 0.f);
		Vector2 side(-dir.y, dir.x);
		if (Vector2(p_world.x - mouth.x, p_world.z - mouth.z).dot(side) < 0.f) side = -side; // toward where it was picked
		// it joins the main river at a slant, coming from upstream like real tributaries
		const Vector2 out = (side * 0.85f - dir * 0.5f).normalized();
		const Vector3 spring = mouth + Vector3(out.x, 0.f, out.y) * 30.f;
		const Vector3 mid = mouth + Vector3(out.x, 0.f, out.y) * 15.f;
		const Transform3D inv = get_global_transform().affine_inverse(); // the branch sits at this river's transform
		Array data;
		PackedVector3Array pos, zero;
		pos.push_back(inv.xform(spring));
		pos.push_back(inv.xform(mid));
		pos.push_back(inv.xform(mouth));
		zero.resize(3);
		data.push_back(pos);
		data.push_back(zero);
		data.push_back(zero);
		PackedFloat32Array w;
		w.resize(3);
		PackedInt32Array modes;
		for (int i = 0; i < 3; i++) modes.push_back(HANDLE_AUTO);
		PackedFloat32Array dep;
		dep.resize(3);
		data.push_back(w);
		data.push_back(modes);
		data.push_back(dep);
		b->set_curve_data(data);
	}
	(void)hw;
	ScatterEditorPlugin *pl = ScatterEditorPlugin::get_singleton();
	EditorUndoRedoManager *ur = pl ? pl->get_undo_redo_manager() : nullptr;
	if (ur) {
		ur->create_action("Add river branch", UndoRedo::MERGE_DISABLE, this);
		ur->add_do_method(this, "add_child", b, true);
		ur->add_do_method(b, "set_owner", owner);
		ur->add_do_reference(b);
		ur->add_undo_method(this, "remove_child", b);
		ur->commit_action();
	} else {
		add_child(b, true);
		b->set_owner(owner);
	}
	return b;
}

// P4 + confluences: the rivers this one simulates with. Every enabled river (path_mode River, or a water mesh) of the same
// TerrainScatter whose corridor touches this one's, and so on (a tributary of a tributary too), so they share one grid
// and their water meets.
std::vector<ScatterPath *> ScatterPath::river_group() {
	std::vector<ScatterPath *> out;
	get_network_root()->collect_network(out); // a river network is always simulated as one
	if (std::find(out.begin(), out.end(), this) == out.end()) out.insert(out.begin(), this);
	TerrainScatter *ts = get_scatter();
	if (!ts) return out;
	std::vector<ScatterPath *> cand;
	for (ScatterPath *p : ts->find_paths())
		if (std::find(out.begin(), out.end(), p) == out.end() && p->is_inside_tree() && p->get_enabled() && (p->get_path_mode() == 1 || p->get_mesh_type() == 2) && !p->sim_job)
			cand.push_back(p);
	auto rect = [](ScatterPath *p) {
		AABB b = p->get_bounds();
		const float g = std::max(0.f, p->sim_corridor) + 2.f;
		return Rect2(b.position.x - g, b.position.z - g, b.size.x + 2.f * g, b.size.z + 2.f * g);
	};
	for (size_t k = 0; k < out.size(); k++) { // grow: whatever touches a member joins
		const Rect2 rk = rect(out[k]);
		for (auto it = cand.begin(); it != cand.end();) {
			if (rect(*it).intersects(rk)) {
				out.push_back(*it);
				it = cand.erase(it);
			} else ++it;
		}
	}
	return out;
}

bool ScatterPath::start_simulation() {
	if (sim_job) {
		UtilityFunctions::push_warning("ScatterPath '", get_name(), "': a simulation is already running.");
		return false;
	}
	if (!is_inside_tree()) return false;
	TerrainScatter *ts = get_scatter();
	Object *terrain = ts ? ts->get_terrain_object() : nullptr;
	if (!terrain) {
		UtilityFunctions::push_warning("ScatterPath '", get_name(), "': no Terrain3D, so there is nothing to simulate on.");
		return false;
	}
	const std::vector<ScatterPath *> group = river_group();
	struct Member {
		ScatterPath *p;
		PackedVector3Array cl;
		std::vector<float> ws, dd, xs, zs, rad, bed;
		std::vector<int> nearest;
		std::vector<float> dist;
		float q = 1.f;
		bool tributary = false;
	};
	std::vector<Member> mem;
	for (ScatterPath *p : group) {
		if (p->mesh_type != 2) p->set_mesh_type(2); // the workflow: rivers with a water mesh, then Simulate
		Member m;
		m.p = p;
		m.cl = p->get_centerline(1.f);
		if (m.cl.size() < 2) {
			if (p == this) {
				UtilityFunctions::push_warning("ScatterPath '", get_name(), "': the path needs at least 2 points to simulate.");
				return false;
			}
			continue;
		}
		mem.push_back(std::move(m));
	}
	const float vs = (float)(double)terrain->call("get_vertex_spacing");
	float cell = std::max(0.25f, sim_resolution > 0.f ? sim_resolution : vs);
	float x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
	for (Member &m : mem) {
		const int n = m.cl.size();
		m.ws = m.p->widths_along(n);
		m.dd = m.p->bed_offsets_along(n);
		m.xs.resize(n);
		m.zs.resize(n);
		m.rad.resize(n);
		m.bed.resize(n);
		for (int i = 0; i < n; i++) {
			m.xs[i] = m.cl[i].x;
			m.zs[i] = m.cl[i].z;
			m.rad[i] = 0.5f * m.ws[i] + m.p->shoulder_width + std::min(10.f, m.p->get_slope_reach()) + std::max(0.f, m.p->sim_corridor);
			x0 = std::min(x0, m.xs[i] - m.rad[i]);
			x1 = std::max(x1, m.xs[i] + m.rad[i]);
			z0 = std::min(z0, m.zs[i] - m.rad[i]);
			z1 = std::max(z1, m.zs[i] + m.rad[i]);
			const float h = ts->get_terrain_height(m.cl[i]);
			m.bed[i] = (std::isfinite(h) ? h : m.cl[i].y - m.p->get_surface_offset()) + m.dd[i]; // the water ignores a pool's extra depth
		}
		float mean_w = 0.f;
		for (float w : m.ws) mean_w += w;
		mean_w /= (float)n;
		m.q = m.p->sim_discharge > 0.f ? m.p->sim_discharge : std::max(0.05f, mean_w * std::max(0.1f, m.p->water_level) * 0.8f);
	}
	// a river whose mouth lies in another river flows into it: no outlet of its own (a branch always does)
	for (Member &m : mem) {
		if (m.p->get_parent_river()) {
			for (const Member &o : mem)
				if (o.p == m.p->get_parent_river()) m.tributary = true;
		}
		const Vector3 mouth = m.cl[m.cl.size() - 1];
		for (const Member &o : mem) {
			if (&o == &m) continue;
			float best = 1e30f, wmax = 0.f;
			for (int i = 0; i < o.cl.size(); i++) {
				best = std::min(best, Vector2(o.cl[i].x - mouth.x, o.cl[i].z - mouth.z).length());
				wmax = std::max(wmax, o.ws[i]);
			}
			if (best <= 0.5f * wmax + o.p->shoulder_width + 1.f) m.tributary = true;
		}
	}
	x0 -= 2.f * cell;
	z0 -= 2.f * cell;
	x1 += 2.f * cell;
	z1 += 2.f * cell;
	// on the terrain's own vertex grid: the water mesh's vertices then sit over the terrain's, so a thin sheet of water
	// and the ground don't cross each other between vertices (that showed as triangles of ground poking through)
	x0 = std::floor(x0 / vs) * vs;
	z0 = std::floor(z0 / vs) * vs;
	int nx = (int)std::ceil((x1 - x0) / cell) + 1, nz = (int)std::ceil((z1 - z0) / cell) + 1;
	const double limit = 6.0e6;
	if ((double)nx * nz > limit) { // very long or wide rivers: coarser cells, so memory stays bounded
		cell *= (float)std::sqrt((double)nx * nz / limit);
		nx = (int)std::ceil((x1 - x0) / cell) + 1;
		nz = (int)std::ceil((z1 - z0) / cell) + 1;
		UtilityFunctions::push_warning("ScatterPath '", get_name(), "': the rivers are large, so they are simulated with ", String::num(cell, 2), " m cells.");
	}
	auto job = std::make_shared<SimJob>();
	sc::RiverSim &S = job->sim;
	S.cell = cell;
	S.resize(nx, nz);
	S.ox = x0;
	S.oz = z0;
	S.manning = std::min(0.5f, std::max(0.01f, sim_roughness)); // a network flows over the main river's bed
	for (Member &m : mem) sc::mark_corridor(S, m.xs, m.zs, m.rad, m.nearest, m.dist);
	// each cell belongs to the nearest river (its starting water, spring, mouth and, later, its mesh)
	job->owner.assign((size_t)nx * nz, -1);
	for (int i = 0; i < nx * nz; i++) {
		float best = 1e30f;
		for (int k = 0; k < (int)mem.size(); k++)
			if (mem[k].nearest[i] >= 0 && mem[k].dist[i] < best) {
				best = mem[k].dist[i];
				job->owner[i] = k;
			}
	}
	// ground: the carved terrain under the corridors and one ring around them
	std::vector<uint8_t> need((size_t)nx * nz, 0);
	for (int z = 0; z < nz; z++)
		for (int x = 0; x < nx; x++) {
			if (S.kind[S.idx(x, z)] == sc::RiverSim::INACTIVE) continue;
			for (int dz = -1; dz <= 1; dz++)
				for (int dx = -1; dx <= 1; dx++) {
					const int xx = x + dx, zz = z + dz;
					if (xx >= 0 && zz >= 0 && xx < nx && zz < nz) need[S.idx(xx, zz)] = 1;
				}
		}
	for (int i = 0; i < nx * nz; i++) {
		if (!need[i]) continue;
		const float h = ts->get_terrain_height(Vector3(S.ox + (i % nx) * cell, 0.f, S.oz + (i / nx) * cell));
		if (std::isfinite(h)) S.b[i] = h;
		else { // off the terrain: water that gets there is gone
			S.b[i] = -1.0e4f;
			S.kind[i] = sc::RiverSim::INACTIVE;
		}
	}
	// starting water (the fixed-level estimate), springs (each with its river's discharge) and mouths
	S.source_rate.assign((size_t)nx * nz, 0.f);
	std::vector<int> nsrc(mem.size(), 0);
	for (int i = 0; i < nx * nz; i++) {
		const int k = job->owner[i];
		if (k < 0 || S.kind[i] == sc::RiverSim::INACTIVE) continue;
		const Member &m = mem[k];
		const int s = m.nearest[i], n = m.cl.size();
		const int src_samples = std::max(2, (int)std::ceil(2.f * cell));
		const float hw = 0.5f * m.ws[s];
		if (m.dist[i] <= hw) S.d[i] = std::max(0.f, m.bed[s] + m.p->water_level - S.b[i]);
		if (s <= src_samples && m.dist[i] <= std::max(hw, cell)) {
			S.kind[i] = sc::RiverSim::SOURCE;
			nsrc[k]++;
		} else if (!m.tributary && s >= n - 1 - src_samples && m.dist[i] <= hw + m.p->shoulder_width) {
			S.kind[i] = sc::RiverSim::OUTLET;
			S.outlet_level[i] = m.bed[n - 1] + m.p->water_level;
		}
	}
	for (int k = 0; k < (int)mem.size(); k++) {
		if (nsrc[k] == 0) { // the spring fell between cells: the active cell nearest the first point
			float best = 1e30f;
			int bi = -1;
			for (int i = 0; i < nx * nz; i++) {
				if (S.kind[i] == sc::RiverSim::INACTIVE) continue;
				const float dx = S.ox + (i % nx) * cell - mem[k].cl[0].x, dz = S.oz + (i / nx) * cell - mem[k].cl[0].z;
				if (dx * dx + dz * dz < best) {
					best = dx * dx + dz * dz;
					bi = i;
				}
			}
			if (bi < 0) continue;
			S.kind[bi] = sc::RiverSim::SOURCE;
			job->owner[bi] = k;
			nsrc[k] = 1;
		}
	}
	for (int i = 0; i < nx * nz; i++) {
		const int k = job->owner[i];
		if (k >= 0 && S.kind[i] == sc::RiverSim::SOURCE) S.source_rate[i] = mem[k].q / (float)std::max(1, nsrc[k]);
	}
	S.finish_setup();
	if (S.source_count() == 0) {
		UtilityFunctions::push_warning("ScatterPath '", get_name(), "': the river is not over the terrain, so there is nothing to simulate.");
		return false;
	}
	job->max_time = std::max(10.f, sim_max_time);
	job->cells = (int)S.cells.size();
	for (Member &m : mem) {
		job->members.push_back(m.p->get_instance_id());
		job->signatures.push_back(m.p->compute_sim_signature());
		job->inflow.push_back(m.q);
	}
	// a river network is one water mesh: its main river builds it from all the network's cells
	job->mesh_owner = job->owner;
	job->merged.assign(mem.size(), -1);
	for (int k = 0; k < (int)mem.size(); k++) {
		ScatterPath *root = mem[k].p->get_network_root();
		for (int j = 0; j < (int)mem.size(); j++)
			if (j != k && mem[j].p == root) job->merged[k] = j;
	}
	for (int i = 0; i < nx * nz; i++)
		if (job->mesh_owner[i] >= 0 && job->merged[job->mesh_owner[i]] >= 0) job->mesh_owner[i] = job->merged[job->mesh_owner[i]];
	for (Member &m : mem) {
		m.p->sim_job = job; // all of them show the progress; this one runs and finishes it
		m.p->sim_message = String();
	}
	sim_task = WorkerThreadPool::get_singleton()->add_task(callable_mp(this, &ScatterPath::sim_task_run), true, "River simulation");
	set_process(true);
	String names;
	for (Member &m : mem) names += (names.is_empty() ? String() : String(", ")) + String(m.p->get_name());
	UtilityFunctions::print("ScatterPath '", get_name(), "': simulating ", mem.size() > 1 ? String("rivers ") + names + String(" together") : String("the river"), " (",
			(int64_t)job->cells, " cells of ", String::num(cell, 2), " m, ", String::num(S.total_inflow(), 2), " m3/s)...");
	return true;
}

void ScatterPath::sim_task_run() {
	std::shared_ptr<SimJob> job = sim_job; // set before the task was added, cleared only after it finished
	if (!job) return;
	sc::RiverSim &S = job->sim;
	float best = 0.f;
	while (!job->cancel.load() && S.time < job->max_time && !S.steady()) {
		S.step(S.stable_dt());
		// progress: simulated time, or how close the depths are to settling (whichever is further)
		const float conv = std::min(1.f, std::max(0.f, 1.f - std::log10(std::max(1.f, S.change_rate / 0.002f)) / 3.f));
		best = std::max(best, std::max((float)(S.time / job->max_time), 0.95f * conv));
		job->progress.store(best);
		job->time.store((float)S.time);
	}
	job->done.store(true);
}

void ScatterPath::cancel_simulation() {
	if (sim_job) sim_job->cancel.store(true); // picked up in NOTIFICATION_PROCESS
}

float ScatterPath::get_sim_progress() const {
	return sim_job ? sim_job->progress.load() : 0.f;
}

String ScatterPath::get_work_label() const {
	if (sim_job) {
		const String pct = String::num_int64((int64_t)std::lround(100.f * sim_job->progress.load())) + " %";
		return String("simulating ") + pct;
	}
	return String();
}

float ScatterPath::get_work_progress() const {
	if (sim_job) return std::min(1.f, std::max(0.f, sim_job->progress.load()));
	return 0.f;
}

String ScatterPath::get_sim_status() const {
	if (sim_job) {
		return String("Simulating river ") + String::num_int64((int64_t)std::lround(100.f * sim_job->progress.load())) + " %  (" +
				String::num_int64((int64_t)std::lround(sim_job->time.load())) + " s simulated)";
	}
	if (sim_active && sim_stale) return "Simulation out of date";
	return sim_message;
}

void ScatterPath::finish_simulation() {
	std::shared_ptr<SimJob> job = sim_job;
	if (!job) return;
	WorkerThreadPool::get_singleton()->wait_for_task_completion(sim_task);
	sim_task = -1;
	set_process(false);
	std::vector<ScatterPath *> members;
	for (uint64_t id : job->members) {
		ScatterPath *p = Object::cast_to<ScatterPath>(UtilityFunctions::instance_from_id((int64_t)id));
		members.push_back(p);
		if (p) p->sim_job.reset();
	}
	sim_job.reset();
	if (job->cancel.load()) {
		for (ScatterPath *p : members) {
			if (p) p->sim_message = "Simulation cancelled";
		}
		UtilityFunctions::print("ScatterPath '", get_name(), "': simulation cancelled; the water is unchanged.");
		return;
	}
	// one undo step for all the rivers simulated together
	std::vector<Dictionary> before(members.size());
	for (size_t k = 0; k < members.size(); k++)
		if (members[k] && members[k]->is_inside_tree()) before[k] = members[k]->sim_snapshot();
	for (size_t k = 0; k < members.size(); k++)
		if (members[k] && members[k]->is_inside_tree()) members[k]->apply_sim_result(*job, (int)k);
	ScatterEditorPlugin *pl = ScatterEditorPlugin::get_singleton();
	EditorUndoRedoManager *ur = pl ? pl->get_undo_redo_manager() : nullptr;
	if (ur) {
		ur->create_action(members.size() > 1 ? "Simulate rivers" : "Simulate river", UndoRedo::MERGE_DISABLE, this);
		for (size_t k = 0; k < members.size(); k++) {
			ScatterPath *p = members[k];
			if (!p || !p->is_inside_tree()) continue;
			const Dictionary after = p->sim_snapshot();
			const Array keys = after.keys();
			for (int i = 0; i < keys.size(); i++) {
				ur->add_do_property(p, keys[i], after[keys[i]]);
				ur->add_undo_property(p, keys[i], before[k][keys[i]]);
			}
			ur->add_do_method(p, "_on_sim_result_changed");
			ur->add_undo_method(p, "_on_sim_result_changed");
		}
		ur->commit_action(false); // already applied
	}
}

// This river's part of a (possibly shared) simulation: its mesh (the cells nearest to it), spill, levels, status.
void ScatterPath::apply_sim_result(const SimJob &p_job, int p_index) {
	const sc::RiverSim &S = p_job.sim;
	sim_in_master = p_job.merged[p_index] >= 0;
	if (sim_in_master) { // a branch: its water is in its main river's mesh
		surface_mesh.unref();
		show_mesh();
	} else {
		build_sim_mesh(S, &p_job.mesh_owner, p_index);
	}
	// spill: what overflowed from this river's cells, against its share of the water
	double mine = 0.0;
	for (int i : S.cells)
		if (p_job.owner[i] == p_index) mine += S.spill_at[i];
	double total_q = 0.0;
	for (float q : p_job.inflow) total_q += q;
	const double share = total_q > 0.0 ? (double)p_job.inflow[p_index] / total_q : 1.0;
	sim_spill = S.added > 0.0 ? (float)std::min(1.0, mine / std::max(1e-9, S.added * share)) : 0.f;
	// where it overflows: this river's cells that spilled most, at least 3 m apart
	sim_overflow_points.clear();
	if (sim_spill > 0.005f) {
		std::vector<std::pair<float, int>> spill;
		for (int i : S.cells)
			if (S.spill_at[i] > 0.f && p_job.owner[i] == p_index) spill.push_back({ S.spill_at[i], i });
		std::sort(spill.begin(), spill.end(), [](const std::pair<float, int> &a, const std::pair<float, int> &b) { return a.first > b.first; });
		const float floor_m3 = 0.02f * (float)mine / std::max(1.f, (float)spill.size());
		for (const auto &e : spill) {
			if (sim_overflow_points.size() >= 48 || e.first < floor_m3) break;
			const Vector3 p(S.ox + (e.second % S.nx) * S.cell, S.b[e.second] + S.d[e.second], S.oz + (e.second / S.nx) * S.cell);
			bool near = false;
			for (int k = 0; k < sim_overflow_points.size() && !near; k++) near = Vector2(sim_overflow_points[k].x - p.x, sim_overflow_points[k].z - p.z).length() < 3.f;
			if (!near) sim_overflow_points.push_back(p);
		}
	}
	// P6: the simulated water level along the centre line (for the bank check); NaN where the centre is dry
	{
		const PackedVector3Array cl = get_centerline(1.f);
		sim_levels.resize(cl.size());
		for (int i = 0; i < cl.size(); i++) {
			const int cx = (int)std::lround((cl[i].x - S.ox) / S.cell), cz = (int)std::lround((cl[i].z - S.oz) / S.cell);
			float lv = NAN;
			if (cx >= 0 && cz >= 0 && cx < S.nx && cz < S.nz) {
				const int ci = S.idx(cx, cz);
				if (S.kind[ci] != sc::RiverSim::INACTIVE && S.d[ci] > 0.01f) lv = S.b[ci] + S.d[ci];
			}
			sim_levels.set(i, lv);
		}
	}
	sim_active = true;
	sim_signature = p_job.signatures[p_index];
	sim_stale = compute_sim_signature() != sim_signature; // the path may have been edited while it ran
	const int others = (int)p_job.members.size() - 1;
	sim_message = String("Simulated ") + String::num_int64((int64_t)std::lround(S.time)) + " s" + (S.steady() ? ", steady" : ", not yet steady (raise sim_max_time)") +
			(others > 0 ? String(", with ") + String::num_int64(others) + (others == 1 ? " other river" : " other rivers") : String()) +
			(sim_spill > 0.02f ? String(", ") + String::num_int64((int64_t)std::lround(100.f * sim_spill)) + " % overflows" : String());
	UtilityFunctions::print("ScatterPath '", get_name(), "': ", sim_message, ".");
	compute_bank_report();
	refresh_warnings();
	update_gizmos();
}

// ------------------------------------------------------------------ P6: reverse
void ScatterPath::reverse_path() {
	const Array before = get_curve_data();
	if (before.size() < 3) return;
	const PackedVector3Array pos = before[0], in = before[1], out = before[2];
	const int n = pos.size();
	PackedVector3Array rp, ri, ro;
	for (int i = n - 1; i >= 0; i--) {
		rp.push_back(pos[i]);
		ri.push_back(i < out.size() ? out[i] : Vector3()); // the handles swap sides
		ro.push_back(i < in.size() ? in[i] : Vector3());
	}
	Array after;
	after.push_back(rp);
	after.push_back(ri);
	after.push_back(ro);
	for (int e = 3; e < before.size(); e++) { // widths, handle types, depths, pins: reversed with their points
		const Variant v = before[e];
		if (v.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
			const PackedFloat32Array a = v;
			PackedFloat32Array b;
			for (int i = a.size() - 1; i >= 0; i--) b.push_back(a[i]);
			after.push_back(b);
		} else if (v.get_type() == Variant::PACKED_INT32_ARRAY) {
			const PackedInt32Array a = v;
			PackedInt32Array b;
			for (int i = a.size() - 1; i >= 0; i--) b.push_back(a[i]);
			after.push_back(b);
		} else {
			after.push_back(v);
		}
	}
	set_curve_data(after);
	ScatterEditorPlugin *pl = ScatterEditorPlugin::get_singleton();
	EditorUndoRedoManager *ur = pl ? pl->get_undo_redo_manager() : nullptr;
	if (ur) {
		ur->create_action("Reverse path", UndoRedo::MERGE_DISABLE, this);
		ur->add_do_method(this, "set_curve_data", get_curve_data());
		ur->add_undo_method(this, "set_curve_data", before);
		ur->commit_action(false);
	}
}

// ------------------------------------------------------------------ P6: bank check
void ScatterPath::compute_bank_report() {
	bank.clear();
	bank_len = 0.f;
	if (mesh_type != 2 || !is_inside_tree() || !get_enabled()) return;
	TerrainScatter *ts = get_scatter();
	if (!ts) return;
	const PackedVector3Array cl = get_centerline(1.f);
	const int n = cl.size();
	if (n < 2) return;
	const std::vector<float> ws = widths_along(n);
	const bool simulated = uses_simulated_levels() && sim_levels.size() == n;
	auto H = [&](float x, float z) { return ts->get_terrain_height(Vector3(x, 0.f, z)); };
	const float reach_extra = shoulder_width + std::min(10.f, get_slope_reach()) + 2.f;
	const std::vector<float> dd_bank = bed_offsets_along(n); // P8 + plunge pools
	bank.resize(n);
	for (int i = 0; i < n; i++) {
		BankSample &b = bank[i];
		const Vector3 a = cl[std::max(0, i - 1)], c = cl[std::min(n - 1, i + 1)];
		Vector2 dir(c.x - a.x, c.z - a.z);
		dir = dir.length() > 1e-6f ? dir.normalized() : Vector2(0.f, 1.f);
		b.x = cl[i].x;
		b.z = cl[i].z;
		b.nx = -dir.y;
		b.nz = dir.x;
		b.hw = 0.5f * ws[i];
		const float hb = H(b.x, b.z);
		b.bed = std::isfinite(hb) ? hb : cl[i].y - get_surface_offset();
		const float sl = simulated ? (float)sim_levels[i] : NAN;
		b.level = std::isfinite(sl) ? sl : b.bed + dd_bank[i] + water_level; // a pool's extra depth doesn't lower the water
		for (int side = 0; side < 2; side++) { // the crest: the highest ground on this side, from the edge out to the reach
			const float sg = side == 0 ? 1.f : -1.f;
			float crest = -1e30f, at = b.hw;
			for (float d = std::max(0.25f, b.hw * 0.5f); d <= b.hw + reach_extra; d += 0.5f) {
				const float h = H(b.x + sg * b.nx * d, b.z + sg * b.nz * d);
				if (!std::isfinite(h)) break; // off the terrain: nothing holds the water beyond
				if (h > crest) {
					crest = h;
					at = d;
				}
			}
			b.crest[side] = crest;
			b.edge[side] = at;
		}
		if (i > 0) bank_len += Vector2(cl[i].x - cl[i - 1].x, cl[i].z - cl[i - 1].z).length();
	}
}

// The samples belonging to curve point p_index: half way to each neighbour.
static void point_span(const Ref<Curve3D> &p_c, int p_index, int p_samples, int &r_a, int &r_b) {
	const int pc = (int)p_c->get_point_count();
	const float len = (float)p_c->get_baked_length();
	auto off = [&](int i) { return i <= 0 ? 0.f : (i >= pc - 1 ? len : (float)p_c->get_closest_offset(p_c->get_point_position(i))); };
	const float here = off(p_index);
	const float lo = p_index > 0 ? 0.5f * (off(p_index - 1) + here) : 0.f;
	const float hi = p_index < pc - 1 ? 0.5f * (here + off(p_index + 1)) : len;
	const float k = len > 1e-4f ? (float)(p_samples - 1) / len : 0.f;
	r_a = std::max(0, std::min(p_samples - 1, (int)std::floor(lo * k)));
	r_b = std::max(r_a, std::min(p_samples - 1, (int)std::ceil(hi * k)));
}

bool ScatterPath::get_point_freeboard(int p_index, float &r_freeboard, int &r_side) const {
	const Ref<Curve3D> c = get_curve();
	if (bank.empty() || c.is_null() || p_index < 0 || p_index >= c->get_point_count()) return false;
	int a, b;
	point_span(c, p_index, (int)bank.size(), a, b);
	r_freeboard = 1e30f;
	r_side = 0;
	for (int i = a; i <= b; i++)
		for (int s = 0; s < 2; s++) {
			const float f = bank[i].crest[s] - bank[i].level;
			if (f < r_freeboard) {
				r_freeboard = f;
				r_side = s;
			}
		}
	return r_freeboard < 1e29f;
}

void ScatterPath::get_bank_marks(PackedVector3Array &r_red, PackedVector3Array &r_yellow) const {
	r_red.clear();
	r_yellow.clear();
	for (int i = 0; i < (int)bank.size(); i += 2) {
		const BankSample &b = bank[i];
		for (int s = 0; s < 2; s++) {
			const float f = b.crest[s] - b.level;
			if (f >= 0.15f) continue;
			const float sg = s == 0 ? 1.f : -1.f;
			const Vector3 p(b.x + sg * b.nx * b.edge[s], std::max(b.level, b.crest[s]), b.z + sg * b.nz * b.edge[s]);
			(f < 0.f ? r_red : r_yellow).push_back(p);
		}
	}
}

float ScatterPath::suggest_widen(int p_index) const {
	if (!uses_simulated_levels()) return 0.f; // fixed-level water sits water_level above the bed however wide it is
	const Ref<Curve3D> c = get_curve();
	if (bank.empty() || c.is_null() || p_index < 0 || p_index >= c->get_point_count()) return 0.f;
	int a, b;
	point_span(c, p_index, (int)bank.size(), a, b);
	float widen = 0.f;
	for (int i = a; i <= b; i++) {
		const BankSample &s = bank[i];
		const float f = std::min(s.crest[0], s.crest[1]) - s.level;
		if (f >= 0.15f) continue;
		// Manning: discharge ~ width x depth^(5/3), so for the same water a channel W wide and d deep needs
		// W x (d / d')^(5/3) to run d' deep. Lower the water by what it lacks to sit 15 cm under the banks.
		const float d = std::max(0.05f, s.level - s.bed);
		const float target = std::max(0.35f * d, d - (0.15f - f));
		const float w = 2.f * s.hw;
		widen = std::max(widen, std::min(4.f * w, w * (std::pow(d / target, 5.f / 3.f) - 1.f)));
	}
	return std::ceil(widen * 10.f) / 10.f; // 10 cm steps
}

float ScatterPath::suggest_water_level() const {
	if (bank.empty()) return NAN;
	float lowest = 1e30f; // the smallest bank height over the bed
	for (const BankSample &s : bank) lowest = std::min(lowest, std::min(s.crest[0], s.crest[1]) - s.bed);
	return lowest < 1e29f ? std::max(0.f, lowest - 0.1f) : NAN;
}

void ScatterPath::clear_simulation() {
	cancel_simulation();
	if (!sim_active) return;
	const Dictionary before = sim_snapshot(); // P6: undoable
	sim_active = false;
	sim_in_master = false;
	sim_stale = false;
	sim_overflow_points.clear();
	sim_levels.clear();
	sim_message = String();
	refresh_warnings();
	rebuild_surface_mesh(); // back to the fixed-level water
	commit_sim_change("Clear river simulation", before);
}

// The water surface from a simulation: a grid over the wet cells and one ring around them (at the neighbours' level,
// so the edge tucks under the bank), with the simulated flow, speed, steepness and foam per vertex for the shader.
void ScatterPath::build_sim_mesh(const sc::RiverSim &S, const std::vector<int> *p_owner, int p_me) {
	ensure_mesh_node();
	const int nx = S.nx, nz = S.nz, n = nx * nz;
	std::vector<uint8_t> wet(n, 0), inset(n, 0);
	auto in = [&](int x, int z) { return x >= 0 && z >= 0 && x < nx && z < nz; };
	// How steeply the bed drops in the direction the water flows (rise over run, >= 0): a fall's lip and face, a chute.
	// Along the flow, not to any neighbour: the bank walls beside the water are steep too, and counting them raised a
	// rim of "fall" water all along the banks (a toothed edge on every diagonal stretch).
	auto bed_at = [&](float fx, float fz, float fallback) { // bilinear, cell units
		const int x0 = (int)std::floor(fx), z0 = (int)std::floor(fz);
		const float tx = fx - (float)x0, tz = fz - (float)z0;
		float s = 0.f, w = 0.f;
		for (int k = 0; k < 4; k++) {
			const int xx = x0 + (k & 1), zz = z0 + (k >> 1);
			if (!in(xx, zz)) continue;
			const float b = S.b[S.idx(xx, zz)];
			if (b < -1.0e3f) continue;
			const float wk = ((k & 1) ? tx : 1.f - tx) * ((k >> 1) ? tz : 1.f - tz);
			s += b * wk;
			w += wk;
		}
		return w > 1e-4f ? s / w : fallback;
	};
	std::vector<float> drop(n, 0.f);
	for (int i : S.cells) {
		const float sp = std::sqrt(S.u[i] * S.u[i] + S.v[i] * S.v[i]);
		if (S.d[i] <= 0.004f || sp < 0.05f || S.b[i] < -1.0e3f) continue;
		const int x = i % nx, z = i / nx;
		const float down = bed_at((float)x + S.u[i] / sp, (float)z + S.v[i] / sp, S.b[i]);
		drop[i] = std::max(0.f, (S.b[i] - down) / S.cell);
	}
	// a fall's sheet can be thin (it's shown at least MIN_SHOWN deep), but the film beside it is not drawn as a fall;
	// thin water anywhere else is creeping up a bank, which would draw the bank's stair-stepped grid outline
	for (int i : S.cells)
		if (S.d[i] > 0.025f || (S.d[i] > 0.012f && drop[i] > 0.25f)) wet[i] = 1;
	// surface: thin sheets (rapids) lifted to at least MIN_SHOWN above the ground, so the water and the terrain don't
	// flicker through each other; then smoothed twice over the wet 3x3 (the grid's steps would show), never below that
	const float MIN_SHOWN = 0.06f;
	// Falls: on a steep bed the simulated sheet is mm thin, and the flat triangles between grid vertices cut through
	// the rock that bulges between them (the lip, ledges), so the rock shows through the water. Show it thicker there:
	// sim_fall_thickness where the bed drops along the flow at a grade of 1 (45 deg) or more, less on gentler drops,
	// nothing on flat water (pools stay exactly as simulated) and nothing beside a bank.
	std::vector<float> extra(n, 0.f);
	if (sim_fall_thickness > 0.f) {
		for (int i : S.cells)
			if (wet[i]) extra[i] = sim_fall_thickness * std::min(1.f, std::max(0.f, (drop[i] - 0.15f) / 0.85f));
	}
	std::vector<float> surf(n, 0.f), fu(n, 0.f), fv(n, 0.f), tmp(n, 0.f);
	for (int i : S.cells)
		if (wet[i]) {
			surf[i] = S.b[i] + std::max(S.d[i], MIN_SHOWN) + extra[i];
			fu[i] = S.u[i];
			fv[i] = S.v[i];
			inset[i] = 1;
		}
	{ // the flow once over the wet 3x3: the shader moves its waves and foam along it, so cell-to-cell jitter would show
		std::vector<float> su(n, 0.f), sv(n, 0.f);
		for (int i : S.cells) {
			if (!wet[i]) continue;
			const int x = i % nx, z = i / nx;
			float a = 0.f, b = 0.f;
			int c = 0;
			for (int dz = -1; dz <= 1; dz++)
				for (int dx = -1; dx <= 1; dx++) {
					if (!in(x + dx, z + dz) || !wet[S.idx(x + dx, z + dz)]) continue;
					a += S.u[S.idx(x + dx, z + dz)];
					b += S.v[S.idx(x + dx, z + dz)];
					c++;
				}
			su[i] = a / (float)c;
			sv[i] = b / (float)c;
		}
		fu.swap(su);
		fv.swap(sv);
	}
	for (int pass = 0; pass < 2; pass++) {
		for (int z = 0; z < nz; z++)
			for (int x = 0; x < nx; x++) {
				const int i = S.idx(x, z);
				if (!wet[i]) continue;
				float s = 0.f;
				int c = 0;
				for (int dz = -1; dz <= 1; dz++)
					for (int dx = -1; dx <= 1; dx++) {
						if (!in(x + dx, z + dz)) continue;
						const int j = S.idx(x + dx, z + dz);
						if (!wet[j]) continue;
						s += surf[j];
						c++;
					}
				tmp[i] = std::max(s / (float)c, S.b[i] + 0.5f * MIN_SHOWN + extra[i]); // the smoothing never thins a fall again
			}
		for (int i : S.cells)
			if (wet[i]) surf[i] = tmp[i];
	}
	for (int z = 0; z < nz; z++) // the ring: dry neighbours take the mean flow of their wet neighbours, and a level just
		// under their own ground, so the water surface dips into the bank and the shoreline is where it meets the terrain
		for (int x = 0; x < nx; x++) {
			const int i = S.idx(x, z);
			if (wet[i]) continue;
			float s = 0.f, su = 0.f, sv = 0.f;
			int c = 0;
			for (int dz = -1; dz <= 1; dz++)
				for (int dx = -1; dx <= 1; dx++) {
					if (!in(x + dx, z + dz)) continue;
					const int j = S.idx(x + dx, z + dz);
					if (!wet[j]) continue;
					s += surf[j];
					su += fu[j];
					sv += fv[j];
					c++;
				}
			if (c == 0) continue;
			const float level = s / (float)c;
			surf[i] = S.b[i] > -1.0e3f ? std::min(level, S.b[i] - 0.15f) : level - 0.3f; // (off the terrain: just below the water)
			fu[i] = su / (float)c;
			fv[i] = sv / (float)c;
			inset[i] = 2;
		}
	// the quads to build: at least one wet corner, and (in a shared simulation) this river owns its first wet corner,
	// so where two rivers meet every quad is built exactly once and both meshes use the same heights: no seam
	std::vector<int> quads; // index of the quad's (x, z) corner
	std::vector<uint8_t> used(n, 0);
	for (int z = 0; z + 1 < nz; z++)
		for (int x = 0; x + 1 < nx; x++) {
			const int c4[4] = { S.idx(x, z), S.idx(x + 1, z), S.idx(x, z + 1), S.idx(x + 1, z + 1) };
			if (!inset[c4[0]] || !inset[c4[1]] || !inset[c4[2]] || !inset[c4[3]]) continue;
			int first_wet = -1;
			for (int k = 0; k < 4 && first_wet < 0; k++)
				if (inset[c4[k]] == 1) first_wet = c4[k];
			if (first_wet < 0) continue; // ring cells only: it would float over dry ground
			if (p_owner && (*p_owner)[first_wet] != p_me) continue;
			quads.push_back(c4[0]);
			for (int k = 0; k < 4; k++) used[c4[k]] = 1;
		}
	// foam per cell: whitewater where the flow nears critical (Froude number about 1: over lips, down chutes and falls),
	// not wherever it's fast (a deep river runs fast and smooth); eddies add a little where the water moves. Faded out
	// in water only a few cm deep (the edges: there the shader's shoreline foam takes over), then smoothed over the
	// 3x3, so it comes in patches rather than cell by cell.
	std::vector<float> foam_c(n, 0.f);
	{
		auto vel = [&](int i, int xx, int zz, bool p_u) {
			if (!in(xx, zz)) return p_u ? fu[i] : fv[i];
			const int j = S.idx(xx, zz);
			return inset[j] ? (p_u ? fu[j] : fv[j]) : (p_u ? fu[i] : fv[i]);
		};
		std::vector<float> raw(n, 0.f);
		for (int i : S.cells) {
			if (!wet[i]) continue;
			const int x = i % nx, z = i / nx;
			const float sp = std::sqrt(fu[i] * fu[i] + fv[i] * fv[i]);
			const float curl = (vel(i, x + 1, z, false) - vel(i, x - 1, z, false)) / (2.f * S.cell) - (vel(i, x, z + 1, true) - vel(i, x, z - 1, true)) / (2.f * S.cell);
			const float fr = sp / std::sqrt(9.81f * std::max(0.02f, S.d[i]));
			const float moving = std::min(1.f, std::max(0.f, sp - 0.3f));
			const float deep = std::min(1.f, std::max(0.f, (S.d[i] - 0.03f) / 0.12f)) + std::min(1.f, drop[i]); // a fall's sheet is thin but white
			raw[i] = std::min(1.f, deep) * std::min(1.f, std::max(0.f, (fr - 0.8f) / 0.5f) + std::min(0.35f, std::fabs(curl) * 0.15f) * moving);
		}
		for (int i = 0; i < n; i++) {
			if (!inset[i]) continue;
			const int x = i % nx, z = i / nx;
			float s = 0.f;
			int c = 0;
			for (int dz = -1; dz <= 1; dz++)
				for (int dx = -1; dx <= 1; dx++) {
					if (!in(x + dx, z + dz) || !wet[S.idx(x + dx, z + dz)]) continue;
					s += raw[S.idx(x + dx, z + dz)];
					c++;
				}
			foam_c[i] = c > 0 ? s / (float)c : 0.f;
		}
	}
	std::vector<int> vi(n, -1);
	Ref<SurfaceTool> st;
	st.instantiate();
	st->begin(Mesh::PRIMITIVE_TRIANGLES);
	st->set_custom_format(0, SurfaceTool::CUSTOM_RGBA_FLOAT); // flow x, flow z, -speed (absolute), steepness
	st->set_custom_format(1, SurfaceTool::CUSTOM_RGBA_FLOAT); // foam, depth
	const float uvs = std::max(0.01f, uv_scale);
	int count = 0;
	for (int z = 0; z < nz; z++)
		for (int x = 0; x < nx; x++) {
			const int i = S.idx(x, z);
			if (!used[i]) continue;
			const float wx = S.ox + x * S.cell, wz = S.oz + z * S.cell;
			// the surface's slope from the wet vertices only: the ring dips under the bank, and counting it made every
			// edge vertex look steep (rapids foam and tilted normals all along the shore); the ring itself lies flat
			auto sat = [&](int xx, int zz, float fb) { return in(xx, zz) && wet[S.idx(xx, zz)] ? surf[S.idx(xx, zz)] : fb; };
			float gx = 0.f, gz = 0.f;
			if (wet[i]) {
				gx = (sat(x + 1, z, surf[i]) - sat(x - 1, z, surf[i])) / (2.f * S.cell);
				gz = (sat(x, z + 1, surf[i]) - sat(x, z - 1, surf[i])) / (2.f * S.cell);
			}
			const float steep = std::min(1.f, std::sqrt(gx * gx + gz * gz));
			const float sp = std::sqrt(fu[i] * fu[i] + fv[i] * fv[i]);
			const float foam = foam_c[i];
			st->set_uv(Vector2(wx, wz) / uvs);
			st->set_uv2(Vector2(wx, wz)); // metres, world X / Z: the flow below is in the same frame
			st->set_color(Color(1.f, 1.f, 1.f, 1.f)); // the simulation already slows the banks
			st->set_custom(0, sp > 1e-4f ? Color(fu[i] / sp, fv[i] / sp, -(sp + 0.001f), steep) : Color(1.f, 0.f, -0.001f, steep));
			st->set_custom(1, Color(foam, wet[i] ? S.d[i] + extra[i] : 0.f, 0.f, 0.f)); // falls: their shown depth, so they look as thick as they are
			// the normal from the shared surface's slope, so two rivers meeting get the same normals at the join (no seam)
			st->set_normal(Vector3(-gx, 1.f, -gz).normalized());
			st->add_vertex(Vector3(wx, surf[i], wz));
			vi[i] = count++;
		}
	for (int q : quads) {
		const int x = q % nx, z = q / nx;
		const int a = vi[S.idx(x, z)], b = vi[S.idx(x + 1, z)], c = vi[S.idx(x, z + 1)], d = vi[S.idx(x + 1, z + 1)];
		st->add_index(a); // clockwise seen from above = front face in Godot
		st->add_index(b);
		st->add_index(c);
		st->add_index(b);
		st->add_index(d);
		st->add_index(c);
	}
	if (count == 0) {
		UtilityFunctions::push_warning("ScatterPath '", get_name(), "': the simulation left no water (is the river over the terrain, with a channel?). The water is unchanged.");
		return;
	}
	st->generate_tangents();
	Ref<ArrayMesh> m = st->commit();
	if (m.is_null() || m->get_surface_count() == 0) return;
	m->surface_set_material(0, surface_material());
	surface_mesh = m;
	show_mesh();
}

PackedStringArray ScatterPath::_get_configuration_warnings() const {
	PackedStringArray w = TerrainArea::_get_configuration_warnings();
	if (sim_active && sim_stale) {
		w.push_back("The river simulation is out of date: the path, its settings or the terrain under it changed. Press Simulate river to update it (the old water stays until then).");
	}
	if (sim_active && sim_spill > 0.02f) {
		w.push_back(String("The simulated river overflows its channel: ") + String::num_int64((int64_t)std::lround(100.f * sim_spill)) +
				" % of the water spills out (red marks in the viewport). Deepen or widen the river, or lower sim_discharge.");
	}
	return w;
}

// Volume settings that mean nothing for a path are hidden (and not saved).
void ScatterPath::_validate_property(PropertyInfo &p_property) const {
	const StringName n = p_property.name;
	if (n == StringName("mode") || n == StringName("edge_falloff") || n == StringName("profile") || n == StringName("feather") ||
			n == StringName("also_block_scatter") || n == StringName("affect_all_layers") || n == StringName("affected_layers") || n == StringName("shape_radius") || n == StringName("reset_shape_now")) {
		p_property.usage = PROPERTY_USAGE_NONE;
		return;
	}
	if (n == StringName("amount") || n == StringName("apply_order") || n == StringName("clip_to_outline") || n == StringName("respect_protect") || n == StringName("add_regions") ||
			n == StringName("strokes") || n == StringName("stroke_offset") || n == StringName("Fill") || String(n).begins_with("fill_")) { // E1: areas only
		p_property.usage = PROPERTY_USAGE_NONE;
		return;
	}
	if (n == StringName("smoothing_length") || n == StringName("downhill")) {
		if (height_mode != 0) p_property.usage = PROPERTY_USAGE_STORAGE;
	}
	if (n == StringName("surface_offset") && height_mode == 1) p_property.usage = PROPERTY_USAGE_STORAGE;
	if (String(n).begins_with("step_") && !uses_bed_steps()) p_property.usage = PROPERTY_USAGE_STORAGE; // stepped bed: its settings when on
	if (n == StringName("bed_steps") && path_mode != 1) p_property.usage = PROPERTY_USAGE_STORAGE;
	// E1: the mesh settings that apply to the chosen mesh type only
	if (n == StringName("surface_mesh")) p_property.usage = PROPERTY_USAGE_STORAGE;
	const bool none = mesh_type == 0;
	if (none && (n == StringName("mesh_material") || n == StringName("mesh_extra_width") || n == StringName("mesh_spacing") || n == StringName("mesh_cross_segments") ||
				n == StringName("uv_scale") || n == StringName("mesh_cast_shadows") || n == StringName("rebuild_mesh_now"))) {
		p_property.usage = PROPERTY_USAGE_STORAGE;
	}
	if (n == StringName("rebuild_mesh_now") && none) p_property.usage = PROPERTY_USAGE_NONE;
	if (n == StringName("mesh_offset") && mesh_type != 1) p_property.usage = PROPERTY_USAGE_STORAGE;
	if (n == StringName("water_level") && mesh_type != 2) p_property.usage = PROPERTY_USAGE_STORAGE;
	// P4: the stored result is not edited by hand; the Simulation group only for water
	if (n == StringName("sim_active") || n == StringName("sim_signature") || n == StringName("sim_spill") || n == StringName("sim_overflow_points") ||
			n == StringName("sim_levels") || n == StringName("sim_in_master")) {
		p_property.usage = PROPERTY_USAGE_STORAGE;
		return;
	}
	if (String(n).begins_with("sim_") && mesh_type != 2) p_property.usage = n == StringName("sim_simulate_now") ? PROPERTY_USAGE_EDITOR : PROPERTY_USAGE_STORAGE;
	if (n == StringName("sim_cancel_now") || n == StringName("sim_clear_now") || n == StringName("sim_simulate_now")) {
		if (mesh_type != 2 && n != StringName("sim_simulate_now")) p_property.usage = PROPERTY_USAGE_NONE;
	}
	// P3: the Water group only for water; its colour values only with the Custom preset (the presets fill them)
	const String ns = String(n);
	if (ns.begins_with("water_") && ns != "water_level" && mesh_type != 2) p_property.usage = PROPERTY_USAGE_STORAGE;
	if ((n == StringName("water_absorption") || n == StringName("water_scatter_color") || n == StringName("water_turbidity")) && water_preset != 6) {
		p_property.usage = PROPERTY_USAGE_STORAGE;
	}
}

#define SP_BIND(NAME, VT) \
	ClassDB::bind_method(D_METHOD("set_" #NAME, "value"), &ScatterPath::set_##NAME); \
	ClassDB::bind_method(D_METHOD("get_" #NAME), &ScatterPath::get_##NAME); \
	ADD_PROPERTY(PropertyInfo(VT, #NAME), "set_" #NAME, "get_" #NAME);
#define SP_BIND_RANGE(NAME, VT, HINT) \
	ClassDB::bind_method(D_METHOD("set_" #NAME, "value"), &ScatterPath::set_##NAME); \
	ClassDB::bind_method(D_METHOD("get_" #NAME), &ScatterPath::get_##NAME); \
	ADD_PROPERTY(PropertyInfo(VT, #NAME, PROPERTY_HINT_RANGE, HINT), "set_" #NAME, "get_" #NAME);

void ScatterPath::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_path_mode", "value"), &ScatterPath::set_path_mode);
	ClassDB::bind_method(D_METHOD("get_path_mode"), &ScatterPath::get_path_mode);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "path_mode", PROPERTY_HINT_ENUM, "Road,River,Custom"), "set_path_mode", "get_path_mode");
	ADD_GROUP("Cross-section", "");
	SP_BIND_RANGE(width, Variant::FLOAT, "0.1,200,0.1,or_greater,suffix:m")
	SP_BIND_RANGE(shoulder_width, Variant::FLOAT, "0,100,0.1,or_greater,suffix:m")
	SP_BIND_RANGE(depth, Variant::FLOAT, "-20,50,0.01,or_less,or_greater,suffix:m")
	ClassDB::bind_method(D_METHOD("set_bank_curve", "curve"), &ScatterPath::set_bank_curve);
	ClassDB::bind_method(D_METHOD("get_bank_curve"), &ScatterPath::get_bank_curve);
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "bank_curve", PROPERTY_HINT_RESOURCE_TYPE, "Curve"), "set_bank_curve", "get_bank_curve");
	ClassDB::bind_method(D_METHOD("set_width_curve", "curve"), &ScatterPath::set_width_curve);
	ClassDB::bind_method(D_METHOD("get_width_curve"), &ScatterPath::get_width_curve);
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "width_curve", PROPERTY_HINT_RESOURCE_TYPE, "Curve"), "set_width_curve", "get_width_curve");
	SP_BIND(carve, Variant::BOOL)
	ADD_GROUP("Height", "");
	ClassDB::bind_method(D_METHOD("set_height_mode", "value"), &ScatterPath::set_height_mode);
	ClassDB::bind_method(D_METHOD("get_height_mode"), &ScatterPath::get_height_mode);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "height_mode", PROPERTY_HINT_ENUM, "Follow terrain smoothed,Follow curve"), "set_height_mode", "get_height_mode");
	SP_BIND_RANGE(smoothing_length, Variant::FLOAT, "0,500,0.5,or_greater,suffix:m")
	SP_BIND(downhill, Variant::BOOL)
	ADD_GROUP("Banks", "");
	ClassDB::bind_method(D_METHOD("set_bed_shape", "value"), &ScatterPath::set_bed_shape);
	ClassDB::bind_method(D_METHOD("get_bed_shape"), &ScatterPath::get_bed_shape);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "bed_shape", PROPERTY_HINT_ENUM, "Bowl,Flat"), "set_bed_shape", "get_bed_shape");
	SP_BIND_RANGE(max_cut, Variant::FLOAT, "0,50,0.1,or_greater,suffix:m")
	SP_BIND_RANGE(bank_angle, Variant::FLOAT, "0,89,0.5,degrees")
	SP_BIND_RANGE(steep_narrowing, Variant::FLOAT, "0,2,0.01")
	ADD_GROUP("Stepped bed", "");
	SP_BIND(bed_steps, Variant::BOOL)
	SP_BIND_RANGE(step_reach_slope, Variant::FLOAT, "0,10,0.05,or_greater,suffix:%")
	SP_BIND_RANGE(step_max_height, Variant::FLOAT, "0.05,20,0.05,or_greater,suffix:m")
	SP_BIND_RANGE(step_min_height, Variant::FLOAT, "0,5,0.01,or_greater,suffix:m")
	SP_BIND_RANGE(step_spacing, Variant::FLOAT, "0,200,0.5,or_greater,suffix:m")
	SP_BIND_RANGE(step_pool_depth, Variant::FLOAT, "0,2,0.01,or_greater")
	ADD_GROUP("Paint", "");
	SP_BIND(center_textures, Variant::PACKED_INT32_ARRAY)
	SP_BIND(shoulder_textures, Variant::PACKED_INT32_ARRAY)
	SP_BIND_RANGE(paint_strength, Variant::FLOAT, "0,1,0.01")
	SP_BIND_RANGE(shoulder_strength, Variant::FLOAT, "0,1,0.01")
	SP_BIND_RANGE(center_falloff, Variant::FLOAT, "0,20,0.05,or_greater,suffix:m")
	SP_BIND_RANGE(edge_noise, Variant::FLOAT, "0,5,0.01,or_greater,suffix:m")
	SP_BIND_RANGE(edge_noise_scale, Variant::FLOAT, "0.1,50,0.1,or_greater,suffix:m")
	SP_BIND_RANGE(blend_noise, Variant::FLOAT, "0,1,0.01")
	SP_BIND_RANGE(mix_scale, Variant::FLOAT, "0.1,50,0.1,or_greater,suffix:m")
	ADD_GROUP("Scatter", "");
	SP_BIND_RANGE(clearance, Variant::FLOAT, "0,50,0.1,or_greater,suffix:m")
	SP_BIND_RANGE(edge_density, Variant::FLOAT, "0,1,0.01")
	SP_BIND_RANGE(edge_scale, Variant::FLOAT, "0,1,0.01")
	ADD_GROUP("Width variation", "");
	SP_BIND_RANGE(width_random_min, Variant::FLOAT, "-50,50,0.05,or_less,or_greater,suffix:m")
	SP_BIND_RANGE(width_random_max, Variant::FLOAT, "-50,50,0.05,or_less,or_greater,suffix:m")
	SP_BIND_RANGE(width_random_scale, Variant::FLOAT, "0.5,500,0.5,or_greater,suffix:m")
	SP_BIND(width_random_seed, Variant::INT)
	SP_BIND(point_width_offsets, Variant::PACKED_FLOAT32_ARRAY)
	ClassDB::bind_method(D_METHOD("set_point_depth_offsets", "value"), &ScatterPath::set_point_depth_offsets);
	ClassDB::bind_method(D_METHOD("get_point_depth_offsets"), &ScatterPath::get_point_depth_offsets);
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_FLOAT32_ARRAY, "point_depth_offsets"), "set_point_depth_offsets", "get_point_depth_offsets");
	ClassDB::bind_method(D_METHOD("get_point_depth_offset", "index"), &ScatterPath::get_point_depth_offset);
	ClassDB::bind_method(D_METHOD("set_point_depth_offset", "index", "offset"), &ScatterPath::set_point_depth_offset);
	ClassDB::bind_method(D_METHOD("set_point_steps", "value"), &ScatterPath::set_point_steps);
	ClassDB::bind_method(D_METHOD("get_point_steps"), &ScatterPath::get_point_steps);
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_INT32_ARRAY, "point_steps", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_point_steps", "get_point_steps");
	ClassDB::bind_method(D_METHOD("get_point_step", "index"), &ScatterPath::get_point_step);
	ClassDB::bind_method(D_METHOD("set_point_step", "index", "mode"), &ScatterPath::set_point_step);
	ClassDB::bind_method(D_METHOD("set_point_fall_heights", "value"), &ScatterPath::set_point_fall_heights);
	ClassDB::bind_method(D_METHOD("get_point_fall_heights"), &ScatterPath::get_point_fall_heights);
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_FLOAT32_ARRAY, "point_fall_heights", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_point_fall_heights", "get_point_fall_heights");
	ClassDB::bind_method(D_METHOD("set_point_pool_depths", "value"), &ScatterPath::set_point_pool_depths);
	ClassDB::bind_method(D_METHOD("get_point_pool_depths"), &ScatterPath::get_point_pool_depths);
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_FLOAT32_ARRAY, "point_pool_depths", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_point_pool_depths", "get_point_pool_depths");
	ClassDB::bind_method(D_METHOD("set_point_pool_lengths", "value"), &ScatterPath::set_point_pool_lengths);
	ClassDB::bind_method(D_METHOD("get_point_pool_lengths"), &ScatterPath::get_point_pool_lengths);
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_FLOAT32_ARRAY, "point_pool_lengths", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_point_pool_lengths", "get_point_pool_lengths");
	ClassDB::bind_method(D_METHOD("get_point_step_value", "index", "which"), &ScatterPath::get_point_step_value);
	ClassDB::bind_method(D_METHOD("set_point_step_value", "index", "which", "value"), &ScatterPath::set_point_step_value);
	ClassDB::bind_method(D_METHOD("get_point_step_value_used", "index", "which"), &ScatterPath::get_point_step_value_used);
	BIND_CONSTANT(STEP_VALUE_HEIGHT);
	BIND_CONSTANT(STEP_VALUE_POOL_DEPTH);
	BIND_CONSTANT(STEP_VALUE_POOL_LENGTH);
	ClassDB::bind_method(D_METHOD("get_step_fall_marks"), &ScatterPath::get_step_fall_marks);
	ClassDB::bind_method(D_METHOD("get_step_fall_heights"), &ScatterPath::get_step_fall_heights);
	ClassDB::bind_method(D_METHOD("set_point_handle_modes", "value"), &ScatterPath::set_point_handle_modes);
	ClassDB::bind_method(D_METHOD("get_point_handle_modes"), &ScatterPath::get_point_handle_modes);
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_INT32_ARRAY, "point_handle_modes", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_point_handle_modes", "get_point_handle_modes");
	ClassDB::bind_method(D_METHOD("get_point_handle_mode", "index"), &ScatterPath::get_point_handle_mode);
	ADD_GROUP("Mesh", "");
	ClassDB::bind_method(D_METHOD("set_mesh_type", "value"), &ScatterPath::set_mesh_type);
	ClassDB::bind_method(D_METHOD("get_mesh_type"), &ScatterPath::get_mesh_type);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "mesh_type", PROPERTY_HINT_ENUM, "None,Road surface,Water surface"), "set_mesh_type", "get_mesh_type");
	ClassDB::bind_method(D_METHOD("set_mesh_material", "material"), &ScatterPath::set_mesh_material);
	ClassDB::bind_method(D_METHOD("get_mesh_material"), &ScatterPath::get_mesh_material);
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "mesh_material", PROPERTY_HINT_RESOURCE_TYPE, "BaseMaterial3D,ShaderMaterial"), "set_mesh_material", "get_mesh_material");
	SP_BIND_RANGE(mesh_offset, Variant::FLOAT, "0,1,0.005,or_greater,suffix:m")
	SP_BIND_RANGE(water_level, Variant::FLOAT, "-5,20,0.01,or_less,or_greater,suffix:m")
	SP_BIND_RANGE(mesh_extra_width, Variant::FLOAT, "0,5,0.05,or_greater,suffix:m")
	SP_BIND_RANGE(mesh_spacing, Variant::FLOAT, "0.25,10,0.05,or_greater,suffix:m")
	SP_BIND_RANGE(mesh_cross_segments, Variant::INT, "1,64,1")
	SP_BIND_RANGE(uv_scale, Variant::FLOAT, "0.05,100,0.05,or_greater,suffix:m")
	SP_BIND(mesh_cast_shadows, Variant::BOOL)
	ADD_GROUP("Water", "water_");
	ClassDB::bind_method(D_METHOD("set_water_preset", "value"), &ScatterPath::set_water_preset);
	ClassDB::bind_method(D_METHOD("get_water_preset"), &ScatterPath::get_water_preset);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "water_preset", PROPERTY_HINT_ENUM, "Material,Clear stream,Turquoise (glacial),Green river,Dark forest creek,Muddy,Custom"), "set_water_preset", "get_water_preset");
	SP_BIND(water_absorption, Variant::VECTOR3)
	ClassDB::bind_method(D_METHOD("set_water_scatter_color", "value"), &ScatterPath::set_water_scatter_color);
	ClassDB::bind_method(D_METHOD("get_water_scatter_color"), &ScatterPath::get_water_scatter_color);
	ADD_PROPERTY(PropertyInfo(Variant::COLOR, "water_scatter_color", PROPERTY_HINT_COLOR_NO_ALPHA), "set_water_scatter_color", "get_water_scatter_color");
	SP_BIND_RANGE(water_turbidity, Variant::FLOAT, "0,4,0.01")
	ClassDB::bind_method(D_METHOD("set_water_flow_direction", "value"), &ScatterPath::set_water_flow_direction);
	ClassDB::bind_method(D_METHOD("get_water_flow_direction"), &ScatterPath::get_water_flow_direction);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "water_flow_direction", PROPERTY_HINT_ENUM, "Downstream (drawing direction),Upstream"), "set_water_flow_direction", "get_water_flow_direction");
	SP_BIND_RANGE(water_flow_speed, Variant::FLOAT, "0,5,0.01,or_greater")
	SP_BIND_RANGE(water_flow_turn, Variant::FLOAT, "-90,90,0.5,degrees")
	SP_BIND_RANGE(water_wave_strength, Variant::FLOAT, "0,3,0.01,or_greater")
	SP_BIND_RANGE(water_wave_size, Variant::FLOAT, "0.1,5,0.01,or_greater")
	SP_BIND_RANGE(water_foam, Variant::FLOAT, "0,3,0.01,or_greater")
	SP_BIND_RANGE(water_rapids, Variant::FLOAT, "0,3,0.01,or_greater")
	SP_BIND_RANGE(water_refraction, Variant::FLOAT, "0,3,0.01,or_greater")
	SP_BIND_RANGE(water_reflectivity, Variant::FLOAT, "0,3,0.01,or_greater")
	SP_BIND_RANGE(water_caustics, Variant::FLOAT, "0,3,0.01,or_greater")
	SP_BIND_RANGE(water_shore_softness, Variant::FLOAT, "0,5,0.01,or_greater")
	ClassDB::bind_method(D_METHOD("reverse_path"), &ScatterPath::reverse_path);
	ADD_GROUP("Simulation", "sim_");
	SP_BIND_RANGE(sim_discharge, Variant::FLOAT, "0,500,0.01,or_greater,suffix:m³/s")
	SP_BIND_RANGE(sim_resolution, Variant::FLOAT, "0,8,0.05,or_greater,suffix:m")
	SP_BIND_RANGE(sim_corridor, Variant::FLOAT, "0,50,0.5,or_greater,suffix:m")
	SP_BIND_RANGE(sim_max_time, Variant::FLOAT, "10,7200,10,or_greater,suffix:s")
	SP_BIND_RANGE(sim_roughness, Variant::FLOAT, "0.02,0.2,0.005,or_greater")
	SP_BIND_RANGE(sim_fall_thickness, Variant::FLOAT, "0,2,0.01,or_greater,suffix:m")
	SP_BIND(sim_resimulate_on_change, Variant::BOOL)
	ClassDB::bind_method(D_METHOD("get_btn_simulate"), &ScatterPath::get_btn_simulate);
	ClassDB::bind_method(D_METHOD("get_btn_cancel_sim"), &ScatterPath::get_btn_cancel_sim);
	ClassDB::bind_method(D_METHOD("get_btn_clear_sim"), &ScatterPath::get_btn_clear_sim);
	ADD_PROPERTY(PropertyInfo(Variant::CALLABLE, "sim_simulate_now", PROPERTY_HINT_TOOL_BUTTON, "Simulate river,Play", PROPERTY_USAGE_EDITOR), "", "get_btn_simulate");
	ADD_PROPERTY(PropertyInfo(Variant::CALLABLE, "sim_cancel_now", PROPERTY_HINT_TOOL_BUTTON, "Cancel simulation,Stop", PROPERTY_USAGE_EDITOR), "", "get_btn_cancel_sim");
	ADD_PROPERTY(PropertyInfo(Variant::CALLABLE, "sim_clear_now", PROPERTY_HINT_TOOL_BUTTON, "Clear simulation,Clear", PROPERTY_USAGE_EDITOR), "", "get_btn_clear_sim");
	// the result, saved with the scene (the mesh is in surface_mesh)
	SP_BIND(sim_active, Variant::BOOL)
	SP_BIND(sim_signature, Variant::STRING)
	SP_BIND(sim_spill, Variant::FLOAT)
	SP_BIND(sim_overflow_points, Variant::PACKED_VECTOR3_ARRAY)
	SP_BIND(sim_levels, Variant::PACKED_FLOAT32_ARRAY)
	SP_BIND(sim_in_master, Variant::BOOL)
	ClassDB::bind_method(D_METHOD("add_branch", "near"), &ScatterPath::add_branch);
	ClassDB::bind_method(D_METHOD("compute_bank_report"), &ScatterPath::compute_bank_report);
	ClassDB::bind_method(D_METHOD("_on_sim_result_changed"), &ScatterPath::_on_sim_result_changed);
	ClassDB::bind_method(D_METHOD("preview_surface_mesh"), &ScatterPath::preview_surface_mesh);
	ClassDB::bind_method(D_METHOD("start_simulation"), &ScatterPath::start_simulation);
	ClassDB::bind_method(D_METHOD("cancel_simulation"), &ScatterPath::cancel_simulation);
	ClassDB::bind_method(D_METHOD("clear_simulation"), &ScatterPath::clear_simulation);
	ClassDB::bind_method(D_METHOD("is_simulating"), &ScatterPath::is_simulating);
	ClassDB::bind_method(D_METHOD("get_sim_status"), &ScatterPath::get_sim_status);
	ADD_GROUP("Mesh", "");
	ClassDB::bind_method(D_METHOD("get_btn_rebuild_mesh"), &ScatterPath::get_btn_rebuild_mesh);
	ADD_PROPERTY(PropertyInfo(Variant::CALLABLE, "rebuild_mesh_now", PROPERTY_HINT_TOOL_BUTTON, "Rebuild mesh,Reload", PROPERTY_USAGE_EDITOR), "", "get_btn_rebuild_mesh");
	ClassDB::bind_method(D_METHOD("set_surface_mesh", "mesh"), &ScatterPath::set_surface_mesh);
	ClassDB::bind_method(D_METHOD("get_surface_mesh"), &ScatterPath::get_surface_mesh);
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "surface_mesh", PROPERTY_HINT_RESOURCE_TYPE, "ArrayMesh", PROPERTY_USAGE_STORAGE), "set_surface_mesh", "get_surface_mesh");
	ClassDB::bind_method(D_METHOD("rebuild_surface_mesh"), &ScatterPath::rebuild_surface_mesh);
	ClassDB::bind_method(D_METHOD("get_point_width_offset", "index"), &ScatterPath::get_point_width_offset);
	ClassDB::bind_method(D_METHOD("set_point_width_offset", "index", "offset"), &ScatterPath::set_point_width_offset);
	ClassDB::bind_method(D_METHOD("get_centerline", "spacing"), &ScatterPath::get_centerline, DEFVAL(1.f));
	ClassDB::bind_method(D_METHOD("get_length"), &ScatterPath::get_length);
	ClassDB::bind_method(D_METHOD("get_cross_section_at", "offset"), &ScatterPath::get_cross_section_at);
}
