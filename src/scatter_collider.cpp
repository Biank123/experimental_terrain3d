#include "scatter_collider.h"

#include <cstdio>

#include <godot_cpp/classes/area3d.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/capsule_shape3d.hpp>
#include <godot_cpp/classes/collision_object3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/cylinder_shape3d.hpp>
#include <godot_cpp/classes/sphere_shape3d.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/convex_polygon_shape3d.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/geometry_instance3d.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/physics_server3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "scatter_volume.h"
#include "terrain_scatter.h"

using namespace godot;

static constexpr int T3D_CELL_C = 32; // Terrain3DInstancer::CELL_SIZE (pixels)
static constexpr int SHAPE_FROM_SCENE = 5;
static constexpr int SHAPE_BBOX_FALLBACK = 100; // internal: "convex from mesh" without a usable hull, drawn as the mesh's bounding box

// ------------------------------------------------------------------ finding things
TerrainScatter *ScatterCollider::find_scatter() const {
	if (!is_inside_tree()) return nullptr;
	if (!scatter_path.is_empty()) return Object::cast_to<TerrainScatter>(get_node_or_null(scatter_path));
	return Object::cast_to<TerrainScatter>(get_parent());
}

Node *ScatterCollider::find_terrain() const {
	if (!is_inside_tree()) return nullptr;
	if (!terrain_path.is_empty()) {
		Node *n = get_node_or_null(terrain_path);
		return (n && n->is_class("Terrain3D")) ? n : nullptr;
	}
	if (TerrainScatter *ts = find_scatter()) {
		NodePath p = ts->get_terrain_path();
		if (!p.is_empty()) {
			Node *n = ts->get_node_or_null(p);
			if (n && n->is_class("Terrain3D")) return n;
		}
	}
	// last resort: the first Terrain3D in the scene
	SceneTree *tree = get_tree();
	if (!tree) return nullptr;
	Node *root = Engine::get_singleton()->is_editor_hint() ? tree->get_edited_scene_root() : tree->get_current_scene();
	if (root) {
		TypedArray<Node> found = root->find_children("*", "Terrain3D", true, false);
		if (!found.is_empty()) {
			Object *o = found[0];
			return Object::cast_to<Node>(o);
		}
	}
	return nullptr;
}

bool ScatterCollider::get_follow_position(Vector3 &r_pos) const {
	if (!follow_target.is_empty()) {
		if (Node3D *n = Object::cast_to<Node3D>(get_node_or_null(follow_target))) {
			r_pos = n->get_global_position();
			return true;
		}
	}
	if (Engine::get_singleton()->is_editor_hint()) {
		if (EditorInterface *ei = EditorInterface::get_singleton()) {
			if (SubViewport *sv = ei->get_editor_viewport_3d(0)) {
				if (Camera3D *c = sv->get_camera_3d()) {
					r_pos = c->get_global_position();
					return true;
				}
			}
		}
		return false;
	}
	if (Viewport *vp = get_viewport()) {
		if (Camera3D *c = vp->get_camera_3d()) {
			r_pos = c->get_global_position();
			return true;
		}
	}
	return false;
}

void ScatterCollider::warn_once(const std::string &p_key, const String &p_text) {
	if (warned.insert(p_key).second) UtilityFunctions::push_warning("ScatterCollider: ", p_text);
}

// ------------------------------------------------------------------ configuration
void ScatterCollider::watch(const Ref<Resource> &p_res) {
	if (p_res.is_null()) return;
	if (!watched_ids.insert(p_res->get_instance_id()).second) return;
	watched.push_back(p_res); // keeps it alive so the id stays valid
	p_res->connect("changed", callable_mp(this, &ScatterCollider::on_config_changed));
	if (ScatterLayer *l = Object::cast_to<ScatterLayer>(p_res.ptr())) l->connect("collision_changed", callable_mp(this, &ScatterCollider::on_config_changed));
}

void ScatterCollider::clear_watchers() {
	for (const Ref<Resource> &r : watched) {
		if (r.is_null()) continue;
		if (r->is_connected("changed", callable_mp(this, &ScatterCollider::on_config_changed))) r->disconnect("changed", callable_mp(this, &ScatterCollider::on_config_changed));
		if (ScatterLayer *l = Object::cast_to<ScatterLayer>(r.ptr())) {
			if (l->is_connected("collision_changed", callable_mp(this, &ScatterCollider::on_config_changed))) l->disconnect("collision_changed", callable_mp(this, &ScatterCollider::on_config_changed));
		}
	}
	watched.clear();
	watched_ids.clear();
}

