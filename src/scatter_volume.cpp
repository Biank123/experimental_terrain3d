#include "scatter_volume.h"

#include <cmath>

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "core/outline_edit.h"
#include "terrain_scatter.h"
#include <godot_cpp/core/math.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/transform3d.hpp>

using namespace godot;

void ScatterVolume::notify_changed() {
	if (suppress_notify) return;
	refresh_warnings();
	if (is_inside_tree()) emit_signal("volume_changed");
}

void ScatterVolume::on_curve_changed() {
	update_gizmos(); // D1: the thin outline in the viewport follows every change, draping included
	notify_changed();
}

void ScatterVolume::set_curve(const Ref<Curve3D> &p_curve) {
	const Callable cb = callable_mp(this, &ScatterVolume::on_curve_changed);
	if (curve.is_valid() && curve->is_connected("changed", cb)) curve->disconnect("changed", cb);
	curve = p_curve;
	if (curve.is_valid()) curve->connect("changed", cb);
	update_gizmos();
	notify_changed();
}

void ScatterVolume::set_surface_offset(float v) {
	surface_offset = v < 0.f ? 0.f : v;
	if (is_inside_tree()) drape_on_terrain(); // the outline moves up or down; X/Z (and so the scatter) stay the same
	update_gizmos();
}

void ScatterVolume::_ready() {
	add_to_group(sc_groups::volumes); // lets a TerrainScatter find this volume even when it is not a child of it
	set_notify_transform(true);
	if (get_curve().is_null()) {
		reset_to_circle(shape_radius); // new node: smooth closed circle (a path: a straight line) you can drag
	} else if (get_curve()->is_closed() == path_node) {
		get_curve()->set_closed(!path_node);
	}
	// terrain data may not be ready during the first _ready; drape once it is (also lifts volumes from older builds)
	if (Engine::get_singleton()->is_editor_hint()) call_deferred("drape_on_terrain");
	refresh_warnings();
}

float ScatterVolume::draped_height(float p_x, float p_z, float p_fallback) const {
	TerrainScatter *ts = is_inside_tree() ? get_scatter() : nullptr;
	const float h = ts ? ts->get_terrain_height(Vector3(p_x, 0.f, p_z)) : NAN;
	return std::isfinite(h) ? h + surface_offset : p_fallback;
}

PackedVector3Array ScatterVolume::get_draped_outline(float p_spacing, int p_max_points) const {
	PackedVector3Array out;
	const PackedVector2Array poly = get_polygon_xz();
	if (poly.size() < min_points()) return out;
	std::vector<sc::P2> pts;
	pts.reserve(poly.size());
	for (int i = 0; i < poly.size(); i++) pts.emplace_back(poly[i].x, poly[i].y);
	const float fallback = is_inside_tree() ? get_global_position().y : get_position().y;
	if (path_node && !auto_drape()) { // D3: a path with its own heights is drawn at them, not on the ground
		Ref<Curve3D> c = get_curve();
		const Transform3D xf = is_inside_tree() ? get_global_transform() : get_transform();
		const float len = (float)c->get_baked_length();
		if (len <= 1e-4f) return out;
		const int n = std::max(2, std::min(std::max(2, p_max_points), (int)std::ceil(len / std::max(0.1f, p_spacing)) + 1));
		for (int i = 0; i < n; i++) out.push_back(xf.xform(c->sample_baked(len * (float)i / (float)(n - 1), true)));
		return out;
	}
	if (path_node) { // D3: open line, no closing segment
		const std::vector<sc::P2> rs = sc::resample_open(pts, p_spacing, (size_t)std::max(2, p_max_points));
		for (const sc::P2 &p : rs) out.push_back(Vector3(p.x, draped_height(p.x, p.z, fallback), p.z));
		return out;
	}
	for (const sc::P2 &p : sc::resample_closed(pts, p_spacing, (size_t)std::max(3, p_max_points))) out.push_back(Vector3(p.x, draped_height(p.x, p.z, fallback), p.z));
	return out;
}

