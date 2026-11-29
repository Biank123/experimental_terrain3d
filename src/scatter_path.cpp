#include "scatter_path.h"

#include <algorithm>
#include <cmath>

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>

#include "core/outline_edit.h"
#include "terrain_scatter.h"

using namespace godot;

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
	}
	notify_property_list_changed();
	notify_changed();
	update_gizmos();
}

void ScatterPath::set_height_mode(int v) {
	height_mode = std::min(1, std::max(0, v));
	notify_property_list_changed();
	if (height_mode == 0) drape_on_terrain();
	notify_changed();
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
	return 0.5f * (width * m + po + extra) + shoulder_width + clearance + edge_noise + 0.5f * center_falloff + 1.f;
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
	Array a = ScatterVolume::get_curve_data();
	PackedFloat32Array w;
	const Ref<Curve3D> c = get_curve();
	const int n = c.is_valid() ? (int)c->get_point_count() : 0;
	w.resize(n);
	for (int i = 0; i < n; i++) w.set(i, get_point_width_offset(i));
	a.push_back(w);
	return a;
}

void ScatterPath::set_curve_data(const Array &p_data) {
	if (p_data.size() > 3) point_width_offsets = p_data[3]; // set first: the base re-scatters once at its end
	ScatterVolume::set_curve_data(p_data);
	update_gizmos();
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

// Volume settings that mean nothing for a path are hidden (and not saved).
void ScatterPath::_validate_property(PropertyInfo &p_property) const {
	const StringName n = p_property.name;
	if (n == StringName("mode") || n == StringName("edge_falloff") || n == StringName("profile") || n == StringName("feather") ||
			n == StringName("also_block_scatter") || n == StringName("shape_radius") || n == StringName("reset_shape_now")) {
		p_property.usage = PROPERTY_USAGE_NONE;
		return;
	}
	if (n == StringName("smoothing_length") || n == StringName("downhill")) {
		if (height_mode != 0) p_property.usage = PROPERTY_USAGE_STORAGE;
	}
	if (n == StringName("surface_offset") && height_mode == 1) p_property.usage = PROPERTY_USAGE_STORAGE;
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
	ClassDB::bind_method(D_METHOD("get_point_width_offset", "index"), &ScatterPath::get_point_width_offset);
	ClassDB::bind_method(D_METHOD("set_point_width_offset", "index", "offset"), &ScatterPath::set_point_width_offset);
	ClassDB::bind_method(D_METHOD("get_centerline", "spacing"), &ScatterPath::get_centerline, DEFVAL(1.f));
	ClassDB::bind_method(D_METHOD("get_length"), &ScatterPath::get_length);
	ClassDB::bind_method(D_METHOD("get_cross_section_at", "offset"), &ScatterPath::get_cross_section_at);
}
