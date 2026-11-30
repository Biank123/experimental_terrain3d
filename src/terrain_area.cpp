#include "terrain_area.h"

#include <cmath>

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <godot_cpp/classes/editor_undo_redo_manager.hpp>
#include <godot_cpp/classes/geometry2d.hpp>

#include "core/outline_edit.h"
#include "scatter_editor_plugin.h"
#include "sculpt_brushes.h"
#include "terrain_scatter.h"
#include <godot_cpp/core/math.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/transform3d.hpp>

using namespace godot;

void TerrainArea::notify_changed() {
	if (suppress_notify) return;
	refresh_warnings();
	if (is_inside_tree()) emit_signal("volume_changed");
}

void TerrainArea::on_curve_changed() {
	update_gizmos(); // D1: the thin outline in the viewport follows every change, draping included
	notify_changed();
}

void TerrainArea::set_curve(const Ref<Curve3D> &p_curve) {
	const Callable cb = callable_mp(this, &TerrainArea::on_curve_changed);
	if (curve.is_valid() && curve->is_connected("changed", cb)) curve->disconnect("changed", cb);
	curve = p_curve;
	if (curve.is_valid()) curve->connect("changed", cb);
	update_gizmos();
	notify_changed();
}

void TerrainArea::set_surface_offset(float v) {
	surface_offset = v < 0.f ? 0.f : v;
	if (is_inside_tree()) drape_on_terrain(); // the outline moves up or down; X/Z (and so the scatter) stay the same
	update_gizmos();
}

void TerrainArea::_ready() {
	add_to_group(sc_groups::volumes); // lets a TerrainScatter find this volume even when it is not a child of it
	set_notify_transform(true);
	if (get_curve().is_null()) {
		// just added by the user: the editor sets the owner after this, and a saved, copied or undone node has a curve
		if (Engine::get_singleton()->is_editor_hint() && get_owner() == nullptr) callable_mp(this, &TerrainArea::place_at_camera).call_deferred();
		reset_to_circle(shape_radius); // new node: smooth closed circle (a path: a straight line) you can drag
	} else if (get_curve()->is_closed() == path_node) {
		get_curve()->set_closed(!path_node);
	}
	// terrain data may not be ready during the first _ready; drape once it is (also lifts volumes from older builds)
	if (Engine::get_singleton()->is_editor_hint()) call_deferred("drape_on_terrain");
	refresh_warnings();
}

void TerrainArea::place_at_camera() {
	if (!is_inside_tree() || get_transform() != Transform3D()) return; // a script already placed it
	Node *root = get_tree()->get_edited_scene_root();
	if (!root || get_owner() != root) return;
	TerrainScatter *ts = get_scatter();
	Vector3 pos;
	if (ts && ts->get_camera_ground(pos)) set_global_position(pos);
}

float TerrainArea::draped_height(float p_x, float p_z, float p_fallback) const {
	TerrainScatter *ts = is_inside_tree() ? get_scatter() : nullptr;
	const float h = ts ? ts->get_terrain_height(Vector3(p_x, 0.f, p_z)) : NAN;
	return std::isfinite(h) ? h + surface_offset : p_fallback;
}