TerrainScatter *ScatterVolume::get_scatter() const {
	if (!scatter_node.is_empty() && is_inside_tree()) { // D7: explicit binding wins
		if (TerrainScatter *ts = Object::cast_to<TerrainScatter>(get_node_or_null(scatter_node))) return ts;
	}
	for (Node *n = get_parent(); n; n = n->get_parent()) {
		if (TerrainScatter *ts = Object::cast_to<TerrainScatter>(n)) return ts;
	}
	if (!is_inside_tree()) return nullptr;
	SceneTree *tree = get_tree();
	if (!tree) return nullptr;
	TypedArray<Node> nodes = tree->get_nodes_in_group(sc_groups::nodes);
	for (int i = 0; i < nodes.size(); i++) {
		Object *o = nodes[i];
		TerrainScatter *ts = Object::cast_to<TerrainScatter>(o);
		if (ts && ts->is_inside_tree()) return ts; // first one in tree order
	}
	return nullptr;
}

// Yellow warning icon in the scene tree (hover for the text). Needs no editor plugin.
PackedStringArray ScatterVolume::_get_configuration_warnings() const {
	PackedStringArray w;
	TerrainScatter *ts = get_scatter();
	if (!scatter_node.is_empty() && !Object::cast_to<TerrainScatter>(get_node_or_null(scatter_node))) {
		w.push_back("scatter_node does not point at a TerrainScatter, so the nearest TerrainScatter ancestor is used instead.");
	}
	if (!ts) {
		w.push_back("No TerrainScatter node found in this scene, so this volume does nothing. Add a TerrainScatter node.");
	} else {
		bool is_child = !scatter_node.is_empty() && Object::cast_to<TerrainScatter>(get_node_or_null(scatter_node)) == ts; // bound on purpose
		for (Node *n = get_parent(); n && !is_child; n = n->get_parent()) {
			if (Object::cast_to<TerrainScatter>(n)) {
				is_child = true;
				break;
			}
		}
		if (!is_child) w.push_back(String("This volume is not a child of a TerrainScatter. It is used by '") + String(ts->get_name()) + String("' because that is the first TerrainScatter in the scene. Move it under the node you want to use, or set scatter_node."));
	}
	Ref<Curve3D> c = get_curve();
	if (c.is_null() || c->get_point_count() < min_points()) {
		w.push_back(path_node ? "The path needs at least 2 points. It does nothing until it has them." : "The curve needs at least 3 points. Nothing is scattered by this volume until it has them.");
	}
	return w;
}

void ScatterVolume::refresh_warnings() {
	if (!is_inside_tree()) return;
	String key = String("|").join(_get_configuration_warnings());
	if (key == last_warning_key) return;
	last_warning_key = key;
	update_configuration_warnings();
}

void ScatterVolume::_notification(int p_what) {
	if (p_what == NOTIFICATION_EXIT_TREE && Engine::get_singleton()->is_editor_hint()) {
		// deleted, cut or moved: its node takes back everything it caused, right away (a move re-adds it on re-entry)
		if (TerrainScatter *ts = get_scatter()) ts->on_shape_exit(this);
		return;
	}
	if (p_what == NOTIFICATION_TRANSFORM_CHANGED) {
		// D1: moving the volume (or its parent) moves the outline over other ground: put the points back on it.
		// Draping changes only heights, so it does not re-scatter; the move itself does (notify_changed).
		if (Engine::get_singleton()->is_editor_hint()) drape_on_terrain();
		update_gizmos();
		notify_changed();
	}
}

// Smooth closed circle made of bezier points (handle length = 4/3 * tan(pi / 2N) * r gives a near-perfect circle).
void ScatterVolume::reset_to_circle(float p_radius, int p_points) {
	if (p_points < 3) p_points = 3;
	Ref<Curve3D> c = get_curve();
	if (c.is_null()) {
		c.instantiate();
		set_curve(c);
	}
	suppress_notify = true;
	c->clear_points();
	if (path_node) { // D3: a straight line along X, 2 * radius long
		for (int i = 0; i < 3; i++) c->add_point(Vector3(-p_radius + p_radius * i, 0.f, 0.f));
		c->set_closed(false);
	} else {
		const float k = (4.f / 3.f) * Math::tan(3.14159265f / (2.f * p_points)) * p_radius;
		for (int i = 0; i < p_points; i++) {
			float a = 6.2831853f * i / p_points;
			Vector3 pos(p_radius * Math::cos(a), 0.f, p_radius * Math::sin(a));
			Vector3 out(-Math::sin(a) * k, 0.f, Math::cos(a) * k);
			c->add_point(pos, -out, out);
		}
		c->set_closed(true);
	}
	on_shape_reset();
	drape_on_terrain(); // A5: never leave the new points at height 0 when the terrain is known
	suppress_notify = false;
	notify_changed();
}

