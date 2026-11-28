#include "scatter_inspector.h"

#include <algorithm>
#include <set>

#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/theme.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "scatter_editor_plugin.h"
#include "scatter_resources.h"
#include "terrain_scatter.h"

using namespace godot;

static constexpr int T3D_MAX_TEXTURES = 32; // Terrain3D's control map stores texture ids 0..31

// ------------------------------------------------------------------ helpers
Object *scatter_find_terrain_assets() {
	Object *terrain = nullptr;
	if (ScatterEditorPlugin *pl = ScatterEditorPlugin::get_singleton()) {
		if (TerrainScatter *ts = pl->get_target()) terrain = ts->get_terrain_object();
	}
	if (!terrain) {
		EditorInterface *ei = EditorInterface::get_singleton();
		Node *root = ei ? ei->get_edited_scene_root() : nullptr;
		if (root) {
			if (root->is_class("Terrain3D")) terrain = root;
			else {
				TypedArray<Node> found = root->find_children("*", "Terrain3D", true, false);
				if (!found.is_empty()) terrain = (Object *)found[0];
			}
		}
	}
	if (!terrain || !terrain->has_method("get_assets")) return nullptr;
	Variant av = terrain->call("get_assets");
	return (Object *)av;
}

static int asset_count(Object *p_assets, int p_kind) {
	if (!p_assets) return -1;
	const char *m = p_kind == ScatterAssetPicker::KIND_MESH ? "get_mesh_count" : "get_texture_count";
	if (!p_assets->has_method(m)) return -1;
	return (int)(int64_t)p_assets->call(m);
}

static Ref<Resource> asset_at(Object *p_assets, int p_kind, int p_id) {
	if (!p_assets) return Ref<Resource>();
	return p_assets->call(p_kind == ScatterAssetPicker::KIND_MESH ? "get_mesh_asset" : "get_texture_asset", p_id);
}

static String asset_name(const Ref<Resource> &p_asset, int p_kind, int p_id) {
	String n;
	if (p_asset.is_valid() && p_asset->has_method("get_name")) n = p_asset->call("get_name");
	if (n.is_empty()) n = String(p_kind == ScatterAssetPicker::KIND_MESH ? "Mesh " : "Texture ") + String::num_int64(p_id);
	return n;
}

static Ref<Texture2D> asset_icon(const Ref<Resource> &p_asset, int p_kind) {
	if (p_asset.is_null()) return Ref<Texture2D>();
	Ref<Texture2D> t;
	if (p_asset->has_method("get_thumbnail")) t = p_asset->call("get_thumbnail");
	if (t.is_null() && p_kind == ScatterAssetPicker::KIND_TEXTURE && p_asset->has_method("get_albedo_texture")) t = p_asset->call("get_albedo_texture");
	return t;
}

static String id_list(const std::vector<int> &p_ids) {
	String s;
	for (size_t i = 0; i < p_ids.size(); i++) s += (i ? ", " : "") + String::num_int64(p_ids[i]);
	return s;
}

static const ScatterProfile *owner_profile(const ScatterLayer *p_layer) {
	if (!p_layer || p_layer->owner_profile_id == 0) return nullptr;
	return Object::cast_to<ScatterProfile>(UtilityFunctions::instance_from_id(p_layer->owner_profile_id));
}

// ------------------------------------------------------------------ warnings
static String rule_problem(const ScatterLayer *p_layer, const ScatterAvoidRule *p_rule) {
	const String name = p_rule->get_layer_name();
	if (name.is_empty()) return "An avoid rule has no layer_name, so it does nothing.";
	const ScatterProfile *prof = owner_profile(p_layer);
	if (!prof) return String();
	const ScatterLayer *target = nullptr;
	Array ls = prof->get_layers();
	for (int i = 0; i < ls.size(); i++) {
		Ref<ScatterLayer> l = ls[i];
		if (l.is_valid() && l.ptr() != p_layer && l->get_layer_name() == name) {
			target = l.ptr();
			break;
		}
	}
	if (!target) return String("Avoids '") + name + "', but this profile has no other layer with that name, so the rule does nothing.";
	if (!target->get_enabled()) return String("Avoids '") + name + "', which is disabled, so the rule does nothing right now.";
	if (!prof->get_avoidable_names(p_layer).has(name)) {
		return String("Avoids '") + name + "', which is placed after this layer, so the rule is ignored. Rules only work against layers placed first: give '" + name + "' a higher priority.";
	}
	return String();
}

