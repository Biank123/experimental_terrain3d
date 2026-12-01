#include "river_live.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include <godot_cpp/classes/area3d.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/capsule_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/cylinder_shape3d.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/shape3d.hpp>
#include <godot_cpp/classes/sphere_shape3d.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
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
	std::vector<uint64_t> meshes; // no shapes: the visible meshes instead
	double next = 0.0;
	std::map<uint64_t, sc::LiveShape::Pose> last;
	double seen = 0.0;
};

// Something without a simple shape (a mesh, a convex or triangle collision shape), open or closed. At rest it is a rock;
// while it moves it displaces water as it goes.
struct Part {
	Ref<Resource> source; // Mesh or Shape3D
	Transform3D now, before, built; // built: where its moving shape was made
	double seen = -1.0, moved = -10.0;
	bool moving = false, has_shape = false;
	uint64_t key = 0; // changes when its moving shape is made again
};

// What the worker is to make a rock of (empty tris: it has it), or a moving shape.
struct Solid {
	uint64_t key = 0;
	std::vector<float> tris;
};
struct Mover {
	uint64_t key = 0;
	std::vector<float> tris; // only when it has to be made
	float before[3], now[3];
};

struct State {
	std::vector<TerrainPath *> paths;
	std::map<uint64_t, Body> bodies;
	bool dirty = true; // the map has to be made again
	double dirty_time = 0.0; // (the editor: not while the river is being dragged around)
	// rocks: meshes in the rivers' obstacle groups
	std::map<uint64_t, Part> parts; // by node
	bool parts_changed = false;
	uint64_t next_key = 1;
	size_t rock_count = 0;
	std::vector<AABB> rock_boxes;
	std::map<uint64_t, PackedVector3Array> faces; // of a mesh or shape
	std::set<uint64_t> sent; // rocks the worker has
	uint64_t rock_hash = 0;
	double rock_next = 0.0;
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
	std::vector<Solid> solids; // the rocks there are now
	bool rocks_changed = false;
	std::map<uint64_t, sc::LiveRock> made;
	std::vector<sc::LiveRock> rocks;
	std::vector<Mover> movers;
	std::map<uint64_t, sc::LiveRock> moving_shapes;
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
	if (s.rocks_changed) {
		std::map<uint64_t, sc::LiveRock> kept;
		s.rocks.clear();
		for (const Solid &q : s.solids) {
			sc::LiveRock &r = kept[q.key];
			auto it = s.made.find(q.key);
			if (!q.tris.empty()) r.build(q.tris, s.map);
			else if (it != s.made.end()) r = std::move(it->second);
			if (!r.top.empty()) s.rocks.push_back(r);
		}
		s.made.swap(kept);
		s.solids.clear();
	}
	std::vector<sc::LiveMover> movers;
	{
		std::map<uint64_t, sc::LiveRock> kept;
		for (const Mover &m : s.movers) {
			sc::LiveRock &r = kept[m.key];
			auto it = s.moving_shapes.find(m.key);
			if (!m.tris.empty()) r.build_moving(m.tris);
			else if (it != s.moving_shapes.end()) r = std::move(it->second);
		}
		s.moving_shapes.swap(kept);
		for (const Mover &m : s.movers) {
			sc::LiveMover q;
			q.rock = &s.moving_shapes[m.key];
			for (int k = 0; k < 3; k++) {
				q.before[k] = m.before[k];
				q.now[k] = m.now[k];
			}
			movers.push_back(q);
		}
	}
	if (s.has_focus) s.live.follow(s.focus_x, s.focus_z, s.map, s.map_changed || s.rocks_changed, &s.rocks);
	s.map_changed = s.rocks_changed = false;
	if (!s.live.placed) return;
	s.live.rocks_on = s.has_focus;
	s.live.run(s.shapes, s.steps, &movers);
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
	return p->get_mesh_type() == 2 && p->get_enabled() && p->get_live_strength() > 0.f && p->is_visible_in_tree() && p->get_surface_mesh().is_valid() && !p->is_simulating();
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

const PackedVector3Array &faces_of(const Ref<Resource> &p_source) {
	const uint64_t id = p_source->get_instance_id();
	auto it = S->faces.find(id);
	if (it != S->faces.end()) return it->second;
	PackedVector3Array f;
	if (Mesh *m = Object::cast_to<Mesh>(p_source.ptr())) f = m->get_faces();
	else if (ConcavePolygonShape3D *c = Object::cast_to<ConcavePolygonShape3D>(p_source.ptr())) f = c->get_faces();
	else if (Shape3D *h = Object::cast_to<Shape3D>(p_source.ptr())) {
		const Ref<ArrayMesh> dm = h->get_debug_mesh();
		if (dm.is_valid()) f = dm->get_faces();
		if (dm.is_valid() && f.size() < 3) { // only lines: its bounds
			Ref<BoxMesh> box;
			box.instantiate();
			const AABB bb = dm->get_aabb();
			box->set_size(bb.size * 0.9);
			f = box->get_faces();
			for (int k = 0; k < f.size(); k++) f.set(k, f[k] + bb.get_center());
		}
	}
	return S->faces[id] = f;
}

std::vector<float> triangles(const Ref<Resource> &p_source, const Transform3D &p_xf) {
	const PackedVector3Array &f = faces_of(p_source);
	std::vector<float> t;
	t.reserve((size_t)f.size() * 3);
	for (int k = 0; k < f.size() / 3 * 3; k++) {
		const Vector3 v = p_xf.xform(f[k]);
		for (float q : { (float)v.x, (float)v.y, (float)v.z }) t.push_back(q);
	}
	return t;
}

uint64_t hash_of(const Ref<Resource> &p_source, const Transform3D &p_xf) {
	uint64_t h = 14695981039346656037ull;
	auto add = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
	add((uint64_t)p_source->get_instance_id());
	for (int r = 0; r < 3; r++) {
		add((uint64_t)(int64_t)std::lround(p_xf.origin[r] * 200.f));
		for (int c = 0; c < 3; c++) add((uint64_t)(int64_t)std::lround(p_xf.basis.rows[r][c] * 2000.f));
	}
	return h | 1ull;
}

// What stands in the rivers: meshes of the obstacle groups, and what is in the live groups without a simple shape and isn't
// moving (looked at twice a second, and when one starts or stops moving; made again when it moved or the water changed).
void take_rocks(bool p_again) {
	State &s = *S;
	struct Found {
		Ref<Resource> source;
		Transform3D xf;
		AABB box;
		uint64_t key;
	};
	std::vector<Found> found;
	std::set<uint64_t> keys;
	uint64_t hash = 0;
	auto take = [&](const Ref<Resource> &p_source, const Transform3D &p_xf, const AABB &p_local) {
		const AABB bb = p_xf.xform(p_local);
		if (found.size() >= 400 || std::max(bb.size.x, bb.size.z) < 0.3f) return;
		const uint64_t key = hash_of(p_source, p_xf);
		if (!keys.insert(key).second) return; // in both groups
		found.push_back({ p_source, p_xf, bb, key });
		hash += key * 0x9E3779B97F4A7C15ull;
	};
	std::set<StringName> done;
	for (TerrainPath *p : s.paths) {
		if (!is_live(p) || !done.insert(p->get_sim_obstacle_group()).second) continue;
		p->for_each_obstacle([&](const Ref<Mesh> &p_mesh, const Transform3D &p_xf) { take(p_mesh, p_xf, p_mesh->get_aabb()); });
	}
	for (auto &q : s.parts) {
		if (q.second.moving) continue;
		const PackedVector3Array *f = nullptr;
		AABB bb;
		if (Mesh *m = Object::cast_to<Mesh>(q.second.source.ptr())) bb = m->get_aabb();
		else {
			f = &faces_of(q.second.source);
			if (f->size() == 0) continue;
			bb = AABB((*f)[0], Vector3());
			for (int k = 1; k < f->size(); k++) bb.expand_to((*f)[k]);
		}
		take(q.second.source, q.second.now, bb);
	}
	if (hash == s.rock_hash && !p_again) return;
	s.rock_hash = hash;
	s.rock_boxes.clear();
	s.solids.clear();
	s.rock_count = found.size();
	std::set<uint64_t> sent, used;
	for (const Found &f : found) {
		s.rock_boxes.push_back(f.box);
		Solid q;
		q.key = f.key;
		if (p_again || !s.sent.count(f.key)) q.tris = triangles(f.source, f.xf);
		s.solids.push_back(std::move(q));
		sent.insert(f.key);
		used.insert(f.source->get_instance_id());
	}
	for (auto &q : s.parts) used.insert(q.second.source->get_instance_id());
	for (auto it = s.faces.begin(); it != s.faces.end();) it = used.count(it->first) ? std::next(it) : s.faces.erase(it);
	s.sent.swap(sent);
	s.rocks_changed = true;
}

Camera3D *view_camera(Node *p_node) {
	if (Engine::get_singleton()->is_editor_hint()) {
		EditorInterface *ei = EditorInterface::get_singleton();
		SubViewport *sv = ei ? ei->get_editor_viewport_3d(0) : nullptr;
		return sv ? sv->get_camera_3d() : nullptr;
	}
	Viewport *vp = p_node->get_viewport();
	return vp ? vp->get_camera_3d() : nullptr;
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
	if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(p_node)) r_body.meshes.push_back(mi->get_instance_id());
	for (int i = 0; i < p_node->get_child_count(); i++) find_shapes(p_node->get_child(i), r_body, false);
}