void ScatterCollider::gather_configs() {
	std::map<int, Cfg> out;
	std::string sig;
	auto fill = [&](const Ref<ScatterCollisionShape> &sh, int mid) {
		Cfg c;
		c.type = sh->get_shape_type();
		c.size = sh->get_size();
		c.radius = sh->get_radius();
		c.height = sh->get_height();
		c.offset = sh->get_offset();
		c.simplify = sh->get_simplify_convex();
		c.scene = sh->get_scene();
		out[mid] = c;
	};

	if (TerrainScatter *ts = find_scatter()) {
		auto add_profile = [&](const Ref<ScatterProfile> &p) {
			if (p.is_null()) return;
			watch(p);
			Array ls = p->get_layers();
			for (int i = 0; i < ls.size(); i++) {
				Ref<ScatterLayer> l = ls[i];
				if (l.is_null()) continue;
				watch(l);
				Ref<ScatterCollisionShape> sh = l->get_collision();
				if (sh.is_null()) continue;
				watch(sh);
				PackedInt32Array ids = l->get_mesh_ids();
				for (int k = 0; k < ids.size(); k++) fill(sh, ids[k]);
			}
		};
		add_profile(ts->get_profile());
		TypedArray<Node> vols = ts->find_children("*", "ScatterVolume", true, false);
		for (int i = 0; i < vols.size(); i++) {
			Object *o = vols[i];
			if (ScatterVolume *v = Object::cast_to<ScatterVolume>(o)) add_profile(v->get_profile());
		}
	}
	// hand-made entries win over layer shapes (they are for foliage you painted yourself, or to override a layer)
	for (int i = 0; i < shapes.size(); i++) {
		Ref<ScatterCollisionEntry> e = shapes[i];
		if (e.is_null()) continue;
		watch(e);
		PackedInt32Array ids = e->get_mesh_ids();
		for (int k = 0; k < ids.size(); k++) fill(e, ids[k]);
	}

	for (const auto &kv : out) {
		const Cfg &c = kv.second;
		char buf[256];
		std::snprintf(buf, sizeof(buf), "%d:%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%d,%llu;", kv.first, c.type, c.size.x, c.size.y, c.size.z, c.radius, c.height, c.offset.x, c.offset.y, c.offset.z, c.simplify ? 1 : 0,
				(unsigned long long)(c.scene.is_valid() ? c.scene->get_instance_id() : 0));
		sig += buf;
	}
	if (sig == cfg_signature) return; // nothing that matters for physics changed (e.g. only a density slider moved)

	// keep already fetched hulls for meshes whose hull settings did not change
	for (auto &kv : out) {
		auto it = cfgs.find(kv.first);
		if (it != cfgs.end() && it->second.type == kv.second.type && it->second.simplify == kv.second.simplify && it->second.mesh_tried) {
			Cfg &n = kv.second;
			const Cfg &o = it->second;
			n.mesh_tried = true;
			n.hull = o.hull;
			n.hull_center = o.hull_center;
			n.hull_half = o.hull_half;
			n.aabb_center = o.aabb_center;
			n.aabb_half = o.aabb_half;
			n.have_aabb = o.have_aabb;
		}
		// keep shapes already read from a scene when it is still the same scene
		if (it != cfgs.end() && kv.second.type == SHAPE_FROM_SCENE && it->second.type == SHAPE_FROM_SCENE && it->second.scene_tried && it->second.scene == kv.second.scene) {
			kv.second.scene_tried = true;
			kv.second.subs = it->second.subs;
		}
	}
	free_all();
	cfgs = out;
	cfg_signature = sig;
	if (debug_log) UtilityFunctions::print("ScatterCollider: collision shapes for ", (int64_t)cfgs.size(), " mesh id(s).");
}

void ScatterCollider::fetch_mesh_shape(int p_mesh_id, Cfg &r_cfg, Object *p_terrain) {
	r_cfg.mesh_tried = true;
	Variant av = p_terrain->call("get_assets");
	Object *assets = av;
	if (!assets) return;
	Ref<Resource> ma = assets->call("get_mesh_asset", p_mesh_id);
	if (ma.is_null()) {
		warn_once("nomesh" + std::to_string(p_mesh_id), String("mesh id ") + String::num_int64(p_mesh_id) + " does not exist in Terrain3D's assets, so it gets no collision.");
		return;
	}
	if (!ma->has_method("get_mesh")) {
		warn_once("nogetmesh", "this Terrain3D version has no Terrain3DMeshAsset.get_mesh(); use Box, Capsule or Cylinder shapes instead of 'Convex from mesh'.");
		return;
	}
	Ref<Mesh> mesh = ma->call("get_mesh", 0);
	if (mesh.is_null()) {
		warn_once("nomesh2" + std::to_string(p_mesh_id), String("mesh id ") + String::num_int64(p_mesh_id) + " has no readable mesh; pick another shape type for it.");
		return;
	}
	const AABB bb = mesh->get_aabb();
	r_cfg.aabb_center = bb.position + bb.size * 0.5f;
	r_cfg.aabb_half = bb.size * 0.5f;
	r_cfg.have_aabb = true;
	Ref<ConvexPolygonShape3D> hull = mesh->create_convex_shape(true, r_cfg.simplify);
	if (hull.is_valid()) r_cfg.hull = hull->get_points();
	if (r_cfg.hull.is_empty()) {
		warn_once("nohull" + std::to_string(p_mesh_id), String("could not build a convex hull for mesh id ") + String::num_int64(p_mesh_id) + "; its bounding box is used instead.");
		return;
	}
	Vector3 mn(1e9f, 1e9f, 1e9f), mx(-1e9f, -1e9f, -1e9f);
	for (int i = 0; i < r_cfg.hull.size(); i++) {
		const Vector3 p = r_cfg.hull[i];
		mn = Vector3(Math::min(mn.x, p.x), Math::min(mn.y, p.y), Math::min(mn.z, p.z));
		mx = Vector3(Math::max(mx.x, p.x), Math::max(mx.y, p.y), Math::max(mx.z, p.z));
	}
	r_cfg.hull_center = (mn + mx) * 0.5f;
	r_cfg.hull_half = (mx - mn) * 0.5f;
}

// ------------------------------------------------------------------ shapes from a scene ("From scene")
// Transform of p_node relative to p_root (p_root's own transform is not included: Terrain3D ignores it too).
static Transform3D relative_xform(Node *p_node, Node *p_root) {
	Transform3D t;
	for (Node *n = p_node; n && n != p_root; n = n->get_parent()) {
		if (Node3D *n3 = Object::cast_to<Node3D>(n)) t = n3->get_transform() * t;
	}
	return t;
}