PackedVector3Array TerrainArea::get_draped_outline(float p_spacing, int p_max_points) const {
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

TerrainScatter *TerrainArea::get_scatter() const {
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
PackedStringArray TerrainArea::_get_configuration_warnings() const {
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
	if (picks_layers()) {
		if (affected_layers.is_empty()) {
			w.push_back(is_protect() ? "No layers are picked in affected_layers, so no layer is held back here (paths still are). Pick layers or turn affect_all_layers on." : "No layers are picked in affected_layers, so this hole does nothing. Pick layers or turn affect_all_layers on.");
		} else if (ts) {
			const PackedStringArray known = ts->get_layer_choices(true);
			PackedStringArray missing;
			for (int i = 0; i < affected_layers.size(); i++)
				if (!known.has(affected_layers[i])) missing.push_back(affected_layers[i]);
			if (!missing.is_empty()) w.push_back(String("affected_layers has layers that do not exist any more: ") + String(", ").join(missing) + ".");
		}
	}
	if (is_sculpt()) {
		if (ts && !ts->get_terrain_changes()) w.push_back(String("'") + String(ts->get_name()) + "' has terrain_changes off, so this sculpt area has no effect.");
		PackedStringArray missing;
		auto check = [&](const String &p_name) {
			if (!p_name.is_empty() && !SculptBrushes::exists(p_name) && !missing.has(p_name)) missing.push_back(p_name);
		};
		if (fill_tool > 0) check(fill_brush);
		Object *terrain = ts ? ts->get_terrain_object() : nullptr;
		Object *assets = terrain ? (Object *)terrain->call("get_assets") : nullptr;
		const int64_t textures = assets && assets->has_method("get_texture_count") ? (int64_t)assets->call("get_texture_count") : -1;
		int bad_texture = -1;
		for (const auto &s : parsed) {
			if (s->tool != sc::SCULPT_RASTER) check(String::utf8(s->brush.c_str()));
			if ((s->tool == sc::SCULPT_PAINT || s->tool == sc::SCULPT_SPRAY) && textures >= 0 && s->texture >= textures) bad_texture = s->texture;
		}
		if (!missing.is_empty()) w.push_back(String("Brush not found: ") + String(", ").join(missing) + ". A round brush is used instead. Put the file back in addons/terrain_3d/brushes or your own brush folder.");
		if (bad_texture >= 0) w.push_back(String("A stroke paints texture ") + String::num_int64(bad_texture) + ", which is not in the terrain's assets.");
		if (stamp_count > 200000) w.push_back(String("This area has ") + String::num_int64(stamp_count) + " brush stamps, so it gets slow to update and large to save. Use Collapse strokes, or continue in a new area.");
	}
	return w;
}

void TerrainArea::refresh_warnings() {
	if (!is_inside_tree()) return;
	String key = String("|").join(_get_configuration_warnings());
	if (key == last_warning_key) return;
	last_warning_key = key;
	update_configuration_warnings();
}

void TerrainArea::_notification(int p_what) {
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
void TerrainArea::reset_to_circle(float p_radius, int p_points) {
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
bool TerrainArea::drape_on_terrain() {
	Ref<Curve3D> c = get_curve();
	if (c.is_null() || c->get_point_count() == 0 || !is_inside_tree()) return false;
	if (!auto_drape()) return true; // D3: a path with its own heights keeps them
	TerrainScatter *ts = get_scatter();
	if (!ts) return false;
	const Transform3D xf = get_global_transform();
	const Vector3 up = xf.basis.get_column(1);
	if (std::fabs(up.x) > 1e-3f || std::fabs(up.z) > 1e-3f) {
		if (!tilt_warned) UtilityFunctions::push_warning("TerrainArea '", get_name(), "': node is tilted, so its curve cannot be draped without changing its shape. Keep the node upright.");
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

Array TerrainArea::get_curve_data() const {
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
	if (!path_node) a.push_back(stroke_offset);
	return a;
}

void TerrainArea::set_curve_data(const Array &p_data) {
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
	if (!path_node && p_data.size() > 3 && p_data[3].get_type() == Variant::VECTOR2) stroke_offset = p_data[3];
	suppress_notify = was;
	notify_changed();
}

double TerrainArea::estimate_instance_count() const {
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

PackedVector2Array TerrainArea::get_polygon_xz() const {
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

AABB TerrainArea::get_bounds() const {
	PackedVector2Array p = get_polygon_xz();
	if (p.size() < min_points()) return AABB();
	Vector2 mn = p[0], mx = p[0];
	for (int i = 1; i < p.size(); i++) {
		mn.x = Math::min(mn.x, p[i].x); mn.y = Math::min(mn.y, p[i].y);
		mx.x = Math::max(mx.x, p[i].x); mx.y = Math::max(mx.y, p[i].y);
	}
	if (is_sculpt() && !clip_to_outline && !parsed.empty()) { // E1: strokes may reach past the outline
		const sc::SculptXform xf = get_sculpt_xform();
		sc::SculptRect r;
		for (const auto &s : parsed) r.add(sc::sculpt_stroke_rect(*s, xf, 1.f));
		if (!r.empty()) {
			mn = Vector2(Math::min(mn.x, (float)r.x0), Math::min(mn.y, (float)r.z0));
			mx = Vector2(Math::max(mx.x, (float)r.x1), Math::max(mx.y, (float)r.z1));
		}
	}
	const float m = get_bounds_margin(); // D3: a path's width
	return AABB(Vector3(mn.x - m, 0, mn.y - m), Vector3(mx.x - mn.x + 2 * m, 1, mx.y - mn.y + 2 * m));
}

void TerrainArea::set_mode(int v) {
	v = v < 0 ? 0 : (v > 3 ? 3 : v);
	if (v == mode) return;
	mode = v;
	update_gizmos();
	notify_property_list_changed();
	notify_changed();
}

void TerrainArea::set_affect_all_layers(bool v) {
	if (v == affect_all_layers) return;
	affect_all_layers = v;
	notify_property_list_changed();
	notify_changed();
	refresh_warnings();
}

PackedStringArray TerrainArea::get_layer_choices() const {
	TerrainScatter *ts = is_inside_tree() ? get_scatter() : nullptr;
	return ts ? ts->get_layer_choices(is_protect()) : PackedStringArray(); // a hole only cuts its own node's layers
}

// D5: only the settings of the chosen mode are shown (hidden ones stay saved).
void TerrainArea::_validate_property(PropertyInfo &p_property) const {
	const StringName n = p_property.name;
	bool hide = false;
	if (n == StringName("edge_falloff") || n == StringName("profile")) hide = mode != 0;
	else if (n == StringName("feather")) hide = mode != 2 && mode != 3;
	else if (n == StringName("also_block_scatter")) hide = mode != 2;
	else if (n == StringName("affect_all_layers")) hide = mode != 1 && mode != 2;
	else if (n == StringName("affected_layers")) hide = !picks_layers();
	else if (n == StringName("amount") || n == StringName("apply_order") || n == StringName("clip_to_outline") || n == StringName("respect_protect") || n == StringName("add_regions") || n == StringName("fill_tool")) hide = mode != 3 || path_node;
	else if (n == StringName("fill_strength") || n == StringName("fill_brush")) hide = mode != 3 || fill_tool == 0;
	else if (n == StringName("fill_height")) hide = mode != 3 || (fill_tool != 1 && fill_tool != 2);
	else if (n == StringName("fill_slope_from") || n == StringName("fill_slope_to")) hide = mode != 3 || fill_tool != 4;
	else if (n == StringName("Fill") && p_property.usage == PROPERTY_USAGE_GROUP) {
		if (mode != 3 || path_node) p_property.usage = PROPERTY_USAGE_NONE;
		return;
	}
	if (hide) p_property.usage = PROPERTY_USAGE_STORAGE;
}

// ------------------------------------------------------------------ E1: strokes
void TerrainArea::append_parsed(const PackedByteArray &p_bytes) {
	auto s = std::make_shared<sc::SculptStroke>();
	if (!sc::SculptStroke::parse(std::string(reinterpret_cast<const char *>(p_bytes.ptr()), (size_t)p_bytes.size()), *s)) {
		UtilityFunctions::push_warning("TerrainArea '", get_name(), "': a sculpt stroke could not be read and is ignored.");
		s->tool = sc::SCULPT_RAISE; // keeps the list in step with `strokes`, does nothing
		s->stamps.clear();
	}
	stamp_count += (int64_t)s->stamps.size();
	parsed.push_back(s);
	parsed_hash.push_back(sc::sculpt_hash(p_bytes.ptr(), (size_t)p_bytes.size()));
}

void TerrainArea::set_strokes(const Array &p_strokes) {
	strokes = Array();
	parsed.clear();
	parsed_hash.clear();
	stamp_count = 0;
	for (int i = 0; i < p_strokes.size(); i++) {
		if (p_strokes[i].get_type() != Variant::PACKED_BYTE_ARRAY) continue;
		const PackedByteArray b = p_strokes[i];
		strokes.push_back(b);
		append_parsed(b);
	}
	notify_changed();
}

void TerrainArea::push_stroke(const PackedByteArray &p_bytes) {
	strokes.push_back(p_bytes);
	append_parsed(p_bytes);
	notify_changed();
}

void TerrainArea::pop_stroke() {
	if (strokes.is_empty()) return;
	stamp_count -= (int64_t)parsed.back()->stamps.size();
	strokes.remove_at(strokes.size() - 1);
	parsed.pop_back();
	parsed_hash.pop_back();
	notify_changed();
}

sc::SculptXform TerrainArea::get_sculpt_xform() const {
	const Transform3D t = is_inside_tree() ? get_global_transform() : get_transform();
	sc::SculptXform x;
	const Vector3 cx = t.basis.get_column(0), cz = t.basis.get_column(2);
	x.m00 = cx.x;
	x.m10 = cx.z;
	x.m01 = cz.x;
	x.m11 = cz.z;
	x.ox = t.origin.x + x.m00 * stroke_offset.x + x.m01 * stroke_offset.y;
	x.oz = t.origin.z + x.m10 * stroke_offset.x + x.m11 * stroke_offset.y;
	return x;
}

void TerrainArea::add_stroke(int p_tool, const PackedVector3Array &p_points, const Dictionary &p_settings) {
	if (p_tool < 0 || p_tool >= sc::SCULPT_TOOL_COUNT || p_points.is_empty()) return;
	const sc::SculptXform xf = get_sculpt_xform();
	const float scale = std::max(1e-4f, xf.size_scale());
	sc::SculptStroke s;
	s.tool = p_tool;
	s.size = (float)(double)p_settings.get("size", 20.0) / scale;
	s.strength = (float)(double)p_settings.get("strength", 0.33);
	s.gamma = (float)(double)p_settings.get("gamma", 1.0);
	s.height = (float)(double)p_settings.get("height", 0.0);
	s.subtract = (bool)p_settings.get("subtract", false);
	s.texture = (int)(int64_t)p_settings.get("texture", 0);
	s.wetness = (float)(double)p_settings.get("wetness", 0.0);
	const Color col = p_settings.get("color", Color(1, 1, 1));
	s.color[0] = col.r;
	s.color[1] = col.g;
	s.color[2] = col.b;
	s.brush = std::string(String(p_settings.get("brush", "circle0.exr")).utf8().get_data());
	const Vector3 a = p_settings.get("slope_from", Vector3()), b = p_settings.get("slope_to", Vector3());
	xf.to_local(a.x, a.z, s.ax, s.az);
	xf.to_local(b.x, b.z, s.bx, s.bz);
	s.ah = a.y;
	s.bh = b.y;
	const float rot = (float)(double)p_settings.get("rotation", 0.0);
	for (int i = 0; i < p_points.size(); i++) {
		sc::SculptStamp st;
		xf.to_local(p_points[i].x, p_points[i].z, st.x, st.z);
		st.rot = rot;
		s.stamps.push_back(st);
	}
	const std::string raw = s.serialize();
	PackedByteArray bytes;
	bytes.resize((int64_t)raw.size());
	memcpy(bytes.ptrw(), raw.data(), raw.size());
	push_stroke(bytes);
}

Array TerrainArea::outline_from_strokes() const {
	PackedVector2Array pts;
	const sc::SculptXform xf = get_sculpt_xform();
	for (const auto &s : parsed) {
		if (s->tool == sc::SCULPT_RASTER) {
			for (int k = 0; k < 4; k++) {
				float x, z;
				xf.to_world(s->rx + ((k & 1) ? s->rw : 0) * s->rstep, s->rz + ((k & 2) ? s->rh : 0) * s->rstep, x, z);
				pts.push_back(Vector2(x, z));
			}
			continue;
		}
		const float r = s->size * 0.5f * xf.scale();
		for (const sc::SculptStamp &st : s->stamps) {
			float x, z;
			xf.to_world(st.x, st.z, x, z);
			for (int k = 0; k < 12; k++) pts.push_back(Vector2(x + r * Math::cos(6.28318530718 * k / 12.0), z + r * Math::sin(6.28318530718 * k / 12.0)));
		}
	}
	if (pts.size() < 3 || !is_inside_tree()) return Array();
	const PackedVector2Array hull = Geometry2D::get_singleton()->convex_hull(pts);
	std::vector<sc::P2> ring;
	float len = 0.f;
	for (int i = 0; i + 1 < hull.size(); i++) {
		ring.emplace_back(hull[i].x, hull[i].y);
		len += hull[i].distance_to(hull[i + 1]);
	}
	if (ring.size() < 3) return Array();
	const std::vector<sc::P2> rs = sc::resample_closed(ring, std::max(0.5f, len / 16.f), 16);
	const Transform3D inv = get_global_transform().affine_inverse();
	PackedVector3Array pos, in, out;
	for (const sc::P2 &p : rs) pos.push_back(inv.xform(Vector3(p.x, draped_height(p.x, p.z, get_global_position().y), p.z)));
	const int n = (int)pos.size();
	if (n < 3) return Array();
	for (int i = 0; i < n; i++) { // smooth points
		Vector3 d = (pos[(i + 1) % n] - pos[(i + n - 1) % n]) / 6.f;
		d.y = 0.f;
		in.push_back(-d);
		out.push_back(d);
	}
	Array a;
	a.push_back(pos);
	a.push_back(in);
	a.push_back(out);
	a.push_back(stroke_offset);
	return a;
}

// ------------------------------------------------------------------ the old name
PackedStringArray ScatterVolume::_get_configuration_warnings() const {
	PackedStringArray w = TerrainArea::_get_configuration_warnings();
	w.push_back("ScatterVolume is now called TerrainArea. This node keeps working; convert it with the button in its inspector, or all of them with Convert in the Scatter toolbar (undoable).");
	return w;
}

int ScatterVolume::convert_nodes(const std::vector<ScatterVolume *> &p_nodes) {
	ScatterEditorPlugin *plugin = ScatterEditorPlugin::get_singleton();
	EditorUndoRedoManager *ur = plugin ? plugin->get_undo_redo_manager() : nullptr;
	if (!ur || p_nodes.empty()) return 0;
	int done = 0;
	ur->create_action(p_nodes.size() > 1 ? "Convert ScatterVolumes to TerrainArea" : "Convert ScatterVolume to TerrainArea", UndoRedo::MERGE_DISABLE, p_nodes[0]);
	for (ScatterVolume *old : p_nodes) {
		if (!old->is_inside_tree() || !old->get_parent()) continue;
		TerrainArea *area = memnew(TerrainArea);
		const TypedArray<Dictionary> props = old->get_property_list();
		for (int i = 0; i < props.size(); i++) {
			const Dictionary d = props[i];
			const int64_t usage = d["usage"];
			const StringName name = d["name"];
			if (!(usage & PROPERTY_USAGE_STORAGE) || name == StringName("owner") || name == StringName("scene_file_path")) continue;
			area->set(name, old->get(name)); // script too, so a scripted node keeps its script
		}
		const TypedArray<StringName> groups = old->get_groups();
		for (int i = 0; i < groups.size(); i++)
			if (!String(groups[i]).begins_with("_")) area->add_to_group(groups[i], true);
		const StringName name = old->get_name();
		ur->add_do_method(old, "replace_by", area, false);
		ur->add_do_method(area, "set_name", name);
		ur->add_do_reference(area);
		ur->add_undo_method(area, "replace_by", old, false);
		ur->add_undo_method(old, "set_name", name);
		ur->add_undo_reference(old);
		done++;
	}
	ur->commit_action();
	return done;
}

void ScatterVolume::convert_to_area() { callable_mp_static(&ScatterVolume::_convert_deferred).call_deferred((int64_t)get_instance_id()); }

void ScatterVolume::_convert_deferred(int64_t p_id) { // not from inside this node's own inspector
	if (ScatterVolume *v = Object::cast_to<ScatterVolume>(UtilityFunctions::instance_from_id(p_id))) convert_nodes({ v });
}

void ScatterVolume::_bind_methods() {
	ClassDB::bind_method(D_METHOD("convert_to_area"), &ScatterVolume::convert_to_area);
	ClassDB::bind_method(D_METHOD("get_btn_convert"), &ScatterVolume::get_btn_convert);
	ADD_PROPERTY(PropertyInfo(Variant::CALLABLE, "convert_now", PROPERTY_HINT_TOOL_BUTTON, "Convert to TerrainArea,Reload", PROPERTY_USAGE_EDITOR), "", "get_btn_convert");
}

void TerrainArea::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_curve", "curve"), &TerrainArea::set_curve);
	ClassDB::bind_method(D_METHOD("get_curve"), &TerrainArea::get_curve);
	ClassDB::bind_method(D_METHOD("set_surface_offset", "metres"), &TerrainArea::set_surface_offset);
	ClassDB::bind_method(D_METHOD("get_surface_offset"), &TerrainArea::get_surface_offset);
	ClassDB::bind_method(D_METHOD("get_draped_outline", "spacing", "max_points"), &TerrainArea::get_draped_outline, DEFVAL(1.f), DEFVAL(1500));
	ClassDB::bind_method(D_METHOD("set_enabled", "enabled"), &TerrainArea::set_enabled);
	ClassDB::bind_method(D_METHOD("get_enabled"), &TerrainArea::get_enabled);
	ClassDB::bind_method(D_METHOD("set_mode", "mode"), &TerrainArea::set_mode);
	ClassDB::bind_method(D_METHOD("get_mode"), &TerrainArea::get_mode);
	ClassDB::bind_method(D_METHOD("set_feather", "metres"), &TerrainArea::set_feather);
	ClassDB::bind_method(D_METHOD("get_feather"), &TerrainArea::get_feather);
	ClassDB::bind_method(D_METHOD("set_also_block_scatter", "enabled"), &TerrainArea::set_also_block_scatter);
	ClassDB::bind_method(D_METHOD("get_also_block_scatter"), &TerrainArea::get_also_block_scatter);
	ClassDB::bind_method(D_METHOD("set_negative", "negative"), &TerrainArea::set_negative);
	ClassDB::bind_method(D_METHOD("get_negative"), &TerrainArea::get_negative);
	ClassDB::bind_method(D_METHOD("set_edge_falloff", "metres"), &TerrainArea::set_edge_falloff);
	ClassDB::bind_method(D_METHOD("get_edge_falloff"), &TerrainArea::get_edge_falloff);
	ClassDB::bind_method(D_METHOD("set_profile", "profile"), &TerrainArea::set_profile);
	ClassDB::bind_method(D_METHOD("get_profile"), &TerrainArea::get_profile);
	ClassDB::bind_method(D_METHOD("set_baked_bounds", "bounds"), &TerrainArea::set_baked_bounds);
	ClassDB::bind_method(D_METHOD("get_baked_bounds"), &TerrainArea::get_baked_bounds);
	ClassDB::bind_method(D_METHOD("set_shape_radius", "metres"), &TerrainArea::set_shape_radius);
	ClassDB::bind_method(D_METHOD("get_shape_radius"), &TerrainArea::get_shape_radius);
	ClassDB::bind_method(D_METHOD("get_btn_reset_shape"), &TerrainArea::get_btn_reset_shape);
	ClassDB::bind_method(D_METHOD("reset_shape_to_radius"), &TerrainArea::reset_shape_to_radius);
	ClassDB::bind_method(D_METHOD("get_btn_drape"), &TerrainArea::get_btn_drape);
	ClassDB::bind_method(D_METHOD("drape_on_terrain"), &TerrainArea::drape_on_terrain);
	ClassDB::bind_method(D_METHOD("reset_to_circle", "radius", "points"), &TerrainArea::reset_to_circle, DEFVAL(8));
	ClassDB::bind_method(D_METHOD("get_polygon_xz"), &TerrainArea::get_polygon_xz);
	ClassDB::bind_method(D_METHOD("get_curve_data"), &TerrainArea::get_curve_data);
	ClassDB::bind_method(D_METHOD("set_curve_data", "data"), &TerrainArea::set_curve_data);
	ClassDB::bind_method(D_METHOD("estimate_instance_count"), &TerrainArea::estimate_instance_count);
	ClassDB::bind_method(D_METHOD("get_bounds"), &TerrainArea::get_bounds);

	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "enabled"), "set_enabled", "get_enabled");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "mode", PROPERTY_HINT_ENUM, "Scatter,Hole,Protect terrain,Sculpt"), "set_mode", "get_mode");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "negative", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "set_negative", "get_negative"); // pre-D5 scenes
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "feather", PROPERTY_HINT_RANGE, "0,100,0.1,or_greater,suffix:m"), "set_feather", "get_feather");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "also_block_scatter"), "set_also_block_scatter", "get_also_block_scatter");
	ClassDB::bind_method(D_METHOD("set_affect_all_layers", "enabled"), &TerrainArea::set_affect_all_layers);
	ClassDB::bind_method(D_METHOD("get_affect_all_layers"), &TerrainArea::get_affect_all_layers);
	ClassDB::bind_method(D_METHOD("set_affected_layers", "names"), &TerrainArea::set_affected_layers);
	ClassDB::bind_method(D_METHOD("get_affected_layers"), &TerrainArea::get_affected_layers);
	ClassDB::bind_method(D_METHOD("get_layer_choices"), &TerrainArea::get_layer_choices);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "affect_all_layers"), "set_affect_all_layers", "get_affect_all_layers");
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_STRING_ARRAY, "affected_layers"), "set_affected_layers", "get_affected_layers");
	ClassDB::bind_method(D_METHOD("set_amount", "value"), &TerrainArea::set_amount);
	ClassDB::bind_method(D_METHOD("get_amount"), &TerrainArea::get_amount);
	ClassDB::bind_method(D_METHOD("set_apply_order", "value"), &TerrainArea::set_apply_order);
	ClassDB::bind_method(D_METHOD("get_apply_order"), &TerrainArea::get_apply_order);
	ClassDB::bind_method(D_METHOD("set_clip_to_outline", "value"), &TerrainArea::set_clip_to_outline);
	ClassDB::bind_method(D_METHOD("get_clip_to_outline"), &TerrainArea::get_clip_to_outline);
	ClassDB::bind_method(D_METHOD("set_respect_protect", "value"), &TerrainArea::set_respect_protect);
	ClassDB::bind_method(D_METHOD("get_respect_protect"), &TerrainArea::get_respect_protect);
	ClassDB::bind_method(D_METHOD("set_add_regions", "value"), &TerrainArea::set_add_regions);
	ClassDB::bind_method(D_METHOD("get_add_regions"), &TerrainArea::get_add_regions);
	ClassDB::bind_method(D_METHOD("set_fill_tool", "value"), &TerrainArea::set_fill_tool);
	ClassDB::bind_method(D_METHOD("get_fill_tool"), &TerrainArea::get_fill_tool);
	ClassDB::bind_method(D_METHOD("set_fill_height", "value"), &TerrainArea::set_fill_height);
	ClassDB::bind_method(D_METHOD("get_fill_height"), &TerrainArea::get_fill_height);
	ClassDB::bind_method(D_METHOD("set_fill_strength", "value"), &TerrainArea::set_fill_strength);
	ClassDB::bind_method(D_METHOD("get_fill_strength"), &TerrainArea::get_fill_strength);
	ClassDB::bind_method(D_METHOD("set_fill_brush", "value"), &TerrainArea::set_fill_brush);
	ClassDB::bind_method(D_METHOD("get_fill_brush"), &TerrainArea::get_fill_brush);
	ClassDB::bind_method(D_METHOD("set_fill_slope_from", "value"), &TerrainArea::set_fill_slope_from);
	ClassDB::bind_method(D_METHOD("get_fill_slope_from"), &TerrainArea::get_fill_slope_from);
	ClassDB::bind_method(D_METHOD("set_fill_slope_to", "value"), &TerrainArea::set_fill_slope_to);
	ClassDB::bind_method(D_METHOD("get_fill_slope_to"), &TerrainArea::get_fill_slope_to);
	ClassDB::bind_method(D_METHOD("set_stroke_offset", "value"), &TerrainArea::set_stroke_offset);
	ClassDB::bind_method(D_METHOD("get_stroke_offset"), &TerrainArea::get_stroke_offset);
	ClassDB::bind_method(D_METHOD("set_strokes", "value"), &TerrainArea::set_strokes);
	ClassDB::bind_method(D_METHOD("get_strokes"), &TerrainArea::get_strokes);
	ClassDB::bind_method(D_METHOD("push_stroke", "bytes"), &TerrainArea::push_stroke);
	ClassDB::bind_method(D_METHOD("pop_stroke"), &TerrainArea::pop_stroke);
	ClassDB::bind_method(D_METHOD("get_stroke_count"), &TerrainArea::get_stroke_count);
	ClassDB::bind_method(D_METHOD("get_stamp_count"), &TerrainArea::get_stamp_count);
	ClassDB::bind_method(D_METHOD("add_stroke", "tool", "points", "settings"), &TerrainArea::add_stroke, DEFVAL(Dictionary()));
	ClassDB::bind_method(D_METHOD("clear_strokes"), &TerrainArea::clear_strokes);
	ClassDB::bind_method(D_METHOD("outline_from_strokes"), &TerrainArea::outline_from_strokes);
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "amount", PROPERTY_HINT_RANGE, "-2,2,0.01"), "set_amount", "get_amount");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "apply_order", PROPERTY_HINT_ENUM, "Before paths,After paths"), "set_apply_order", "get_apply_order");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "clip_to_outline"), "set_clip_to_outline", "get_clip_to_outline");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "respect_protect"), "set_respect_protect", "get_respect_protect");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "add_regions"), "set_add_regions", "get_add_regions");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "edge_falloff", PROPERTY_HINT_RANGE, "0,100,0.1,or_greater,suffix:m"), "set_edge_falloff", "get_edge_falloff");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "profile", PROPERTY_HINT_RESOURCE_TYPE, "ScatterProfile"), "set_profile", "get_profile");
	ClassDB::bind_method(D_METHOD("set_scatter_node", "path"), &TerrainArea::set_scatter_node);
	ClassDB::bind_method(D_METHOD("get_scatter_node"), &TerrainArea::get_scatter_node);
	ADD_PROPERTY(PropertyInfo(Variant::NODE_PATH, "scatter_node", PROPERTY_HINT_NODE_PATH_VALID_TYPES, "TerrainScatter"), "set_scatter_node", "get_scatter_node");
	ADD_GROUP("Fill", "");
	ADD_PROPERTY(PropertyInfo(Variant::INT, "fill_tool", PROPERTY_HINT_ENUM, "None,Raise,Height,Smooth,Slope"), "set_fill_tool", "get_fill_tool");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "fill_height", PROPERTY_HINT_RANGE, "-500,500,0.01,or_greater,or_less,suffix:m"), "set_fill_height", "get_fill_height");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "fill_strength", PROPERTY_HINT_RANGE, "0,1,0.01"), "set_fill_strength", "get_fill_strength");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "fill_brush", PROPERTY_HINT_ENUM_SUGGESTION, "circle0.exr,circle1.exr,hill1.exr,hill2.exr,mountain1.exr,mountain2.exr,mountain3.exr,peak1.exr,ring1.exr,square1.exr,stones.exr,terrain1.exr"), "set_fill_brush", "get_fill_brush");
	ADD_PROPERTY(PropertyInfo(Variant::VECTOR3, "fill_slope_from"), "set_fill_slope_from", "get_fill_slope_from");
	ADD_PROPERTY(PropertyInfo(Variant::VECTOR3, "fill_slope_to"), "set_fill_slope_to", "get_fill_slope_to");
	ADD_GROUP("Shape", "");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "curve", PROPERTY_HINT_RESOURCE_TYPE, "Curve3D"), "set_curve", "get_curve"); // same name as Path3D's, so older scenes load
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "surface_offset", PROPERTY_HINT_RANGE, "0,10,0.05,or_greater,suffix:m"), "set_surface_offset", "get_surface_offset");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "shape_radius", PROPERTY_HINT_RANGE, "0.5,500,0.5,or_greater,suffix:m"), "set_shape_radius", "get_shape_radius");
	ADD_PROPERTY(PropertyInfo(Variant::CALLABLE, "reset_shape_now", PROPERTY_HINT_TOOL_BUTTON, "Reset to circle,Reload", PROPERTY_USAGE_EDITOR), "", "get_btn_reset_shape");
	ADD_PROPERTY(PropertyInfo(Variant::CALLABLE, "drape_now", PROPERTY_HINT_TOOL_BUTTON, "Drape on terrain,Terrain", PROPERTY_USAGE_EDITOR), "", "get_btn_drape");
	ADD_PROPERTY(PropertyInfo(Variant::VECTOR2, "stroke_offset", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_stroke_offset", "get_stroke_offset");
	ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "strokes", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_strokes", "get_strokes");
	ADD_PROPERTY(PropertyInfo(Variant::AABB, "baked_bounds", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_baked_bounds", "get_baked_bounds");

	ADD_SIGNAL(MethodInfo("volume_changed"));
}