// A5: puts every curve point on the terrain surface (world height from Terrain3D), keeping its X/Z. Does not trigger a re-scatter,
// because the outline in X/Z does not change. Skipped for points over a hole or outside any region (height unknown).
bool ScatterVolume::drape_on_terrain() {
	Ref<Curve3D> c = get_curve();
	if (c.is_null() || c->get_point_count() == 0 || !is_inside_tree()) return false;
	if (!auto_drape()) return true; // D3: a path with its own heights keeps them
	TerrainScatter *ts = get_scatter();
	if (!ts) return false;
	const Transform3D xf = get_global_transform();
	const Vector3 up = xf.basis.get_column(1);
	if (std::fabs(up.x) > 1e-3f || std::fabs(up.z) > 1e-3f) {
		if (!tilt_warned) UtilityFunctions::push_warning("ScatterVolume '", get_name(), "': node is tilted, so its curve cannot be draped without changing its shape. Keep the node upright.");
		tilt_warned = true;
		return false;
	}
	tilt_warned = false;
	const Transform3D inv = xf.affine_inverse();
	const bool was = suppress_notify;
	suppress_notify = true;
	bool all_ok = true;
	for (int i = 0; i < c->get_point_count(); i++) {
		const Vector3 g = xf.xform(c->get_point_position(i));
		const float h = ts->get_terrain_height(g);
		if (std::isnan(h)) {
			all_ok = false;
			continue;
		}
		const Vector3 local = inv.xform(Vector3(g.x, h + surface_offset, g.z));
		if (!c->get_point_position(i).is_equal_approx(local)) c->set_point_position(i, local); // D1: no change, no signal
	}
	suppress_notify = was;
	return all_ok;
}

Array ScatterVolume::get_curve_data() const {
	PackedVector3Array pos, in, out;
	Ref<Curve3D> c = get_curve();
	if (c.is_valid()) {
		for (int i = 0; i < c->get_point_count(); i++) {
			pos.push_back(c->get_point_position(i));
			in.push_back(c->get_point_in(i));
			out.push_back(c->get_point_out(i));
		}
	}
	Array a;
	a.push_back(pos);
	a.push_back(in);
	a.push_back(out);
	return a;
}

void ScatterVolume::set_curve_data(const Array &p_data) {
	if (p_data.size() < 3) return;
	const PackedVector3Array pos = p_data[0], in = p_data[1], out = p_data[2];
	Ref<Curve3D> c = get_curve();
	if (c.is_null()) {
		c.instantiate();
		set_curve(c);
	}
	const bool was = suppress_notify;
	suppress_notify = true;
	if (c->get_point_count() != pos.size()) {
		c->clear_points();
		for (int i = 0; i < pos.size(); i++) c->add_point(pos[i], i < in.size() ? in[i] : Vector3(), i < out.size() ? out[i] : Vector3());
	} else {
		for (int i = 0; i < pos.size(); i++) {
			c->set_point_position(i, pos[i]);
			c->set_point_in(i, i < in.size() ? in[i] : Vector3());
			c->set_point_out(i, i < out.size() ? out[i] : Vector3());
		}
	}
	if (c->is_closed() == path_node) c->set_closed(!path_node);
	suppress_notify = was;
	notify_changed();
}

double ScatterVolume::estimate_instance_count() const {
	if (!enabled || !is_scatter()) return 0.0;
	Ref<ScatterProfile> p = profile;
	if (p.is_null()) {
		if (TerrainScatter *ts = get_scatter()) p = ts->get_profile();
	}
	if (p.is_null()) return 0.0;
	double density = 0.0;
	Array ls = p->get_layers();
	for (int i = 0; i < ls.size(); i++) {
		Ref<ScatterLayer> l = ls[i];
		if (l.is_valid() && p->layer_is_active(l.ptr()) && l->get_mesh_ids().size() > 0) density += l->get_density();
	}
	const PackedVector2Array poly = get_polygon_xz();
	double area = 0.0;
	for (int i = 0; i < poly.size(); i++) {
		const Vector2 a = poly[i], b = poly[(i + 1) % poly.size()];
		area += (double)a.x * b.y - (double)b.x * a.y;
	}
	return std::fabs(area * 0.5) * density;
}

