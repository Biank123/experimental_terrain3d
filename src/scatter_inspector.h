#pragma once

#include <vector>

#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/editor_inspector_plugin.hpp>
#include <godot_cpp/classes/editor_property.hpp>
#include <godot_cpp/classes/h_flow_container.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/line_edit.hpp>
#include <godot_cpp/classes/v_box_container.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/string.hpp>

using namespace godot;

class ScatterLayer;
class ScatterAvoidRule;

// B5b: friendlier inspector for ScatterLayer and ScatterAvoidRule (editor only, registered by ScatterEditorPlugin).
//   - mesh_ids, allowed_textures and forbidden_textures become clickable thumbnail grids of the Terrain3D assets
//     (several selected = several variants). The IDs can still be typed in a text field under the grid.
//   - warnings appear right above the field that causes them, and refresh by themselves while you edit.

// One warning shown in the inspector. `key` is the property it belongs to ("" = the whole layer or rule).
struct ScatterWarning {
	String key;
	String text;
};
// Warnings for a layer. p_assets is the Terrain3DAssets object (null when no terrain was found: ID checks are skipped).
std::vector<ScatterWarning> scatter_layer_warnings(const ScatterLayer *p_layer, Object *p_assets);
// Warnings for one avoid rule (all with key "").
std::vector<ScatterWarning> scatter_rule_warnings(const ScatterAvoidRule *p_rule);
// The Terrain3DAssets of the terrain the editor is working on: the selected TerrainScatter's terrain, otherwise the
// first Terrain3D in the edited scene. Null if there is none.
Object *scatter_find_terrain_assets();

class ScatterAssetPicker : public EditorProperty {
	GDCLASS(ScatterAssetPicker, EditorProperty);

public:
	enum Kind { KIND_MESH = 0, KIND_TEXTURE = 1 };

private:
	int kind = KIND_MESH;
	VBoxContainer *box = nullptr;
	Label *info = nullptr;
	HFlowContainer *flow = nullptr;
	LineEdit *ids_edit = nullptr;
	std::vector<Button *> buttons; // index = asset id
	String asset_signature; // rebuild the grid only when the asset list changes
	float poll_timer = 0.f;

	PackedInt32Array current_value();
	void apply(const PackedInt32Array &p_value);
	void refresh(bool p_force_rebuild);
	void rebuild_buttons(Object *p_assets, int p_count);
	void on_toggled(bool p_pressed, int p_id);
	void on_ids_submitted(const String &p_text);
	void on_ids_focus_exited();

protected:
	static void _bind_methods() {}
	void _notification(int p_what);

public:
	void set_kind(int p_kind);
	void _update_property() override;

	ScatterAssetPicker();
};

// A warning label that keeps itself up to date (polls a few times a second while visible in the inspector), so it
// follows slider drags without rebuilding the inspector.
class ScatterInlineWarning : public Label {
	GDCLASS(ScatterInlineWarning, Label);

private:
	uint64_t object_id = 0;
	String key;
	float timer = 0.f;
	void recompute();

protected:
	static void _bind_methods() {}
	void _notification(int p_what);

public:
	void setup(Object *p_object, const String &p_key);
	ScatterInlineWarning();
};

class ScatterInspectorPlugin : public EditorInspectorPlugin {
	GDCLASS(ScatterInspectorPlugin, EditorInspectorPlugin);

protected:
	static void _bind_methods() {}

public:
	bool _can_handle(Object *p_object) const override;
	void _parse_begin(Object *p_object) override;
	bool _parse_property(Object *p_object, Variant::Type p_type, const String &p_name, PropertyHint p_hint_type, const String &p_hint_string, BitField<PropertyUsageFlags> p_usage_flags, bool p_wide) override;
};
