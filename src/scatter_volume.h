#pragma once

#include <godot_cpp/classes/curve3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/packed_vector2_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/string.hpp>

#include "scatter_resources.h"

using namespace godot;

class TerrainScatter;

// Scene-tree groups used so a volume works anywhere in the scene, not only as a child of the TerrainScatter node.
namespace sc_groups {
inline constexpr const char *volumes = "terrain3d_scatter_volumes";
inline constexpr const char *nodes = "terrain3d_scatter_nodes";
} // namespace sc_groups

// A closed spline that limits where scattering happens, edited with the plugin's viewport editor (B2).
// Child of a TerrainScatter node. Positive volumes scatter inside the shape; negative volumes cut holes.
// D1: a plain Node3D with its own `curve` (it used to be a Path3D). Godot's Path3D editor drew a second, thin line that did
// not follow the node and fought the plugin's editor; scenes saved before keep working because `curve` is unchanged.
class ScatterVolume : public Node3D {
	GDCLASS(ScatterVolume, Node3D);

private:
	Ref<Curve3D> curve;
	float surface_offset = 0.5f; // D1: points and outline sit this far above the terrain
	bool tilt_warned = false;
	bool enabled = true;
	int mode = 0; // D5: 0 Scatter, 1 Hole, 2 Protect terrain
	float feather = 4.f; // D5: protect fades out over this many metres inside the edge
	bool also_block_scatter = false; // D5: a protect area that is also a hole
	float edge_falloff = 3.f;
	Ref<ScatterProfile> profile; // null = use the parent TerrainScatter's profile
	NodePath scatter_node; // D7: the TerrainScatter this volume belongs to (empty = nearest TerrainScatter ancestor)
	AABB baked_bounds; // last scattered footprint, so moving/shrinking the volume clears what it left behind
	float shape_radius = 10.f; // used by reset_to_circle / the reset button
	String last_warning_key; // so the editor warning icon is only refreshed when the warnings actually change
	bool suppress_notify = false; // set while we move curve points ourselves (draping) so nothing re-scatters

	void on_curve_changed();

protected:
	void notify_changed();
	bool path_node = false; // D3: set by ScatterPath (an open centre line, not an area)
	int min_points() const { return path_node ? 2 : 3; }
	static void _bind_methods();
	void _notification(int p_what);
	void _validate_property(PropertyInfo &p_property) const;

public:
	void set_enabled(bool v) { enabled = v; update_gizmos(); notify_changed(); }
	bool get_enabled() const { return enabled; }
	// D5: what the shape does. Scatter (inside), Hole (no scattering inside), Protect terrain (no terrain changes inside).
	void set_mode(int v);
	int get_mode() const { return mode; }
	// Before D5 a hole was `negative = true`. Kept so old scenes load (as Hole); no longer saved.
	void set_negative(bool v) { set_mode(v ? 1 : (mode == 1 ? 0 : mode)); }
	bool get_negative() const { return mode == 1; }
	bool is_scatter() const { return mode == 0 && !path_node; }
	bool is_hole() const { return !path_node && (mode == 1 || (mode == 2 && also_block_scatter)); }
	bool is_protect() const { return mode == 2 && !path_node; }
	// D3: a ScatterPath (open centre line) rather than an area
	bool is_path() const { return path_node; }
	// D3: extra metres around the curve that its footprint covers (a path's width and shoulders)
	virtual float get_bounds_margin() const { return 0.f; }
	// D3: whether the points follow the terrain (a path with "follow curve" heights keeps its own Y)
	virtual bool auto_drape() const { return true; }
	// P2: called by reset_to_circle after the new points are in, before draping (a path makes them smooth)
	virtual void on_shape_reset() {}
	void set_feather(float v) { feather = v < 0.f ? 0.f : v; notify_changed(); }
	float get_feather() const { return feather; }
	void set_also_block_scatter(bool v) { also_block_scatter = v; update_gizmos(); notify_changed(); }
	bool get_also_block_scatter() const { return also_block_scatter; }
	void set_edge_falloff(float v) { edge_falloff = v < 0.f ? 0.f : v; notify_changed(); }
	float get_edge_falloff() const { return edge_falloff; }
	void set_profile(const Ref<ScatterProfile> &p) { profile = p; notify_changed(); }
	void set_scatter_node(const NodePath &p) { scatter_node = p; notify_changed(); update_configuration_warnings(); }
	NodePath get_scatter_node() const { return scatter_node; }
	Ref<ScatterProfile> get_profile() const { return profile; }
	void set_curve(const Ref<Curve3D> &p_curve);
	Ref<Curve3D> get_curve() const { return curve; }
	void set_surface_offset(float v);
	float get_surface_offset() const { return surface_offset; }
	// D1: world height of the draped outline at (x, z): terrain height + surface_offset, or p_fallback when unknown.
	float draped_height(float p_x, float p_z, float p_fallback) const;
	// D1: the outline in world space, sampled about every p_spacing metres and draped on the terrain (closed, no repeat).
	PackedVector3Array get_draped_outline(float p_spacing = 1.f, int p_max_points = 1500) const;
	void set_shape_radius(float v) { shape_radius = v < 0.5f ? 0.5f : v; }
	float get_shape_radius() const { return shape_radius; }
	// Inspector buttons: tool-button properties (a Callable the inspector calls). Not bool "tick to run" properties: those
	// run inside the inspector's own "Set property" undo action, so an action that makes its own undo step nests in it
	// (UndoRedo errors), and redo runs the action again.
	void reset_shape_to_radius() { reset_to_circle(shape_radius); }
	Callable get_btn_reset_shape() const { return Callable(const_cast<ScatterVolume *>(this), "reset_shape_to_radius"); }
	Callable get_btn_drape() const { return Callable(const_cast<ScatterVolume *>(this), "drape_on_terrain"); }
	void reset_to_circle(float p_radius, int p_points = 8);
	// A5: moves every curve point onto the terrain surface (plus a small lift). Returns false if any point could not be placed.
	bool drape_on_terrain();
	// B2: the curve's points as [positions, in handles, out handles] (local space). The outline editor stores these
	// before and after every edit for undo/redo. set_curve_data re-scatters once, not once per point.
	// D3: virtual so a ScatterPath adds its per-point widths (a 4th entry), kept in step with the points for undo.
	virtual Array get_curve_data() const;
	virtual void set_curve_data(const Array &p_data);
	// B2: rough number of instances this volume will hold (area times the summed density of the enabled layers of its
	// profile, or of the TerrainScatter's profile). Ignores filters and overlap rules. 0 for negative or disabled volumes.
	double estimate_instance_count() const;
	void set_baked_bounds(const AABB &b) { baked_bounds = b; }
	AABB get_baked_bounds() const { return baked_bounds; }

	// Outline in world XZ (curve tessellated, transformed by this node's global transform).
	PackedVector2Array get_polygon_xz() const;
	AABB get_bounds() const;

	// The TerrainScatter that uses this volume: the nearest ancestor, otherwise the first TerrainScatter in the scene. Null if none.
	TerrainScatter *get_scatter() const;
	void refresh_warnings();
	PackedStringArray _get_configuration_warnings() const override;

	void _ready() override;
};
