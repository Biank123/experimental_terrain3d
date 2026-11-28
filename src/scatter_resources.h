#pragma once

#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/packed_int32_array.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>

using namespace godot;

#define SC_PROP(T, N, D) \
	T N = D; \
	void set_##N(T v) { N = v; emit_changed(); } \
	T get_##N() const { return N; }

// "Keep `distance` metres between this layer's footprint and `layer_name`'s footprints."
// distance is an overlap offset: > 0 = extra gap, 0 = just don't overlap, < 0 = allow that much overlap (B5a).
class ScatterAvoidRule : public Resource {
	GDCLASS(ScatterAvoidRule, Resource);

public:
	SC_PROP(String, layer_name, String())
	SC_PROP(float, distance, 0.f)

	// B5a: weak link (instance id) to the layer that holds this rule, set by ScatterLayer. Lets the inspector offer the
	// names of the layers this rule may point at as a dropdown. 0 = unknown (then the field is a plain text box).
	int64_t owner_layer_id = 0;

protected:
	static void _bind_methods();
	void _validate_property(PropertyInfo &p_property) const;
};

class ScatterProfile;

class ScatterLayer : public Resource {
	GDCLASS(ScatterLayer, Resource);

public:
	// B5a: weak link (instance id) to the profile that lists this layer. 0 = unknown.
	int64_t owner_profile_id = 0;
	// Tells every avoid rule of the owning profile to rebuild its dropdown (a layer was renamed or re-prioritised).
	void refresh_sibling_rules();
	// Points every rule in `avoid` back at this layer (called by set_avoid and by ScatterProfile::relink).
	void relink_rules();

	SC_PROP(bool, enabled, true)
	String layer_name = String("layer");
	void set_layer_name(String v) { layer_name = v; emit_changed(); refresh_sibling_rules(); }
	String get_layer_name() const { return layer_name; }
	int priority = 0; // higher is placed first; others may avoid it
	void set_priority(int v) { priority = v; emit_changed(); refresh_sibling_rules(); }
	int get_priority() const { return priority; }
	// Terrain3D mesh asset IDs this layer owns. Several IDs = random variants.
	// A mesh ID used by a scatter layer is owned by the scatter: its cells are rewritten on every scatter.
	SC_PROP(PackedInt32Array, mesh_ids, PackedInt32Array())
	SC_PROP(int, seed, 0)

	// Placement
	SC_PROP(float, density, 0.05f) // instances per m^2
	SC_PROP(float, min_spacing, 0.f) // blue-noise spacing between instances of this layer
	SC_PROP(float, footprint_radius, 0.5f) // used for overlap rules, scaled with the instance
	// B5a: take the footprint from the mesh instead of footprint_radius: half the widest horizontal extent of the
	// biggest mesh among mesh_ids (from the mesh's bounding box). footprint_radius is then ignored.
	SC_PROP(bool, footprint_from_mesh, false)
	SC_PROP(bool, use_exclusion_raster, false) // enable for dense layers (grass): O(1) overlap lookups
	SC_PROP(float, raster_resolution, 0.5f)

	// Transform
	SC_PROP(float, scale_min, 0.8f)
	SC_PROP(float, scale_max, 1.2f)
	SC_PROP(float, y_scale_variation, 0.f)
	SC_PROP(float, yaw_random, 1.f)
	SC_PROP(float, tilt_max_degrees, 0.f)
	SC_PROP(float, align_to_normal, 0.f)
	SC_PROP(float, sink_depth, 0.f)
	SC_PROP(float, color_variation, 0.f)

	// Filters
	SC_PROP(float, slope_min_degrees, 0.f)
	SC_PROP(float, slope_max_degrees, 90.f)
	SC_PROP(float, height_min, -100000.f)
	SC_PROP(float, height_max, 100000.f)
	SC_PROP(PackedInt32Array, allowed_textures, PackedInt32Array()) // empty = any
	SC_PROP(PackedInt32Array, forbidden_textures, PackedInt32Array())
	SC_PROP(float, texture_min_weight, 0.5f)
	SC_PROP(bool, noise_enabled, false)
	SC_PROP(float, noise_frequency, 0.02f)
	SC_PROP(float, noise_threshold, 0.5f)
	SC_PROP(float, noise_softness, 0.1f)
	SC_PROP(int, noise_octaves, 3)

	// Overlap rules (Array of ScatterAvoidRule). Targets must have a higher priority.
	Array avoid = Array();
	void set_avoid(Array v) { avoid = v; relink_rules(); emit_changed(); }
	Array get_avoid() const { return avoid; }

protected:
	static void _bind_methods();
};

class ScatterProfile : public Resource {
	GDCLASS(ScatterProfile, Resource);

public:
	SC_PROP(int, global_seed, 1337)
	Array layers = Array(); // Array of ScatterLayer
	void set_layers(Array v) { layers = v; relink(); emit_changed(); }
	Array get_layers() const { return layers; }

	// B5a: makes every layer and rule point back at its owner (needed for the avoid dropdown). Safe to call any time,
	// e.g. after a script appended to `layers` in place.
	void relink();
	// Names of the layers `p_layer` may avoid: all other layers that are placed before it (higher priority; same
	// priority = earlier in the list), in placement order. Uses the same ordering as the scatter itself.
	PackedStringArray get_avoidable_names(const ScatterLayer *p_layer) const;
	void notify_rules_changed();

protected:
	static void _bind_methods();
};