// The node whose mesh Terrain3D draws at the instance origin: the same search as Terrain3DMeshAsset::set_scene_file
// (lowest *LOD# MeshInstance3D, else the first MeshInstance3D, else the root). Collision is placed relative to it, so a mesh
// that sits offset inside its scene still lines up with its collision.
static Node *find_drawn_mesh(Node *p_root) {
	TypedArray<Node> lods = p_root->find_children("*LOD?", "MeshInstance3D");
	Node *best = nullptr;
	int best_digit = 100;
	for (int i = 0; i < lods.size(); i++) {
		Node *n = Object::cast_to<Node>((Object *)lods[i]);
		if (!n) continue;
		const String name = n->get_name();
		const int digit = (int)name.unicode_at(name.length() - 1) - '0';
		if (digit < best_digit) {
			best_digit = digit;
			best = n;
		}
	}
	if (best) return best;
	TypedArray<Node> all = p_root->find_children("*", "MeshInstance3D");
	if (!all.is_empty()) {
		if (Node *n = Object::cast_to<Node>((Object *)all[0])) return n;
	}
	return p_root;
}

void ScatterCollider::fetch_scene_shapes(int p_mesh_id, Cfg &r_cfg, Object *p_terrain) {
	r_cfg.scene_tried = true;
	r_cfg.subs.clear();
	const String mid = String::num_int64(p_mesh_id);
	Ref<PackedScene> scene = r_cfg.scene;
	if (scene.is_null()) {
		Variant av = p_terrain->call("get_assets");
		Object *assets = av;
		Ref<Resource> ma;
		if (assets) ma = assets->call("get_mesh_asset", p_mesh_id);
		if (ma.is_null()) {
			warn_once("nomesh" + std::to_string(p_mesh_id), "mesh id " + mid + " does not exist in Terrain3D's assets, so it gets no collision.");
			return;
		}
		if (ma->has_method("get_scene_file")) scene = ma->call("get_scene_file");
		if (scene.is_null()) {
			warn_once("noscene" + std::to_string(p_mesh_id), "mesh id " + mid + " uses 'From scene', but its Terrain3D mesh asset has no scene_file. Set 'scene' on the collision shape, or pick another shape type.");
			return;
		}
	}
	Node *root = scene->instantiate();
	if (!root) {
		warn_once("badscene" + std::to_string(p_mesh_id), "could not instantiate the collision scene of mesh id " + mid + ".");
		return;
	}
	const Transform3D to_instance = relative_xform(find_drawn_mesh(root), root).affine_inverse();
	TypedArray<Node> found = root->find_children("*", "CollisionShape3D", true, false); // owned=false: also inside nested scenes
	if (Object::cast_to<CollisionShape3D>(root)) found.push_front(root);
	int skipped_area = 0;
	for (int i = 0; i < found.size(); i++) {
		CollisionShape3D *cs = Object::cast_to<CollisionShape3D>((Object *)found[i]);
		if (!cs || cs->is_disabled()) continue;
		// shapes of an Area3D are triggers, not walls
		bool in_area = false;
		for (Node *n = cs->get_parent(); n; n = n->get_parent()) {
			if (Object::cast_to<CollisionObject3D>(n)) {
				in_area = Object::cast_to<Area3D>(n) != nullptr;
				break;
			}
		}
		if (in_area) {
			skipped_area++;
			continue;
		}
		Ref<Shape3D> sh = cs->get_shape();
		if (sh.is_null()) continue;
		SubShape ss;
		ss.xf = to_instance * relative_xform(cs, root);
		if (BoxShape3D *b = Object::cast_to<BoxShape3D>(sh.ptr())) {
			ss.kind = 0;
			ss.size = b->get_size();
		} else if (SphereShape3D *sp = Object::cast_to<SphereShape3D>(sh.ptr())) {
			ss.kind = 1;
			ss.radius = sp->get_radius();
		} else if (CapsuleShape3D *c = Object::cast_to<CapsuleShape3D>(sh.ptr())) {
			ss.kind = 2;
			ss.radius = c->get_radius();
			ss.height = c->get_height();
		} else if (CylinderShape3D *cy = Object::cast_to<CylinderShape3D>(sh.ptr())) {
			ss.kind = 3;
			ss.radius = cy->get_radius();
			ss.height = cy->get_height();
		} else if (ConvexPolygonShape3D *cv = Object::cast_to<ConvexPolygonShape3D>(sh.ptr())) {
			ss.kind = 4;
			ss.points = cv->get_points();
			if (ss.points.is_empty()) continue;
		} else if (ConcavePolygonShape3D *cc = Object::cast_to<ConcavePolygonShape3D>(sh.ptr())) {
			ss.kind = 6;
			ss.points = cc->get_faces();
			ss.backface = cc->is_backface_collision_enabled();
			if (ss.points.size() < 3) continue;
		} else {
			warn_once("unsupported" + std::to_string(p_mesh_id) + std::string(sh->get_class().utf8().get_data()),
					"mesh id " + mid + ": " + sh->get_class() + " in the collision scene is not supported and is skipped (use box, sphere, capsule, cylinder, convex or concave).");
			continue;
		}
		r_cfg.subs.push_back(ss);
	}
	memdelete(root);
	if (r_cfg.subs.empty()) {
		warn_once("emptyscene" + std::to_string(p_mesh_id), "the collision scene of mesh id " + mid + " (" + scene->get_path() + ") has no usable CollisionShape3D" +
				(skipped_area > 0 ? String(" (shapes under an Area3D are ignored)") : String()) + ", so it gets no collision.");
	} else if (debug_log) {
		UtilityFunctions::print("ScatterCollider: mesh id ", p_mesh_id, ": ", (int64_t)r_cfg.subs.size(), " collision shape(s) from ", scene->get_path());
	}
}