std::vector<ScatterWarning> scatter_layer_warnings(const ScatterLayer *p_layer, Object *p_assets) {
	std::vector<ScatterWarning> w;
	if (!p_layer) return w;
	const ScatterProfile *prof = owner_profile(p_layer);

	if (prof && prof->has_solo() && p_layer->get_enabled() && !p_layer->get_solo()) {
		w.push_back({ "", "Another layer is soloed, so this layer is hidden in the editor (its instances are cleared until solo is off)." });
	}

	// meshes
	const PackedInt32Array ids = p_layer->get_mesh_ids();
	if (ids.is_empty()) {
		w.push_back({ "mesh_ids", "No mesh selected, so this layer places nothing. Pick one or more meshes below." });
	} else {
		const int count = asset_count(p_assets, ScatterAssetPicker::KIND_MESH);
		std::vector<int> missing;
		for (int i = 0; i < ids.size(); i++) {
			if (ids[i] < 0 || (count >= 0 && ids[i] >= count)) missing.push_back(ids[i]);
		}
		if (!missing.empty()) {
			w.push_back({ "mesh_ids", String(missing.size() > 1 ? "Meshes " : "Mesh ") + id_list(missing) + (missing.size() > 1 ? " do" : " does") +
					" not exist in Terrain3D's assets" + (count >= 0 ? String(" (it has ") + String::num_int64(count) + " mesh" + (count == 1 ? "" : "es") + ")" : String()) + "." });
		}
	}

	// ranges
	if (p_layer->get_scale_max() < p_layer->get_scale_min()) {
		w.push_back({ "scale_max", "scale_max is smaller than scale_min. Scales still vary between the two, but footprints for overlap rules use scale_max and come out too small." });
	}
	if (p_layer->get_slope_max_degrees() < p_layer->get_slope_min_degrees()) {
		w.push_back({ "slope_max_degrees", "slope_max_degrees is below slope_min_degrees, so no ground matches and nothing is placed." });
	}
	if (p_layer->get_height_max() < p_layer->get_height_min()) {
		w.push_back({ "height_max", "height_max is below height_min, so no ground matches and nothing is placed." });
	}

	// textures
	const int tex_count = asset_count(p_assets, ScatterAssetPicker::KIND_TEXTURE);
	auto check_tex = [&](const PackedInt32Array &p_ids, const char *p_key) {
		std::vector<int> missing;
		for (int i = 0; i < p_ids.size(); i++) {
			const int id = p_ids[i];
			if (id < 0 || id >= T3D_MAX_TEXTURES || (tex_count >= 0 && id >= tex_count)) missing.push_back(id);
		}
		if (!missing.empty()) {
			w.push_back({ p_key, String(missing.size() > 1 ? "Textures " : "Texture ") + id_list(missing) + (missing.size() > 1 ? " do" : " does") + " not exist in Terrain3D's assets." });
		}
	};
	const PackedInt32Array allowed = p_layer->get_allowed_textures(), forbidden = p_layer->get_forbidden_textures();
	check_tex(allowed, "allowed_textures");
	check_tex(forbidden, "forbidden_textures");
	std::vector<int> both;
	for (int i = 0; i < allowed.size(); i++) {
		if (forbidden.has(allowed[i])) both.push_back(allowed[i]);
	}
	if (!both.empty()) {
		w.push_back({ "forbidden_textures", String(both.size() > 1 ? "Textures " : "Texture ") + id_list(both) + " are in both lists. Forbidden wins, so nothing is placed on " + (both.size() > 1 ? "them." : "it.") });
	}

	// noise
	if (p_layer->get_noise_enabled() && p_layer->get_noise_threshold() - p_layer->get_noise_softness() >= 1.f) {
		w.push_back({ "noise_threshold", "noise_threshold is so high that the noise mask hides the whole layer." });
	}

	// overlap rules
	Array av = p_layer->get_avoid();
	for (int i = 0; i < av.size(); i++) {
		Ref<ScatterAvoidRule> r = av[i];
		if (r.is_null()) continue;
		const String p = rule_problem(p_layer, r.ptr());
		if (!p.is_empty()) w.push_back({ "avoid", p });
	}
	return w;
}

std::vector<ScatterWarning> scatter_rule_warnings(const ScatterAvoidRule *p_rule) {
	std::vector<ScatterWarning> w;
	if (!p_rule || p_rule->owner_layer_id == 0) return w;
	const ScatterLayer *layer = Object::cast_to<ScatterLayer>(UtilityFunctions::instance_from_id(p_rule->owner_layer_id));
	if (!layer) return w;
	const String p = rule_problem(layer, p_rule);
	if (!p.is_empty()) w.push_back({ "", p });
	return w;
}

// ------------------------------------------------------------------ inline warning
ScatterInlineWarning::ScatterInlineWarning() {
	set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
	add_theme_color_override("font_color", Color(1.f, 0.68f, 0.3f));
	set_custom_minimum_size(Vector2(50, 0));
	hide();
}

