#pragma once

#include <godot_cpp/classes/button.hpp>
#include <godot_cpp/classes/h_box_container.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/rid.hpp>

using namespace godot;

class ScatterLayer;

// W1 wind materials. For every mesh of a layer: copies of its materials with scatter_wind.gdshaderinc added (a
// StandardMaterial3D becomes the ShaderMaterial Godot itself generates for it, same look, plus the wind call), saved
// next to the mesh's scene as <scene folder>/<scene name>_wind/ (the materials as .tres, and <asset name>.scn using
// them). The Terrain3D mesh asset is pointed at that scene with its LOD distances, shadows and offsets kept; its own
// scene is kept in the asset's metadata, so scatter_remove_wind() puts it back. Generated LODs and wind work together
// in either order. Editor tool (the materials' shader code comes from the renderer).
//
// Making is asynchronous: Godot hands out a StandardMaterial3D's shader only through a deferred call, so the result is
// reported (Output and a toast) one frame later. A material already using scatter_wind (your own shader) is kept as it is.
void scatter_make_wind(ScatterLayer *p_layer, Object *p_assets);
// { error, restored (int) }
Dictionary scatter_remove_wind(ScatterLayer *p_layer, Object *p_assets);
// How many of the layer's meshes use generated wind materials, and how many meshes it has.
void scatter_wind_status(ScatterLayer *p_layer, Object *p_assets, int &r_ready, int &r_total);
// The asset's scene under its wind materials (its scene_file when it has none).
Ref<PackedScene> scatter_wind_base_scene(const Ref<Resource> &p_asset);
bool scatter_wind_has(const Ref<Resource> &p_asset);
// After another tool (Generate / Remove LODs) set the asset's scene: puts the wind materials made before on the new
// scene (same source materials). Returns how many surfaces had a material without a wind version (0 = all done).
int scatter_wind_rebase(const Ref<Resource> &p_asset);

// The wind table: the global shader parameter scatter_wind_table (a small float texture) that wind shaders read the
// wind from. An instance carries only its rows (area slot, layer slot; see sc::pack_wind_slots), so changing a wind
// setting writes one texel instead of re-scattering. Row 0: each area slot's two texels (blow direction x, z,
// strength, speed) and (gust strength, gust size); area slot 0 is the default wind of layers outside any area.
// Row 1: each layer slot's (amount, flutter). Created at start-up (scene level), removed at shutdown.
void scatter_wind_table_init();
void scatter_wind_table_finish();
void scatter_wind_set_area(int p_slot, float p_from_deg, float p_strength, float p_speed, float p_gust, float p_gust_size);
void scatter_wind_set_layer(int p_slot, float p_amount, float p_flutter);
enum ScatterWindKind { SCATTER_WIND_AREA = 0, SCATTER_WIND_LAYER = 1 };
// Claims a slot for p_owner (an object's instance id): p_slot when free, dead or already p_owner's. Otherwise, with
// p_may_move, the lowest free slot; without, -1. Also -1 when every slot is taken.
int scatter_wind_claim(int p_kind, int p_slot, uint64_t p_owner, bool p_may_move);
void scatter_wind_release(int p_kind, int p_slot, uint64_t p_owner);

// Receives the shader of each StandardMaterial3D through Material.inspect_native_shader_code() (its group call).
class ScatterWindCatcher : public Node {
	GDCLASS(ScatterWindCatcher, Node);

protected:
	static void _bind_methods();

public:
	Array rids;
	void _inspect_shader(const RID &p_shader) { rids.push_back(p_shader); }
};

// Inspector row "Make wind materials" / "Remove" + a one-line status, at the top of ScatterLayer's Wind group.
class ScatterWindTools : public HBoxContainer {
	GDCLASS(ScatterWindTools, HBoxContainer);

private:
	uint64_t layer_id = 0;
	Button *make = nullptr;
	Button *remove = nullptr;
	Label *info = nullptr;
	float timer = 0.f;
	void refresh();
	void on_make();
	void on_remove();

protected:
	static void _bind_methods() {}
	void _notification(int p_what);

public:
	void setup(ScatterLayer *p_layer);
	ScatterWindTools();
};