// The physics shape for sub-shape p_sub of a "From scene" mesh at this quantized instance scale (shared, cached).
const ScatterCollider::SceneShape *ScatterCollider::get_scene_shape(int p_mesh_id, const Cfg &p_cfg, int p_sub, int qx, int qy, int qz) {
	const ShapeKey key{ p_mesh_id, qx, qy, qz, p_sub + 1 };
	auto it = scene_shape_cache.find(key);
	if (it != scene_shape_cache.end()) return it->second.rid.is_valid() ? &it->second : nullptr;

	PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
	const SubShape &ss = p_cfg.subs[p_sub];
	const float sx = qx * scale_step, sy = qy * scale_step, sz = qz * scale_step;
	SceneShape out;
	if (ss.kind == 4 || ss.kind == 6) {
		// bake the scene's rotation/scale and the instance scale straight into the points: exact for any scale
		const Basis m = Basis().scaled(Vector3(sx, sy, sz)) * ss.xf.basis;
		PackedVector3Array pts;
		pts.resize(ss.points.size());
		Vector3 *w = pts.ptrw();
		Vector3 mn(1e9f, 1e9f, 1e9f), mx(-1e9f, -1e9f, -1e9f);
		for (int i = 0; i < ss.points.size(); i++) {
			const Vector3 p = m.xform(ss.points[i]);
			w[i] = p;
			mn = Vector3(Math::min(mn.x, p.x), Math::min(mn.y, p.y), Math::min(mn.z, p.z));
			mx = Vector3(Math::max(mx.x, p.x), Math::max(mx.y, p.y), Math::max(mx.z, p.z));
		}
		out.kind = sc::SK_CONVEX;
		out.dims = (mx - mn) * 0.5f;
		out.dbg_center = (mn + mx) * 0.5f;
		if (ss.kind == 4) {
			out.rid = ps->convex_polygon_shape_create();
			ps->shape_set_data(out.rid, pts);
		} else {
			out.rid = ps->concave_polygon_shape_create();
			Dictionary d;
			d["faces"] = pts;
			d["backface_collision"] = ss.backface;
			ps->shape_set_data(out.rid, d);
		}
	} else {
		float b[9], rot[9], len[3];
		for (int c = 0; c < 3; c++) {
			const Vector3 col = ss.xf.basis.get_column(c);
			b[c * 3] = col.x;
			b[c * 3 + 1] = col.y;
			b[c * 3 + 2] = col.z;
		}
		if (sc::scale_sub_basis(b, sx, sy, sz, rot, len)) {
			out.rot = Basis(Vector3(rot[0], rot[1], rot[2]), Vector3(rot[3], rot[4], rot[5]), Vector3(rot[6], rot[7], rot[8]));
			const float rxz = Math::max(len[0], len[2]);
			switch (ss.kind) {
				case 0: {
					const Vector3 half = ss.size * 0.5f * Vector3(len[0], len[1], len[2]);
					out.rid = ps->box_shape_create();
					ps->shape_set_data(out.rid, half);
					out.kind = sc::SK_BOX;
					out.dims = half;
				} break;
				case 1: {
					const float r = ss.radius * Math::max(rxz, len[1]);
					out.rid = ps->sphere_shape_create();
					ps->shape_set_data(out.rid, r);
					out.kind = sc::SK_SPHERE;
					out.dims = Vector3(r, 0, 0);
				} break;
				default: { // 2 capsule, 3 cylinder
					const float r = ss.radius * rxz;
					float h = ss.height * len[1];
					if (ss.kind == 2) h = Math::max(h, 2.f * r + 0.01f);
					out.rid = (ss.kind == 2) ? ps->capsule_shape_create() : ps->cylinder_shape_create();
					Dictionary d;
					d["radius"] = r;
					d["height"] = h;
					ps->shape_set_data(out.rid, d);
					out.kind = (ss.kind == 2) ? sc::SK_CAPSULE : sc::SK_CYLINDER;
					out.dims = Vector3(r, h, 0);
				} break;
			}
		}
	}
	SceneShape &stored = scene_shape_cache[key]; // an invalid rid is cached too, so a degenerate shape is not retried per instance
	stored = out;
	return stored.rid.is_valid() ? &stored : nullptr;
}

// ------------------------------------------------------------------ shapes
// Returns the (shared) physics shape for an instance of this mesh at this quantized scale, plus how to draw it for debugging.
RID ScatterCollider::get_shape(int p_mesh_id, Cfg &r_cfg, int qx, int qy, int qz, Object *p_terrain, int &r_kind, Vector3 &r_dims) {
	PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
	const float sx = qx * scale_step, sy = qy * scale_step, sz = qz * scale_step;
	int type = r_cfg.type;
	if (type == 4) {
		if (!r_cfg.mesh_tried) fetch_mesh_shape(p_mesh_id, r_cfg, p_terrain);
		if (r_cfg.hull.is_empty()) {
			if (!r_cfg.have_aabb) return RID();
			type = SHAPE_BBOX_FALLBACK;
		}
	}
	ShapeKey key{ p_mesh_id, qx, qy, qz };
	if (type == 1) { key.qy = 0; key.qz = 0; } // sphere: radius only
	else if (type == 2 || type == 3) key.qz = 0; // capsule, cylinder: radius (x) and height (y)
	Vector3 half;
	float r = 0.f, h = 0.f;
	switch (type) {
		case 0: half = r_cfg.size * 0.5f * Vector3(sx, sy, sz); r_kind = sc::SK_BOX; r_dims = half; break;
		case SHAPE_BBOX_FALLBACK: half = r_cfg.aabb_half * Vector3(sx, sy, sz); r_kind = sc::SK_BOX; r_dims = half; break;
		case 1: r = r_cfg.radius * sx; r_kind = sc::SK_SPHERE; r_dims = Vector3(r, 0, 0); break;
		case 2: r = r_cfg.radius * sx; h = Math::max(r_cfg.height * sy, 2.f * r + 0.01f); r_kind = sc::SK_CAPSULE; r_dims = Vector3(r, h, 0); break;
		case 3: r = r_cfg.radius * sx; h = r_cfg.height * sy; r_kind = sc::SK_CYLINDER; r_dims = Vector3(r, h, 0); break;
		default: r_kind = sc::SK_CONVEX; r_dims = r_cfg.hull_half * Vector3(sx, sy, sz); break; // 4: debug box = hull bounds
	}
	auto it = shape_cache.find(key);
	if (it != shape_cache.end()) return it->second;

	RID rid;
	switch (type) {
		case 0:
		case SHAPE_BBOX_FALLBACK:
			rid = ps->box_shape_create();
			ps->shape_set_data(rid, half);
			break;
		case 1:
			rid = ps->sphere_shape_create();
			ps->shape_set_data(rid, r);
			break;
		case 2:
		case 3: {
			rid = (type == 2) ? ps->capsule_shape_create() : ps->cylinder_shape_create();
			Dictionary d;
			d["radius"] = r;
			d["height"] = h;
			ps->shape_set_data(rid, d);
		} break;
		default: {
			rid = ps->convex_polygon_shape_create();
			PackedVector3Array pts;
			pts.resize(r_cfg.hull.size());
			Vector3 *w = pts.ptrw();
			for (int i = 0; i < r_cfg.hull.size(); i++) w[i] = r_cfg.hull[i] * Vector3(sx, sy, sz);
			ps->shape_set_data(rid, pts);
		} break;
	}
	shape_cache[key] = rid;
	return rid;
}