void ScatterInlineWarning::setup(Object *p_object, const String &p_key) {
	object_id = p_object ? p_object->get_instance_id() : 0;
	key = p_key;
	recompute();
}

void ScatterInlineWarning::recompute() {
	Object *o = object_id ? UtilityFunctions::instance_from_id((int64_t)object_id) : nullptr;
	std::vector<ScatterWarning> all;
	if (ScatterLayer *l = Object::cast_to<ScatterLayer>(o)) all = scatter_layer_warnings(l, scatter_find_terrain_assets());
	else if (ScatterAvoidRule *r = Object::cast_to<ScatterAvoidRule>(o)) all = scatter_rule_warnings(r);
	String text;
	for (const ScatterWarning &w : all) {
		if (w.key != key) continue;
		if (!text.is_empty()) text += "\n";
		text += String("Warning: ") + w.text;
	}
	if (text != get_text()) set_text(text);
	set_visible(!text.is_empty());
}

void ScatterInlineWarning::_notification(int p_what) {
	if (p_what == NOTIFICATION_READY) set_process(true);
	if (p_what == NOTIFICATION_PROCESS) {
		timer -= (float)get_process_delta_time();
		if (timer > 0.f) return;
		timer = 0.3f;
		recompute();
	}
}

// ------------------------------------------------------------------ asset picker
ScatterAssetPicker::ScatterAssetPicker() {
	box = memnew(VBoxContainer);
	info = memnew(Label);
	info->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
	info->set_custom_minimum_size(Vector2(50, 0));
	info->add_theme_color_override("font_color", Color(0.75f, 0.75f, 0.75f));
	box->add_child(info);
	flow = memnew(HFlowContainer);
	box->add_child(flow);
	ids_edit = memnew(LineEdit);
	ids_edit->set_placeholder("IDs, e.g. 0, 3");
	ids_edit->set_tooltip_text("The selected IDs. You can also type them here (comma separated) and press Enter.");
	ids_edit->connect("text_submitted", callable_mp(this, &ScatterAssetPicker::on_ids_submitted));
	ids_edit->connect("focus_exited", callable_mp(this, &ScatterAssetPicker::on_ids_focus_exited));
	box->add_child(ids_edit);
	add_child(box);
	set_bottom_editor(box);
	add_focusable(ids_edit);
}

void ScatterAssetPicker::set_kind(int p_kind) {
	kind = p_kind;
}

PackedInt32Array ScatterAssetPicker::current_value() {
	Object *o = get_edited_object();
	if (!o) return PackedInt32Array();
	return o->get(get_edited_property());
}

void ScatterAssetPicker::apply(const PackedInt32Array &p_value) {
	emit_changed(get_edited_property(), p_value);
}

void ScatterAssetPicker::rebuild_buttons(Object *p_assets, int p_count) {
	for (Button *b : buttons) b->queue_free();
	buttons.clear();
	const bool mesh = kind == KIND_MESH;
	for (int id = 0; id < p_count; id++) {
		const Ref<Resource> a = asset_at(p_assets, kind, id);
		const String name = asset_name(a, kind, id);
		Button *b = memnew(Button);
		b->set_toggle_mode(true);
		b->set_text(String::num_int64(id) + " " + name);
		b->set_tooltip_text(String(mesh ? "Mesh " : "Texture ") + String::num_int64(id) + ": " + name + "\nClick to add or remove it.");
		b->set_clip_text(true);
		b->set_text_overrun_behavior(TextServer::OVERRUN_TRIM_ELLIPSIS);
		const Ref<Texture2D> icon = asset_icon(a, kind);
		if (icon.is_valid()) {
			b->set_button_icon(icon);
			b->set_expand_icon(true);
			b->set_icon_alignment(HORIZONTAL_ALIGNMENT_CENTER);
			b->set_vertical_icon_alignment(VERTICAL_ALIGNMENT_TOP);
			b->set_custom_minimum_size(Vector2(84, 96));
		} else {
			b->set_custom_minimum_size(Vector2(84, 0));
		}
		b->connect("toggled", callable_mp(this, &ScatterAssetPicker::on_toggled).bind(id));
		flow->add_child(b);
		buttons.push_back(b);
	}
}