void see_part(uint64_t p_id, const Ref<Resource> &p_source, const Transform3D &p_xf, double p_time) {
	Part &q = S->parts[p_id];
	if (q.source != p_source) { // new (or another mesh)
		q.source = p_source;
		q.before = q.now = p_xf;
		q.has_shape = q.moving = false;
		S->parts_changed = true;
	}
	q.seen = p_time;
	q.now = p_xf;
	if (!q.now.is_equal_approx(q.before)) q.moved = p_time;
	const bool moving = p_time - q.moved < 0.5;
	if (moving != q.moving) S->parts_changed = true;
	q.moving = moving;
}

// This body's shapes as they are now (what has no simple shape: parts).
void gather(Node3D *p_node, Body &r_body, double p_time, std::vector<sc::LiveShape> &r_out) {
	if (p_time >= r_body.next) {
		r_body.shapes.clear();
		r_body.meshes.clear();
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
		} else { // a convex or triangle shape
			see_part(id, shape, c->get_global_transform(), p_time);
			continue;
		}
		push(id, l);
	}
	if (r_body.shapes.empty()) // no collision: what is seen
		for (uint64_t id : r_body.meshes) {
			MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(UtilityFunctions::instance_from_id((int64_t)id));
			if (mi && mi->is_inside_tree() && mi->is_visible_in_tree() && mi->get_mesh().is_valid()) see_part(id, mi->get_mesh(), mi->get_global_transform(), p_time);
		}
}