// ------------------------------------------------------------------ cells
void ScatterCollider::build_cell(int cx, int cz, Object *p_data, Object *p_terrain, int p_region_size, float p_vertex_spacing, const RID &p_space) {
	const sc::CellLocation loc = sc::locate_cell(cx, cz, p_region_size, p_vertex_spacing);
	CellBody cb;
	Ref<Resource> region = p_data->call("get_region", Vector2i(loc.rx, loc.rz));
	if (region.is_valid()) {
		Dictionary inst = region->call("get_instances");
		const Vector2i key(loc.kx, loc.kz);
		const float cs = T3D_CELL_C * p_vertex_spacing;
		const Vector3 center((cx + 0.5f) * cs, 0.f, (cz + 0.5f) * cs); // the body sits here; every shape is placed relative to it
		const Vector3 region_origin(loc.origin_x, 0.f, loc.origin_z);
		PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
		for (auto &kv : cfgs) {
			const int mid = kv.first;
			Cfg &cfg = kv.second;
			if (!inst.has(mid)) continue;
			Dictionary md = inst[mid];
			if (!md.has(key)) continue;
			Array triple = md[key];
			if (triple.size() < 1) continue;
			TypedArray<Transform3D> xf = triple[0];
			for (int i = 0; i < xf.size(); i++) {
				const Transform3D t = xf[i];
				float b[9];
				for (int c = 0; c < 3; c++) {
					const Vector3 col = t.basis.get_column(c);
					b[c * 3] = col.x;
					b[c * 3 + 1] = col.y;
					b[c * 3 + 2] = col.z;
				}
				sc::InstanceXform ix;
				if (!sc::decompose_basis(b, ix)) continue;
				const Basis rot(Vector3(ix.rot[0], ix.rot[1], ix.rot[2]), Vector3(ix.rot[3], ix.rot[4], ix.rot[5]), Vector3(ix.rot[6], ix.rot[7], ix.rot[8]));
				const Vector3 inst_scale(ix.sx, ix.sy, ix.sz);
				auto ensure_body = [&]() {
					if (cb.body.is_valid()) return;
					cb.body = ps->body_create();
					ps->body_set_mode(cb.body, PhysicsServer3D::BODY_MODE_STATIC);
					ps->body_set_space(cb.body, p_space);
					ps->body_set_collision_layer(cb.body, collision_layer);
					ps->body_set_collision_mask(cb.body, collision_mask);
					ps->body_set_state(cb.body, PhysicsServer3D::BODY_STATE_TRANSFORM, Transform3D(Basis(), center));
				};
				if (cfg.type == SHAPE_FROM_SCENE) {
					if (!cfg.scene_tried) fetch_scene_shapes(mid, cfg, p_terrain);
					const int qx = sc::quantize_scale(ix.sx, scale_step), qy = sc::quantize_scale(ix.sy, scale_step), qz = sc::quantize_scale(ix.sz, scale_step);
					for (int si = 0; si < (int)cfg.subs.size(); si++) {
						const SceneShape *sh = get_scene_shape(mid, cfg, si, qx, qy, qz);
						if (!sh) continue;
						ensure_body();
						const Vector3 world_pos = t.origin + region_origin + rot.xform((cfg.subs[si].xf.origin + cfg.offset) * inst_scale);
						const Basis shape_rot = rot * sh->rot;
						ps->body_add_shape(cb.body, sh->rid, Transform3D(shape_rot, world_pos - center));
						cb.shapes++;
						total_shapes++;
						if (debug_draw) {
							float r9[9];
							for (int c = 0; c < 3; c++) {
								const Vector3 col = shape_rot.get_column(c);
								r9[c * 3] = col.x;
								r9[c * 3 + 1] = col.y;
								r9[c * 3 + 2] = col.z;
							}
							const Vector3 dbg = world_pos + shape_rot.xform(sh->dbg_center);
							sc::append_shape_lines(cb.lines, (sc::ShapeKind)sh->kind, r9, dbg.x, dbg.y, dbg.z, sh->dims.x, sh->dims.y, sh->dims.z);
						}
					}
					continue;
				}
				int kind = 0;
				Vector3 dims;
				const RID shape = get_shape(mid, cfg, sc::quantize_scale(ix.sx, scale_step), sc::quantize_scale(ix.sy, scale_step), sc::quantize_scale(ix.sz, scale_step), p_terrain, kind, dims);
				if (!shape.is_valid()) continue;
				ensure_body();
				// A convex hull is already in mesh space (origin = instance origin). Without a hull the mesh's bounding box is used,
				// and that box is centred on the mesh's own centre.
				Vector3 phys_off = cfg.offset;
				if (cfg.type == 4 && cfg.hull.is_empty() && cfg.have_aabb) phys_off += cfg.aabb_center;
				const Vector3 world_pos = t.origin + region_origin + rot.xform(phys_off * inst_scale);
				ps->body_add_shape(cb.body, shape, Transform3D(rot, world_pos - center));
				cb.shapes++;
				total_shapes++;
				if (debug_draw) {
					Vector3 dbg = world_pos;
					if (cfg.type == 4 && !cfg.hull.is_empty()) dbg += rot.xform(cfg.hull_center * inst_scale); // the hull's box is drawn around its own centre
					sc::append_shape_lines(cb.lines, (sc::ShapeKind)kind, ix.rot, dbg.x, dbg.y, dbg.z, dims.x, dims.y, dims.z);
				}
			}
		}
	}
	if (debug_draw) debug_dirty = true;
	cells[{ cx, cz }] = std::move(cb);
}