void ScatterAssetPicker::refresh(bool p_force_rebuild) {
	Object *assets = scatter_find_terrain_assets();
	const int count = std::max(0, asset_count(assets, kind));
	String sig = String::num_int64(assets ? (int64_t)assets->get_instance_id() : 0) + ":" + String::num_int64(count);
	for (int id = 0; id < count; id++) {
		const Ref<Resource> a = asset_at(assets, kind, id);
		sig += String("|") + asset_name(a, kind, id) + (asset_icon(a, kind).is_valid() ? "*" : "");
	}
	if (p_force_rebuild || sig != asset_signature) {
		asset_signature = sig;
		rebuild_buttons(assets, count);
	}

	const PackedInt32Array value = current_value();
	for (int id = 0; id < (int)buttons.size(); id++) buttons[id]->set_pressed_no_signal(value.has(id));

	const bool mesh = kind == KIND_MESH;
	if (!assets) {
		info->set_text(String("Terrain3D not found. Select the TerrainScatter node (or open a scene with a Terrain3D) to pick from its ") + (mesh ? "meshes" : "textures") + ", or type IDs below.");
	} else if (count == 0) {
		info->set_text(mesh ? "Terrain3D has no meshes yet. Add them in the Terrain3D asset dock, then pick them here." : "Terrain3D has no textures yet. Add them in the Terrain3D asset dock, then pick them here.");
	} else if (value.is_empty()) {
		info->set_text(mesh ? "Click the meshes this layer places (several = random variants)." : "Click textures to select them. None selected = no texture limit.");
	} else {
		info->set_text(String());
	}
	info->set_visible(!info->get_text().is_empty());

	if (!ids_edit->has_focus()) {
		String t;
		for (int i = 0; i < value.size(); i++) t += (i ? ", " : "") + String::num_int64(value[i]);
		ids_edit->set_text(t);
	}
}

void ScatterAssetPicker::_update_property() {
	refresh(false);
}

void ScatterAssetPicker::_notification(int p_what) {
	if (p_what == NOTIFICATION_READY) set_process(true);
	if (p_what == NOTIFICATION_PROCESS) {
		// picks up meshes/textures added in the Terrain3D dock and thumbnails generated after the inspector opened
		poll_timer -= (float)get_process_delta_time();
		if (poll_timer > 0.f) return;
		poll_timer = 1.f;
		refresh(false);
	}
}

void ScatterAssetPicker::on_toggled(bool p_pressed, int p_id) {
	PackedInt32Array v = current_value();
	if (p_pressed) {
		if (!v.has(p_id)) v.push_back(p_id);
	} else {
		PackedInt32Array out;
		for (int i = 0; i < v.size(); i++) {
			if (v[i] != p_id) out.push_back(v[i]);
		}
		v = out;
	}
	apply(v);
}

void ScatterAssetPicker::on_ids_submitted(const String &p_text) {
	PackedInt32Array v;
	const PackedStringArray parts = p_text.replace(" ", ",").split(",", false);
	for (int i = 0; i < parts.size(); i++) {
		const String s = parts[i].strip_edges();
		if (!s.is_valid_int()) continue;
		const int id = (int)s.to_int();
		if (!v.has(id)) v.push_back(id);
	}
	if (v != current_value()) apply(v);
	refresh(false);
}

void ScatterAssetPicker::on_ids_focus_exited() {
	on_ids_submitted(ids_edit->get_text());
}

// ------------------------------------------------------------------ inspector plugin
bool ScatterInspectorPlugin::_can_handle(Object *p_object) const {
	return Object::cast_to<ScatterLayer>(p_object) || Object::cast_to<ScatterAvoidRule>(p_object);
}

void ScatterInspectorPlugin::_parse_begin(Object *p_object) {
	ScatterInlineWarning *w = memnew(ScatterInlineWarning);
	w->setup(p_object, ""); // warnings about the layer or rule as a whole
	add_custom_control(w);
}

bool ScatterInspectorPlugin::_parse_property(Object *p_object, Variant::Type p_type, const String &p_name, PropertyHint p_hint_type, const String &p_hint_string, BitField<PropertyUsageFlags> p_usage_flags, bool p_wide) {
	if (!Object::cast_to<ScatterLayer>(p_object)) return false;
	static const char *warned[] = { "mesh_ids", "scale_max", "slope_max_degrees", "height_max", "allowed_textures", "forbidden_textures", "noise_threshold", "avoid" };
	for (const char *k : warned) {
		if (p_name == k) {
			ScatterInlineWarning *w = memnew(ScatterInlineWarning);
			w->setup(p_object, p_name);
			add_custom_control(w); // shown right above the field
			break;
		}
	}
	if (p_type == Variant::PACKED_INT32_ARRAY && (p_name == "mesh_ids" || p_name == "allowed_textures" || p_name == "forbidden_textures")) {
		ScatterAssetPicker *picker = memnew(ScatterAssetPicker);
		picker->set_kind(p_name == "mesh_ids" ? ScatterAssetPicker::KIND_MESH : ScatterAssetPicker::KIND_TEXTURE);
		add_property_editor(p_name, picker);
		return true;
	}
	return false;
}
