#pragma once

#include <godot_cpp/classes/h_box_container.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/string.hpp>

using namespace godot;

class ScatterLayer;

// D8: variants from one scene. Every direct child of ScatterLayer.variant_source's root that holds a mesh becomes
// its own Terrain3D mesh asset (children named "_..." are skipped). Editor only.
//
// Each variant is saved as <source folder>/<source name>_variants/<child>.scn. Terrain3D only reads the Mesh of each
// MeshInstance3D and treats several of them as LOD levels, so the importer bakes every variant first: all meshes of
// the child are merged into one mesh in the child's own space (its position in the source scene is dropped, its
// rotation and scale kept). Children of the variant named "...LOD<digit>" become that variant's LOD levels.
// Collision shapes of the child are copied along (as a StaticBody3D "_collision"), so ScatterCollisionShape's
// "From scene" picks them up per variant.
//
// Reimport updates variants in place (matched by file name, so their mesh ids stay), adds new ones and reports the
// variants whose child is gone; those are only removed (instances cleared) when p_remove_missing is true.

// The folder the variants of a source scene are written to ("res://rocks.tscn" -> "res://rocks_variants").
String scatter_variant_folder(const String &p_source_path);

// What an import would do, without changing anything: { error, found, add, update, missing (PackedInt32Array),
// names (PackedStringArray of variant names) }.
Dictionary scatter_plan_variants(ScatterLayer *p_layer, Object *p_assets);

// Runs the import: { error, added, updated, removed, kept_missing, ids (PackedInt32Array) }.
Dictionary scatter_import_variants(ScatterLayer *p_layer, Object *p_assets, bool p_remove_missing);

// Inspector button "Import variants" (+ a one-line summary), shown under ScatterLayer.variant_source.
class ScatterVariantImport : public HBoxContainer {
	GDCLASS(ScatterVariantImport, HBoxContainer);

private:
	uint64_t layer_id = 0;
	Button *button = nullptr;
	Label *info = nullptr;
	float timer = 0.f;
	void on_pressed();
	void refresh();

protected:
	static void _bind_methods() {}
	void _notification(int p_what);

public:
	void setup(ScatterLayer *p_layer);
	ScatterVariantImport();
};
