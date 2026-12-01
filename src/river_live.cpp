#include "river_live.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include <godot_cpp/classes/area3d.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/capsule_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/cylinder_shape3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/shape3d.hpp>
#include <godot_cpp/classes/sphere_shape3d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/visual_instance3d.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "core/river_live.h"
#include "terrain_path.h"

using namespace godot;

namespace {

// A water mesh's arrays, taken on the main thread, made into the map on the worker.
struct MeshData {
	PackedVector3Array vert;
	PackedVector2Array uv2;
	PackedFloat32Array c0, c1;
	PackedColorArray col;
	PackedInt32Array index;
	float flow = 0.9f, edge = 0.3f, max_flow = 2.5f, mult = 1.f; // the material's, as the shader uses them
	float depth = 1.f; // fixed-level water
};

void add_mesh(const MeshData &m, sc::WaterMap &r_map) {
	const int n = m.vert.size();
	if (m.uv2.size() != n || m.c0.size() != n * 4) return;
	const bool has_c1 = m.c1.size() == n * 4, has_col = m.col.size() == n;
	const int ni = m.index.size() > 0 ? m.index.size() : n;
	const Vector3 *vp = m.vert.ptr();
	const Vector2 *uv = m.uv2.ptr();
	for (int t = 0; t + 2 < ni; t += 3) {
		int id[3];
		for (int k = 0; k < 3; k++) id[k] = m.index.size() > 0 ? (int)m.index[t + k] : t + k;
		if (id[0] >= n || id[1] >= n || id[2] >= n) continue;
		// the current is in UV2 space: UV2 to world, over this triangle
		const Vector3 e1 = vp[id[1]] - vp[id[0]], e2 = vp[id[2]] - vp[id[0]];
		const Vector2 u1 = uv[id[1]] - uv[id[0]], u2 = uv[id[2]] - uv[id[0]];
		const float det = u1.x * u2.y - u1.y * u2.x;
		sc::WaterMap::Vert v[3];
		for (int k = 0; k < 3; k++) {
			const int i = id[k];
			const float *c = m.c0.ptr() + i * 4;
			float speed, depth;
			if (c[2] < 0.f) { // simulated: m/s
				speed = -c[2] * m.mult;
				depth = has_c1 ? m.c1[i * 4 + 1] : m.depth;
			} else {
				speed = m.flow * m.mult * c[2] * (m.edge + (1.f - m.edge) * (has_col ? m.col[i].a : 1.f));
				depth = m.depth;
			}
			speed = std::min(speed, m.max_flow);
			Vector2 dir;
			if (std::fabs(det) > 1e-10f) {
				const float s = (c[0] * u2.y - c[1] * u2.x) / det, q = (u1.x * c[1] - u1.y * c[0]) / det;
				dir = Vector2(e1.x * s + e2.x * q, e1.z * s + e2.z * q);
				dir = dir.length() > 1e-6f ? dir.normalized() : Vector2();
			}
			const float wave = depth > 0.015f ? std::min(3.f, std::max(0.9f, std::sqrt(9.81f * depth))) : 0.f;
			v[k] = { vp[i].x, vp[i].y, vp[i].z, dir.x * speed, dir.y * speed, wave };
		}
		r_map.add_triangle(v[0], v[1], v[2]);
	}
}

// The collision shapes of one node in the group (looked up again every second).
struct Body {
	std::vector<uint64_t> shapes;
	uint64_t visual = 0; // no shapes: something visible instead
	double next = 0.0;
	std::map<uint64_t, sc::LiveShape::Pose> last;
	double seen = 0.0;
};

struct State {
	std::vector<TerrainPath *> paths;
	std::map<uint64_t, Body> bodies;
	bool dirty = true; // the map has to be made again
	uint64_t frame = UINT64_MAX;
	double time = 0.0, behind = 0.0, quiet = 0.0;
	Ref<ImageTexture> tex;
	std::vector<RID> mats; // materials that were given the texture
	bool shown = false;
	int shown_x = 0, shown_z = 0;
	// the worker's, while task >= 0
	int64_t task = -1;
	sc::WaterMap map;
	bool map_changed = false;
	std::vector<MeshData> meshes;
	sc::RiverLive live;
	std::vector<sc::LiveShape> shapes;
	std::vector<float> out;
	std::vector<uint16_t> half;
	float focus_x = 0.f, focus_z = 0.f;
	int steps = 1;
	bool has_focus = false;
};
State *S = nullptr;

void work() {
	State &s = *S;
	if (!s.meshes.empty() || s.map_changed) {
		s.map.tiles.clear();
		for (const MeshData &m : s.meshes) add_mesh(m, s.map);
		s.meshes.clear();
	}
	if (s.has_focus) s.live.follow(s.focus_x, s.focus_z, s.map, s.map_changed);
	s.map_changed = false;
	if (!s.live.placed) return;
	s.live.run(s.shapes, s.steps);
	s.live.output(s.out);
	s.half.resize(s.out.size());
	for (size_t i = 0; i < s.out.size(); i++) s.half[i] = Math::make_half_float(s.out[i]);
}

void wait() {
	if (!S || S->task < 0) return;
	WorkerThreadPool::get_singleton()->wait_for_task_completion(S->task);
	S->task = -1;
}

Ref<ShaderMaterial> water_material(TerrainPath *p) {
	const Ref<ArrayMesh> m = p->get_surface_mesh();
	if (m.is_null() || m->get_surface_count() == 0) return Ref<ShaderMaterial>();
	return m->surface_get_material(0);
}

bool is_live(TerrainPath *p) {
	return p->get_mesh_type() == 2 && p->get_enabled() && p->get_live_strength() > 0.f && p->is_visible_in_tree() && p->get_surface_mesh().is_valid();
}

void hide() { // the rivers as they are without it
	if (!S->shown) return;
	for (const RID &r : S->mats) RenderingServer::get_singleton()->material_set_param(r, "live_rect", Vector4());
	S->shown = false;
}

void take_meshes() {
	State &s = *S;
	s.meshes.clear();
	hide();
	s.mats.clear();
	float strength = 0.f;
	for (TerrainPath *p : s.paths) {
		if (!is_live(p)) continue;
		strength = std::max(strength, p->get_live_strength());
		const Ref<ArrayMesh> m = p->get_surface_mesh();
		const Array a = m->get_surface_count() > 0 ? m->surface_get_arrays(0) : Array();
		if (a.size() < Mesh::ARRAY_MAX) continue;
		MeshData d;
		d.vert = a[Mesh::ARRAY_VERTEX];
		d.uv2 = a[Mesh::ARRAY_TEX_UV2];
		d.c0 = a[Mesh::ARRAY_CUSTOM0];
		d.c1 = a[Mesh::ARRAY_CUSTOM1];
		d.col = a[Mesh::ARRAY_COLOR];
		d.index = a[Mesh::ARRAY_INDEX];
		d.mult = p->get_water_flow_speed();
		d.depth = std::max(0.05f, p->get_water_level());
		const Ref<ShaderMaterial> sm = water_material(p);
		if (sm.is_valid()) {
			auto num = [&](const char *k, float def) {
				const Variant v = sm->get_shader_parameter(k);
				return v.get_type() == Variant::FLOAT || v.get_type() == Variant::INT ? (float)(double)v : def;
			};
			d.flow = num("flow_speed", d.flow);
			d.edge = num("edge_speed", d.edge);
			d.max_flow = num("max_flow_speed", d.max_flow);
			if (std::find(s.mats.begin(), s.mats.end(), sm->get_rid()) == s.mats.end()) s.mats.push_back(sm->get_rid());
		}
		s.meshes.push_back(d);
	}
	s.live.strength = strength;
	s.map_changed = true;
	s.dirty = false;
}

void pose_of(const Transform3D &p_xf, sc::LiveShape::Pose &r, Vector3 &r_scale) {
	r_scale = p_xf.basis.get_scale_abs();
	const Basis b = p_xf.basis.orthonormalized();
	for (int i = 0; i < 3; i++) {
		const Vector3 c = b.get_column(i);
		r.ax[i * 3] = c.x;
		r.ax[i * 3 + 1] = c.y;
		r.ax[i * 3 + 2] = c.z;
		r.o[i] = p_xf.origin[i];
	}
}

void find_shapes(Node *p_node, Body &r_body, bool p_root) {
	if (Object::cast_to<Area3D>(p_node) && !p_root) return; // detection zones aren't part of the body
	if (CollisionShape3D *c = Object::cast_to<CollisionShape3D>(p_node)) r_body.shapes.push_back(c->get_instance_id());
	if (!r_body.visual) {
		if (VisualInstance3D *vi = Object::cast_to<VisualInstance3D>(p_node))
			if (vi->is_class("GeometryInstance3D") && !vi->is_class("GPUParticles3D") && !vi->is_class("CPUParticles3D")) r_body.visual = vi->get_instance_id();
	}
	for (int i = 0; i < p_node->get_child_count(); i++) find_shapes(p_node->get_child(i), r_body, false);
}

// This body's shapes as they are now. False: nothing solid.
void gather(Node3D *p_node, Body &r_body, double p_time, std::vector<sc::LiveShape> &r_out) {
	if (p_time >= r_body.next) {
		r_body.shapes.clear();
		r_body.visual = 0;
		find_shapes(p_node, r_body, true);
		r_body.next = p_time + 1.0;
	}
	auto push = [&](uint64_t p_id, sc::LiveShape &l) {
		auto it = r_body.last.find(p_id);
		l.before = it != r_body.last.end() ? it->second : l.now;
		float d = 0.f;
		for (int k = 0; k < 3; k++) d += (l.now.o[k] - l.before.o[k]) * (l.now.o[k] - l.before.o[k]);
		if (d > 9.f) l.before = l.now; // teleported
		r_body.last[p_id] = l.now;
		r_out.push_back(l);
	};
	Vector3 sc3;
	for (uint64_t id : r_body.shapes) {
		CollisionShape3D *c = Object::cast_to<CollisionShape3D>(UtilityFunctions::instance_from_id((int64_t)id));
		if (!c || !c->is_inside_tree() || c->is_disabled()) {
			r_body.last.erase(id);
			continue;
		}
		const Ref<Shape3D> shape = c->get_shape();
		if (shape.is_null()) continue;
		sc::LiveShape l;
		pose_of(c->get_global_transform(), l.now, sc3);
		const float side = std::max(sc3.x, sc3.z);
		if (const SphereShape3D *q = Object::cast_to<SphereShape3D>(shape.ptr())) {
			l.type = sc::LiveShape::SPHERE;
			l.radius = q->get_radius() * side;
		} else if (const CapsuleShape3D *q = Object::cast_to<CapsuleShape3D>(shape.ptr())) {
			l.type = sc::LiveShape::CAPSULE;
			l.radius = q->get_radius() * side;
			l.half[1] = 0.5f * q->get_height() * sc3.y;
		} else if (const CylinderShape3D *q = Object::cast_to<CylinderShape3D>(shape.ptr())) {
			l.type = sc::LiveShape::CYLINDER;
			l.radius = q->get_radius() * side;
			l.half[1] = 0.5f * q->get_height() * sc3.y;
		} else if (const BoxShape3D *q = Object::cast_to<BoxShape3D>(shape.ptr())) {
			l.type = sc::LiveShape::BOX;
			const Vector3 h = q->get_size() * sc3 * 0.5f;
			for (int k = 0; k < 3; k++) l.half[k] = h[k];
		} else { // a convex or triangle shape: its bounds
			const Ref<ArrayMesh> dm = shape->get_debug_mesh();
			if (dm.is_null()) continue;
			const AABB bb = dm->get_aabb();
			Transform3D xf = c->get_global_transform();
			xf.origin = xf.xform(bb.get_center());
			pose_of(xf, l.now, sc3);
			l.type = sc::LiveShape::BOX;
			const Vector3 h = bb.size * sc3 * 0.45f;
			for (int k = 0; k < 3; k++) l.half[k] = h[k];
		}
		push(id, l);
	}
	if (r_body.shapes.empty() && r_body.visual) {
		VisualInstance3D *vi = Object::cast_to<VisualInstance3D>(UtilityFunctions::instance_from_id((int64_t)r_body.visual));
		if (vi && vi->is_inside_tree()) {
			const AABB bb = vi->get_aabb();
			Transform3D xf = vi->get_global_transform();
			xf.origin = xf.xform(bb.get_center());
			sc::LiveShape l;
			pose_of(xf, l.now, sc3);
			const Vector3 h = bb.size * sc3 * 0.5f;
			l.type = sc::LiveShape::CAPSULE;
			l.half[1] = h.y;
			l.radius = std::min(0.5f * (h.x + h.z), std::max(h.y, 0.01f));
			push(r_body.visual, l);
		}
	}
}

void upload() { // what the worker made
	State &s = *S;
	if (!s.live.placed || s.half.empty()) return;
	RenderingServer *rs = RenderingServer::get_singleton();
	static constexpr int N = sc::RiverLive::N;
	PackedByteArray bytes;
	bytes.resize((int64_t)s.half.size() * 2);
	memcpy(bytes.ptrw(), s.half.data(), s.half.size() * 2);
	const Ref<Image> img = Image::create_from_data(N, N, false, Image::FORMAT_RGBAH, bytes);
	if (s.tex.is_null()) s.tex = ImageTexture::create_from_image(img);
	else s.tex->update(img);
	if (!s.shown || s.shown_x != s.live.ox || s.shown_z != s.live.oz) {
		for (const RID &r : s.mats) {
			rs->material_set_param(r, "live_tex", s.tex->get_rid());
			rs->material_set_param(r, "live_rect", Vector4(s.live.ox * sc::RiverLive::DX, s.live.oz * sc::RiverLive::DX, sc::RiverLive::SIZE, 1.f));
		}
		s.shown = true;
		s.shown_x = s.live.ox;
		s.shown_z = s.live.oz;
	}
}

} // namespace