void ScatterCollider::free_cell_body(CellBody &p_cell) {
	PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
	if (ps && p_cell.body.is_valid()) ps->free_rid(p_cell.body);
	total_shapes -= p_cell.shapes;
	p_cell.body = RID();
	p_cell.shapes = 0;
}

void ScatterCollider::free_cells() {
	for (auto &kv : cells) free_cell_body(kv.second);
	cells.clear();
	to_load.clear();
	total_shapes = 0;
	debug_dirty = true;
}

void ScatterCollider::free_all() {
	free_cells(); // bodies first, shapes after: a shape must not be freed while a body still uses it
	PhysicsServer3D *ps = PhysicsServer3D::get_singleton();
	if (ps) {
		for (auto &kv : shape_cache) ps->free_rid(kv.second);
		for (auto &kv : scene_shape_cache)
			if (kv.second.rid.is_valid()) ps->free_rid(kv.second.rid);
	}
	shape_cache.clear();
	scene_shape_cache.clear();
	burst_next = true;
	plan_timer = 0.f;
}

void ScatterCollider::rebuild() {
	cfg_signature.clear();
	cfgs.clear(); // also drops the cached hulls, so a changed mesh is picked up
	warned.clear();
	cfg_dirty = true;
	free_all();
}

int ScatterCollider::get_body_count() const {
	int n = 0;
	for (const auto &kv : cells)
		if (kv.second.body.is_valid()) n++;
	return n;
}

// ------------------------------------------------------------------ debug wireframe
void ScatterCollider::update_debug_mesh() {
	if (!debug_draw) {
		if (debug_mi) debug_mi->set_visible(false);
		return;
	}
	if (!debug_mi) {
		debug_mi = memnew(MeshInstance3D);
		add_child(debug_mi, false, Node::INTERNAL_MODE_FRONT);
		debug_mi->set_as_top_level(true);
		debug_mi->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
	}
	debug_mi->set_visible(true);
	debug_mi->set_global_transform(Transform3D());
	size_t floats = 0;
	for (const auto &kv : cells) floats += kv.second.lines.size();
	PackedVector3Array verts;
	verts.resize((int64_t)(floats / 3));
	Vector3 *w = verts.ptrw();
	size_t n = 0;
	for (const auto &kv : cells)
		for (size_t i = 0; i + 2 < kv.second.lines.size(); i += 3) w[n++] = Vector3(kv.second.lines[i], kv.second.lines[i + 1], kv.second.lines[i + 2]);
	Ref<ArrayMesh> mesh;
	mesh.instantiate();
	if (n > 0) {
		Array arrays;
		arrays.resize(Mesh::ARRAY_MAX);
		arrays[Mesh::ARRAY_VERTEX] = verts;
		mesh->add_surface_from_arrays(Mesh::PRIMITIVE_LINES, arrays);
		Ref<StandardMaterial3D> mat;
		mat.instantiate();
		mat->set_shading_mode(StandardMaterial3D::SHADING_MODE_UNSHADED);
		mat->set_albedo(Color(1.f, 0.55f, 0.1f));
		mesh->surface_set_material(0, mat);
	}
	debug_mi->set_mesh(mesh);
}