// The parts that move, for the worker.
void gather_movers(double p_time) {
	State &s = *S;
	s.movers.clear();
	for (auto it = s.parts.begin(); it != s.parts.end();) {
		Part &q = it->second;
		if (q.seen != p_time) {
			s.parts_changed = true;
			it = s.parts.erase(it);
			continue;
		}
		if (q.moving) {
			Mover m;
			// turned or resized: made again
			float turn = 0.f;
			for (int r = 0; r < 3; r++)
				for (int c = 0; c < 3; c++) turn = std::max(turn, (float)std::fabs(q.now.basis.rows[r][c] - q.built.basis.rows[r][c]));
			const float size = std::max(0.01f, (float)q.now.basis.get_column(0).length());
			if (!q.has_shape || turn > 0.08f * size) {
				q.has_shape = true;
				q.built = q.now;
				q.key = s.next_key++;
				m.tris = triangles(q.source, q.built);
			}
			m.key = q.key;
			Vector3 was = q.before.origin - q.built.origin;
			const Vector3 is = q.now.origin - q.built.origin;
			if ((was - is).length() > 3.f) was = is; // teleported
			for (int k = 0; k < 3; k++) {
				m.before[k] = was[k];
				m.now[k] = is[k];
			}
			s.movers.push_back(std::move(m));
		} else q.has_shape = false;
		q.before = q.now;
		++it;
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
	if (!S) S = new State();
	wait();
	if (std::find(S->paths.begin(), S->paths.end(), p_path) == S->paths.end()) S->paths.push_back(p_path);
	S->dirty = true;
	S->dirty_time = S->time;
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
	if (S && std::find(S->paths.begin(), S->paths.end(), p_path) != S->paths.end()) {
		S->dirty = true;
		S->dirty_time = S->time;
	}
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
	Camera3D *cam = view_camera(p_path);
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
	gather_movers(s.time);
	if (s.time >= s.rock_next || s.parts_changed) {
		s.rock_next = s.time + 0.5;
		s.parts_changed = false;
		take_rocks(false);
	}
	if (std::none_of(s.paths.begin(), s.paths.end(), is_live)) { // switched off, or being simulated
		hide();
		s.live.clear();
		return;
	}
	const bool settled = !Engine::get_singleton()->is_editor_hint() || s.time - s.dirty_time > 0.4;
	if (s.dirty && settled && (any || s.rock_count > 0)) { // only when there is something to react to
		take_meshes();
		take_rocks(true);
	}
	for (const auto &q : s.parts) { // a mesh on the move in the water: like a body
		if (!q.second.moving) continue;
		const Vector3 o = q.second.now.origin;
		sc::WaterMap::Sample w;
		if (!s.map.at(o.x, o.z, w) || o.y > w.y + 6.f || o.y < w.y - 6.f) continue;
		const float d = cam ? (float)eye.distance_to(o) : 0.f;
		if (d >= best) continue;
		best = d;
		s.focus_x = o.x;
		s.focus_z = o.z;
	}
	s.has_focus = best < 1e29f;
	if (!s.has_focus && cam) { // nobody in the water: rocks near what the camera looks at
		Vector3 f = -cam->get_global_transform().basis.get_column(2);
		f.y = 0.f;
		const Vector3 at = eye + (f.length() > 1e-3f ? f.normalized() * 7.f : Vector3());
		for (const AABB &bb : s.rock_boxes) {
			const Vector3 c = bb.get_center();
			const float dx = std::max(0.f, std::fabs((float)(at.x - c.x)) - 0.5f * (float)bb.size.x), dz = std::max(0.f, std::fabs((float)(at.z - c.z)) - 0.5f * (float)bb.size.z);
			if (dx > 11.f || dz > 11.f || std::fabs((float)(eye.y - c.y)) > 40.f + 0.5f * (float)bb.size.y) continue;
			s.has_focus = true;
			s.focus_x = at.x;
			s.focus_z = at.z;
			break;
		}
	}
	s.quiet = s.has_focus || s.live.energy > 0.03f ? 0.0 : s.quiet + p_delta;
	if (!s.map_changed && !s.rocks_changed && ((!any && !s.has_focus && s.live.energy <= 0.03f) || s.quiet > 1.0)) { // nothing in the water and all calm: no work at all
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