PackedVector2Array ScatterVolume::get_polygon_xz() const {
	PackedVector2Array out;
	Ref<Curve3D> c = get_curve();
	if (c.is_null() || c->get_point_count() < min_points()) return out;
	Transform3D xf = is_inside_tree() ? get_global_transform() : get_transform();
	PackedVector3Array pts = c->tessellate();
	for (int i = 0; i < pts.size(); i++) {
		Vector3 w = xf.xform(pts[i]);
		out.push_back(Vector2(w.x, w.z));
	}
	return out;
}

AABB ScatterVolume::get_bounds() const {
	PackedVector2Array p = get_polygon_xz();
	if (p.size() < min_points()) return AABB();
	Vector2 mn = p[0], mx = p[0];
	for (int i = 1; i < p.size(); i++) {
		mn.x = Math::min(mn.x, p[i].x); mn.y = Math::min(mn.y, p[i].y);
		mx.x = Math::max(mx.x, p[i].x); mx.y = Math::max(mx.y, p[i].y);
	}
	const float m = get_bounds_margin(); // D3: a path's width
	return AABB(Vector3(mn.x - m, 0, mn.y - m), Vector3(mx.x - mn.x + 2 * m, 1, mx.y - mn.y + 2 * m));
}

void ScatterVolume::set_mode(int v) {
	v = v < 0 ? 0 : (v > 2 ? 2 : v);
	if (v == mode) return;
	mode = v;
	update_gizmos();
	notify_property_list_changed();
	notify_changed();
}

// D5: only the settings of the chosen mode are shown (hidden ones stay saved).
void ScatterVolume::_validate_property(PropertyInfo &p_property) const {
	const StringName n = p_property.name;
	bool hide = false;
	if (n == StringName("edge_falloff") || n == StringName("profile")) hide = mode != 0;
	else if (n == StringName("feather") || n == StringName("also_block_scatter")) hide = mode != 2;
	if (hide) p_property.usage = PROPERTY_USAGE_STORAGE;
}