// ------------------------------------------------------------------ per frame
void ScatterCollider::_process(double p_delta) {
	const bool editor = Engine::get_singleton()->is_editor_hint();
	if (!enabled || !is_inside_tree() || (editor && !run_in_editor)) {
		if (!cells.empty() || !shape_cache.empty()) free_all();
		if (debug_mi && debug_mi->is_visible()) debug_mi->set_visible(false);
		return;
	}
	Node *terrain = find_terrain();
	if (!terrain) {
		if (!cells.empty()) free_all();
		return;
	}
	if (TerrainScatter *ts = find_scatter()) {
		if (connected_scatter_id != ts->get_instance_id()) {
			connected_scatter_id = ts->get_instance_id();
			ts->connect("scatter_finished", callable_mp(this, &ScatterCollider::on_scatter_finished)); // new instances: rebuild
			cfg_dirty = true;
		}
	}
	if (cfg_dirty) {
		cfg_dirty = false;
		gather_configs();
	}
	if (cfgs.empty()) {
		if (!cells.empty()) free_all();
		return;
	}
	Variant dv = terrain->call("get_data");
	Object *data = dv;
	if (!data) return;
	const int region_size = (int)(int64_t)terrain->call("get_region_size");
	const float vertex_spacing = (float)(double)terrain->call("get_vertex_spacing");
	if (region_size != last_region_size || vertex_spacing != last_vertex_spacing) {
		free_all();
		last_region_size = region_size;
		last_vertex_spacing = vertex_spacing;
	}
	if (cells_dirty) {
		cells_dirty = false;
		free_cells();
		plan_timer = 0.f;
	}
	Vector3 fp;
	if (!get_follow_position(fp)) return;

	plan_timer -= (float)p_delta;
	if (plan_timer <= 0.f) {
		plan_timer = update_interval;
		std::set<std::pair<int, int>> loaded;
		for (const auto &kv : cells) loaded.insert(kv.first);
		const sc::CellPlan plan = sc::plan_cells(fp.x, fp.z, T3D_CELL_C * vertex_spacing, stream_radius, stream_hysteresis, loaded);
		for (const auto &c : plan.unload) {
			auto it = cells.find(c);
			if (it == cells.end()) continue;
			free_cell_body(it->second);
			cells.erase(it);
			debug_dirty = true;
		}
		to_load.assign(plan.load.begin(), plan.load.end());
	}

	if (!to_load.empty()) {
		Ref<World3D> world = get_world_3d();
		if (world.is_valid()) {
			const RID space = world->get_space();
			const bool burst = burst_next && initial_burst;
			const uint64_t budget = (uint64_t)(apply_budget_ms * 1000.f);
			const uint64_t t0 = Time::get_singleton()->get_ticks_usec();
			int built = 0;
			while (!to_load.empty()) {
				const std::pair<int, int> c = to_load.front();
				to_load.pop_front();
				if (cells.count(c)) continue;
				build_cell(c.first, c.second, data, terrain, region_size, vertex_spacing, space);
				built++;
				if (!burst && Time::get_singleton()->get_ticks_usec() - t0 > budget) break;
			}
			if (to_load.empty()) burst_next = false;
			if (debug_log && built > 0 && burst) UtilityFunctions::print("ScatterCollider: first load built ", built, " cell(s), ", total_shapes, " shape(s), ", (int64_t)get_cached_shape_count(), " shared shape(s).");
		}
	}

	if (debug_draw || debug_mi) {
		debug_timer -= (float)p_delta;
		if (debug_dirty && debug_timer <= 0.f) {
			debug_timer = 0.25f;
			debug_dirty = false;
			update_debug_mesh();
		}
	}
}

void ScatterCollider::_notification(int p_what) {
	switch (p_what) {
		case NOTIFICATION_READY:
			set_process(true);
			break;
		case NOTIFICATION_ENTER_TREE:
			cfg_dirty = true;
			burst_next = true;
			connected_scatter_id = 0;
			update_configuration_warnings();
			break;
		case NOTIFICATION_EXIT_TREE:
			free_all();
			clear_watchers();
			connected_scatter_id = 0;
			cfg_signature.clear();
			cfgs.clear();
			break;
	}
}

ScatterCollider::~ScatterCollider() {
	if (PhysicsServer3D::get_singleton()) free_all();
}

PackedStringArray ScatterCollider::_get_configuration_warnings() const {
	PackedStringArray w;
	if (!find_terrain()) w.push_back("No Terrain3D found. Set terrain_path, or add this node as a child of a TerrainScatter.");
	bool any = false;
	for (int i = 0; i < shapes.size() && !any; i++) {
		Ref<ScatterCollisionEntry> e = shapes[i];
		if (e.is_valid() && e->get_mesh_ids().size() > 0) any = true;
	}
	if (!any) {
		if (TerrainScatter *ts = find_scatter()) {
			auto has_collision = [](const Ref<ScatterProfile> &p) {
				if (p.is_null()) return false;
				Array ls = p->get_layers();
				for (int i = 0; i < ls.size(); i++) {
					Ref<ScatterLayer> l = ls[i];
					if (l.is_valid() && l->get_collision().is_valid() && l->get_mesh_ids().size() > 0) return true;
				}
				return false;
			};
			any = has_collision(ts->get_profile());
			if (!any) {
				TypedArray<Node> vols = ts->find_children("*", "ScatterVolume", true, false);
				for (int i = 0; i < vols.size() && !any; i++) {
					Object *o = vols[i];
					if (ScatterVolume *v = Object::cast_to<ScatterVolume>(o)) any = has_collision(v->get_profile());
				}
			}
		}
	}
	if (!any) w.push_back("Nothing has collision yet. Give a ScatterLayer a 'collision' shape, or add an entry with mesh ids to 'shapes'.");
	return w;
}

