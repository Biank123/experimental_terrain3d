#pragma once

#include <memory>
#include <vector>

#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>

#include "core/terrain_sculpt.h"

// E1: Terrain3D's brush images (addons/terrain_3d/brushes/*.exr, a folder Godot does not import) and those of the folder
// in the editor setting terrain3d_scatter/sculpt/extra_brush_folder. Loaded once, on first use. Strokes store file names.
class SculptBrushes {
public:
	static constexpr const char *BRUSH_DIR = "res://addons/terrain_3d/brushes";
	static constexpr const char *EXTRA_SETTING = "terrain3d_scatter/sculpt/extra_brush_folder";
	static constexpr const char *DEFAULT_BRUSH = "circle0.exr";
	// Never null: a missing brush becomes circle0, and without that a round brush. Main thread only.
	static std::shared_ptr<const sc::Brush> get(const godot::String &p_name);
	static bool exists(const godot::String &p_name);
	static godot::String path_of(const godot::String &p_name); // "" = not found; Terrain3D's folder first
	static godot::PackedStringArray list(); // file names, sorted, Terrain3D's first
	static godot::String extra_folder();
	static void clear(); // reload from disk next time
};