void ScatterVolume::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_curve", "curve"), &ScatterVolume::set_curve);
	ClassDB::bind_method(D_METHOD("get_curve"), &ScatterVolume::get_curve);
	ClassDB::bind_method(D_METHOD("set_surface_offset", "metres"), &ScatterVolume::set_surface_offset);
	ClassDB::bind_method(D_METHOD("get_surface_offset"), &ScatterVolume::get_surface_offset);
	ClassDB::bind_method(D_METHOD("get_draped_outline", "spacing", "max_points"), &ScatterVolume::get_draped_outline, DEFVAL(1.f), DEFVAL(1500));
	ClassDB::bind_method(D_METHOD("set_enabled", "enabled"), &ScatterVolume::set_enabled);
	ClassDB::bind_method(D_METHOD("get_enabled"), &ScatterVolume::get_enabled);
	ClassDB::bind_method(D_METHOD("set_mode", "mode"), &ScatterVolume::set_mode);
	ClassDB::bind_method(D_METHOD("get_mode"), &ScatterVolume::get_mode);
	ClassDB::bind_method(D_METHOD("set_feather", "metres"), &ScatterVolume::set_feather);
	ClassDB::bind_method(D_METHOD("get_feather"), &ScatterVolume::get_feather);
	ClassDB::bind_method(D_METHOD("set_also_block_scatter", "enabled"), &ScatterVolume::set_also_block_scatter);
	ClassDB::bind_method(D_METHOD("get_also_block_scatter"), &ScatterVolume::get_also_block_scatter);
	ClassDB::bind_method(D_METHOD("set_negative", "negative"), &ScatterVolume::set_negative);
	ClassDB::bind_method(D_METHOD("get_negative"), &ScatterVolume::get_negative);
	ClassDB::bind_method(D_METHOD("set_edge_falloff", "metres"), &ScatterVolume::set_edge_falloff);
	ClassDB::bind_method(D_METHOD("get_edge_falloff"), &ScatterVolume::get_edge_falloff);
	ClassDB::bind_method(D_METHOD("set_profile", "profile"), &ScatterVolume::set_profile);
	ClassDB::bind_method(D_METHOD("get_profile"), &ScatterVolume::get_profile);
	ClassDB::bind_method(D_METHOD("set_baked_bounds", "bounds"), &ScatterVolume::set_baked_bounds);
	ClassDB::bind_method(D_METHOD("get_baked_bounds"), &ScatterVolume::get_baked_bounds);
	ClassDB::bind_method(D_METHOD("set_shape_radius", "metres"), &ScatterVolume::set_shape_radius);
	ClassDB::bind_method(D_METHOD("get_shape_radius"), &ScatterVolume::get_shape_radius);
	ClassDB::bind_method(D_METHOD("set_btn_reset_shape", "pressed"), &ScatterVolume::set_btn_reset_shape);
	ClassDB::bind_method(D_METHOD("get_btn_reset_shape"), &ScatterVolume::get_btn_reset_shape);
	ClassDB::bind_method(D_METHOD("set_btn_drape", "pressed"), &ScatterVolume::set_btn_drape);
	ClassDB::bind_method(D_METHOD("get_btn_drape"), &ScatterVolume::get_btn_drape);
	ClassDB::bind_method(D_METHOD("drape_on_terrain"), &ScatterVolume::drape_on_terrain);
	ClassDB::bind_method(D_METHOD("reset_to_circle", "radius", "points"), &ScatterVolume::reset_to_circle, DEFVAL(8));
	ClassDB::bind_method(D_METHOD("get_polygon_xz"), &ScatterVolume::get_polygon_xz);
	ClassDB::bind_method(D_METHOD("get_curve_data"), &ScatterVolume::get_curve_data);
	ClassDB::bind_method(D_METHOD("set_curve_data", "data"), &ScatterVolume::set_curve_data);
	ClassDB::bind_method(D_METHOD("estimate_instance_count"), &ScatterVolume::estimate_instance_count);
	ClassDB::bind_method(D_METHOD("get_bounds"), &ScatterVolume::get_bounds);

	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "enabled"), "set_enabled", "get_enabled");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "mode", PROPERTY_HINT_ENUM, "Scatter,Hole,Protect terrain"), "set_mode", "get_mode");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "negative", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "set_negative", "get_negative"); // pre-D5 scenes
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "feather", PROPERTY_HINT_RANGE, "0,100,0.1,or_greater,suffix:m"), "set_feather", "get_feather");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "also_block_scatter"), "set_also_block_scatter", "get_also_block_scatter");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "edge_falloff", PROPERTY_HINT_RANGE, "0,100,0.1,or_greater,suffix:m"), "set_edge_falloff", "get_edge_falloff");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "profile", PROPERTY_HINT_RESOURCE_TYPE, "ScatterProfile"), "set_profile", "get_profile");
	ClassDB::bind_method(D_METHOD("set_scatter_node", "path"), &ScatterVolume::set_scatter_node);
	ClassDB::bind_method(D_METHOD("get_scatter_node"), &ScatterVolume::get_scatter_node);
	ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "scatter_node", PROPERTY_HINT_NODE_PATH_VALID_TYPES, "TerrainScatter"), "set_scatter_node", "get_scatter_node");
	ADD_GROUP("Shape", "");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "curve", PROPERTY_HINT_RESOURCE_TYPE, "Curve3D"), "set_curve", "get_curve"); // same name as Path3D's, so older scenes load
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "surface_offset", PROPERTY_HINT_RANGE, "0,10,0.05,or_greater,suffix:m"), "set_surface_offset", "get_surface_offset");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "shape_radius", PROPERTY_HINT_RANGE, "0.5,500,0.5,or_greater,suffix:m"), "set_shape_radius", "get_shape_radius");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "reset_shape_now", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_EDITOR), "set_btn_reset_shape", "get_btn_reset_shape");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "drape_now", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_EDITOR), "set_btn_drape", "get_btn_drape");
	ADD_PROPERTY(PropertyInfo(Variant::AABB, "baked_bounds", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_baked_bounds", "get_baked_bounds");

	ADD_SIGNAL(MethodInfo("volume_changed"));
}