namespace river_live {

void add(TerrainPath *p_path) {
	if (Engine::get_singleton()->is_editor_hint()) return;
	if (!S) S = new State();
	wait();
	if (std::find(S->paths.begin(), S->paths.end(), p_path) == S->paths.end()) S->paths.push_back(p_path);
	S->dirty = true;
}

void remove(TerrainPath *p_path) {
	if (!S) return;
	auto it = std::find(S->paths.begin(), S->paths.end(), p_path);
	if (it == S->paths.end()) return;
	wait();
	S->paths.erase(it);
	S->dirty = true;
	if (!S->paths.empty()) return;
	hide();
	delete S; // (the texture must be gone before the engine is)
	S = nullptr;
}

void changed(TerrainPath *p_path) {
	if (S && std::find(S->paths.begin(), S->paths.end(), p_path) != S->paths.end()) S->dirty = true;
}

void tick(TerrainPath *p_path, double p_delta) {
	if (!S) return;
	State &s = *S;
	const uint64_t frame = Engine::get_singleton()->get_process_frames();
	if (s.frame == frame) return;
	s.frame = frame;
	s.time += p_delta;
	s.behind = std::min(s.behind + p_delta, 4.0 * sc::RiverLive::DT);
	if (s.task >= 0) {
		if (!WorkerThreadPool::get_singleton()->is_task_completed(s.task)) return; // a slow machine: the bodies' movement adds up
		wait();
		upload();
	}
	const int steps = (int)(s.behind / sc::RiverLive::DT);
	if (steps < 1) return;

	// what is in the groups
	std::vector<sc::LiveShape> shapes;
	std::set<StringName> groups;
	for (TerrainPath *p : s.paths)
		if (is_live(p) && !String(p->get_live_group()).is_empty()) groups.insert(p->get_live_group());
	SceneTree *tree = p_path->get_tree();
	Vector3 eye;
	Viewport *vp = p_path->get_viewport();
	Camera3D *cam = vp ? vp->get_camera_3d() : nullptr;
	if (cam) eye = cam->get_global_position();
	float best = 1e30f;
	bool any = false;
	for (const StringName &g : groups) {
		const TypedArray<Node> nodes = tree->get_nodes_in_group(g);
		for (int i = 0; i < nodes.size(); i++) {
			Node3D *n = Object::cast_to<Node3D>((Object *)nodes[i]);
			if (!n || !n->is_inside_tree()) continue;
			Body &b = s.bodies[n->get_instance_id()];
			if (b.seen == s.time) continue; // in two groups
			b.seen = s.time;
			const size_t from = shapes.size();
			gather(n, b, s.time, shapes);
			any = true;
			// the grid goes where the nearest one is that touches water
			for (size_t k = from; k < shapes.size(); k++) {
				const sc::LiveShape &l = shapes[k];
				sc::WaterMap::Sample w;
				const float r = l.reach();
				if (!s.map.at(l.now.o[0], l.now.o[2], w) || l.now.o[1] - r > w.y + 1.5f) continue;
				const float d = cam ? eye.distance_to(Vector3(l.now.o[0], l.now.o[1], l.now.o[2])) : 0.f;
				if (d >= best) continue;
				best = d;
				s.focus_x = l.now.o[0];
				s.focus_z = l.now.o[2];
			}
		}
	}
	for (auto it = s.bodies.begin(); it != s.bodies.end();) it = it->second.seen == s.time ? std::next(it) : s.bodies.erase(it);
	s.behind -= steps * sc::RiverLive::DT;
	if (s.dirty && any) take_meshes(); // only when there is something to react to
	s.has_focus = best < 1e29f;
	s.quiet = s.has_focus || s.live.energy > 0.01f ? 0.0 : s.quiet + p_delta;
	if (!s.map_changed && (!any || s.quiet > 1.0)) { // nothing in the water and all calm: no work at all
		if (s.shown) {
			hide();
			s.live.clear();
		}
		return;
	}
	s.shapes = std::move(shapes);
	s.steps = steps;
	s.task = WorkerThreadPool::get_singleton()->add_task(callable_mp_static(&work), true, "River interaction");
}

} // namespace river_live