// ------------------------------------------------------------------ bindings
void ScatterCollider::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_enabled", "enabled"), &ScatterCollider::set_enabled);
	ClassDB::bind_method(D_METHOD("get_enabled"), &ScatterCollider::get_enabled);
	ClassDB::bind_method(D_METHOD("set_terrain_path", "path"), &ScatterCollider::set_terrain_path);
	ClassDB::bind_method(D_METHOD("get_terrain_path"), &ScatterCollider::get_terrain_path);
	ClassDB::bind_method(D_METHOD("set_scatter_path", "path"), &ScatterCollider::set_scatter_path);
	ClassDB::bind_method(D_METHOD("get_scatter_path"), &ScatterCollider::get_scatter_path);
	ClassDB::bind_method(D_METHOD("set_follow_target", "path"), &ScatterCollider::set_follow_target);
	ClassDB::bind_method(D_METHOD("get_follow_target"), &ScatterCollider::get_follow_target);
	ClassDB::bind_method(D_METHOD("set_shapes", "shapes"), &ScatterCollider::set_shapes);
	ClassDB::bind_method(D_METHOD("get_shapes"), &ScatterCollider::get_shapes);
	ClassDB::bind_method(D_METHOD("set_stream_radius", "metres"), &ScatterCollider::set_stream_radius);
	ClassDB::bind_method(D_METHOD("get_stream_radius"), &ScatterCollider::get_stream_radius);
	ClassDB::bind_method(D_METHOD("set_stream_hysteresis", "metres"), &ScatterCollider::set_stream_hysteresis);
	ClassDB::bind_method(D_METHOD("get_stream_hysteresis"), &ScatterCollider::get_stream_hysteresis);
	ClassDB::bind_method(D_METHOD("set_apply_budget_ms", "ms"), &ScatterCollider::set_apply_budget_ms);
	ClassDB::bind_method(D_METHOD("get_apply_budget_ms"), &ScatterCollider::get_apply_budget_ms);
	ClassDB::bind_method(D_METHOD("set_update_interval", "seconds"), &ScatterCollider::set_update_interval);
	ClassDB::bind_method(D_METHOD("get_update_interval"), &ScatterCollider::get_update_interval);
	ClassDB::bind_method(D_METHOD("set_collision_layer", "layer"), &ScatterCollider::set_collision_layer);
	ClassDB::bind_method(D_METHOD("get_collision_layer"), &ScatterCollider::get_collision_layer);
	ClassDB::bind_method(D_METHOD("set_collision_mask", "mask"), &ScatterCollider::set_collision_mask);
	ClassDB::bind_method(D_METHOD("get_collision_mask"), &ScatterCollider::get_collision_mask);
	ClassDB::bind_method(D_METHOD("set_scale_step", "step"), &ScatterCollider::set_scale_step);
	ClassDB::bind_method(D_METHOD("get_scale_step"), &ScatterCollider::get_scale_step);
	ClassDB::bind_method(D_METHOD("set_initial_burst", "enabled"), &ScatterCollider::set_initial_burst);
	ClassDB::bind_method(D_METHOD("get_initial_burst"), &ScatterCollider::get_initial_burst);
	ClassDB::bind_method(D_METHOD("set_run_in_editor", "enabled"), &ScatterCollider::set_run_in_editor);
	ClassDB::bind_method(D_METHOD("get_run_in_editor"), &ScatterCollider::get_run_in_editor);
	ClassDB::bind_method(D_METHOD("set_debug_draw", "enabled"), &ScatterCollider::set_debug_draw);
	ClassDB::bind_method(D_METHOD("get_debug_draw"), &ScatterCollider::get_debug_draw);
	ClassDB::bind_method(D_METHOD("set_debug_log", "enabled"), &ScatterCollider::set_debug_log);
	ClassDB::bind_method(D_METHOD("get_debug_log"), &ScatterCollider::get_debug_log);
	ClassDB::bind_method(D_METHOD("set_btn_rebuild", "pressed"), &ScatterCollider::set_btn_rebuild);
	ClassDB::bind_method(D_METHOD("get_btn_rebuild"), &ScatterCollider::get_btn_rebuild);
	ClassDB::bind_method(D_METHOD("rebuild"), &ScatterCollider::rebuild);
	ClassDB::bind_method(D_METHOD("get_loaded_cell_count"), &ScatterCollider::get_loaded_cell_count);
	ClassDB::bind_method(D_METHOD("get_body_count"), &ScatterCollider::get_body_count);
	ClassDB::bind_method(D_METHOD("get_shape_count"), &ScatterCollider::get_shape_count);
	ClassDB::bind_method(D_METHOD("get_cached_shape_count"), &ScatterCollider::get_cached_shape_count);

	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "enabled"), "set_enabled", "get_enabled");
	ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "terrain_path", PROPERTY_HINT_NODE_PATH_VALID_TYPES, "Terrain3D"), "set_terrain_path", "get_terrain_path");
	ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "scatter_path", PROPERTY_HINT_NODE_PATH_VALID_TYPES, "TerrainScatter"), "set_scatter_path", "get_scatter_path");
	ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "follow_target", PROPERTY_HINT_NODE_PATH_VALID_TYPES, "Node3D"), "set_follow_target", "get_follow_target");
	ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "shapes", PROPERTY_HINT_TYPE_STRING, String::num_int64(Variant::OBJECT) + "/" + String::num_int64(PROPERTY_HINT_RESOURCE_TYPE) + ":ScatterCollisionEntry"), "set_shapes", "get_shapes");
	ADD_GROUP("Streaming", "");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "stream_radius", PROPERTY_HINT_RANGE, "8,1000,1,or_greater,suffix:m"), "set_stream_radius", "get_stream_radius");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "stream_hysteresis", PROPERTY_HINT_RANGE, "0,200,1,or_greater,suffix:m"), "set_stream_hysteresis", "get_stream_hysteresis");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "apply_budget_ms", PROPERTY_HINT_RANGE, "0.1,20,0.1,suffix:ms"), "set_apply_budget_ms", "get_apply_budget_ms");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "update_interval", PROPERTY_HINT_RANGE, "0.02,5,0.01,suffix:s"), "set_update_interval", "get_update_interval");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "initial_burst"), "set_initial_burst", "get_initial_burst");
	ADD_GROUP("Physics", "");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "collision_layer", PROPERTY_HINT_LAYERS_3D_PHYSICS), "set_collision_layer", "get_collision_layer");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "collision_mask", PROPERTY_HINT_LAYERS_3D_PHYSICS), "set_collision_mask", "get_collision_mask");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "scale_step", PROPERTY_HINT_RANGE, "0.01,0.5,0.01"), "set_scale_step", "get_scale_step");
	ADD_GROUP("Editor and debugging", "");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "run_in_editor"), "set_run_in_editor", "get_run_in_editor");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "debug_draw"), "set_debug_draw", "get_debug_draw");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "debug_log"), "set_debug_log", "get_debug_log");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "rebuild_now", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_EDITOR), "set_btn_rebuild", "get_btn_rebuild");
}
