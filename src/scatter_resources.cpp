#include "scatter_resources.h"

#include <algorithm>
#include <vector>

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

using namespace godot;

#define SC_BIND(CLS, NAME, VT) \
	ClassDB::bind_method(D_METHOD("set_" #NAME, "value"), &CLS::set_##NAME); \
	ClassDB::bind_method(D_METHOD("get_" #NAME), &CLS::get_##NAME); \
	ADD_PROPERTY(PropertyInfo(VT, #NAME), "set_" #NAME, "get_" #NAME);

#define SC_BIND_RANGE(CLS, NAME, VT, HINT) \
	ClassDB::bind_method(D_METHOD("set_" #NAME, "value"), &CLS::set_##NAME); \
	ClassDB::bind_method(D_METHOD("get_" #NAME), &CLS::get_##NAME); \
	ADD_PROPERTY(PropertyInfo(VT, #NAME, PROPERTY_HINT_RANGE, HINT), "set_" #NAME, "get_" #NAME);

static String typed_array_hint(const String &p_class) {
	return String::num_int64(Variant::OBJECT) + "/" + String::num_int64(PROPERTY_HINT_RESOURCE_TYPE) + ":" + p_class;
}

void ScatterAvoidRule::_bind_methods() {
	SC_BIND(ScatterAvoidRule, layer_name, Variant::STRING)
	SC_BIND_RANGE(ScatterAvoidRule, distance, Variant::FLOAT, "-50,50,0.01,or_less,or_greater,suffix:m")
}

// B5a: layer_name becomes a dropdown of the layers this rule may point at (typing another name is still possible, so a
// name from an older scene or a layer that is temporarily disabled is never lost). Needs the owner links set by
// ScatterLayer / ScatterProfile; without them the field stays a plain text box.
void ScatterAvoidRule::_validate_property(PropertyInfo &p_property) const {
	if (p_property.name != StringName("layer_name") || owner_layer_id == 0) return;
	const ScatterLayer *layer = Object::cast_to<ScatterLayer>(UtilityFunctions::instance_from_id(owner_layer_id));
	if (!layer || layer->owner_profile_id == 0) return;
	const ScatterProfile *prof = Object::cast_to<ScatterProfile>(UtilityFunctions::instance_from_id(layer->owner_profile_id));
	if (!prof) return;
	p_property.hint = PROPERTY_HINT_ENUM_SUGGESTION;
	p_property.hint_string = String(",").join(prof->get_avoidable_names(layer));
}

void ScatterLayer::relink_rules() {
	for (int i = 0; i < avoid.size(); i++) {
		Ref<ScatterAvoidRule> r = avoid[i];
		if (r.is_valid()) r->owner_layer_id = (int64_t)get_instance_id();
	}
}

void ScatterLayer::refresh_sibling_rules() {
	if (owner_profile_id == 0) return;
	ScatterProfile *prof = Object::cast_to<ScatterProfile>(UtilityFunctions::instance_from_id(owner_profile_id));
	if (prof) prof->notify_rules_changed();
}

void ScatterProfile::relink() {
	for (int i = 0; i < layers.size(); i++) {
		Ref<ScatterLayer> l = layers[i];
		if (l.is_null()) continue;
		l->owner_profile_id = (int64_t)get_instance_id();
		l->relink_rules();
	}
}

void ScatterProfile::notify_rules_changed() {
	for (int i = 0; i < layers.size(); i++) {
		Ref<ScatterLayer> l = layers[i];
		if (l.is_null()) continue;
		Array av = l->get_avoid();
		for (int k = 0; k < av.size(); k++) {
			Ref<ScatterAvoidRule> r = av[k];
			if (r.is_valid()) r->notify_property_list_changed();
		}
	}
}

PackedStringArray ScatterProfile::get_avoidable_names(const ScatterLayer *p_layer) const {
	// same order the scatter uses: enabled layers, stable-sorted by priority (high first). The asking layer takes part
	// even when disabled so that its own position is known.
	std::vector<const ScatterLayer *> order;
	for (int i = 0; i < layers.size(); i++) {
		Ref<ScatterLayer> l = layers[i];
		if (l.is_null()) continue;
		if (l.ptr() == p_layer || l->get_enabled()) order.push_back(l.ptr());
	}
	std::stable_sort(order.begin(), order.end(), [](const ScatterLayer *a, const ScatterLayer *b) { return a->get_priority() > b->get_priority(); });
	PackedStringArray out;
	for (const ScatterLayer *l : order) {
		if (l == p_layer) break;
		const String n = l->get_layer_name();
		if (!n.is_empty()) out.push_back(n);
	}
	return out;
}

void ScatterLayer::_bind_methods() {
	SC_BIND(ScatterLayer, enabled, Variant::BOOL)
	SC_BIND(ScatterLayer, layer_name, Variant::STRING)
	SC_BIND(ScatterLayer, priority, Variant::INT)
	SC_BIND(ScatterLayer, mesh_ids, Variant::PACKED_INT32_ARRAY)
	SC_BIND(ScatterLayer, seed, Variant::INT)

	ADD_GROUP("Placement", "");
	SC_BIND_RANGE(ScatterLayer, density, Variant::FLOAT, "0.0001,64,0.0001,or_greater,suffix:/m2")
	SC_BIND_RANGE(ScatterLayer, min_spacing, Variant::FLOAT, "0,100,0.01,or_greater,suffix:m")
	SC_BIND_RANGE(ScatterLayer, footprint_radius, Variant::FLOAT, "0,50,0.01,or_greater,suffix:m")
	SC_BIND(ScatterLayer, footprint_from_mesh, Variant::BOOL)
	SC_BIND(ScatterLayer, use_exclusion_raster, Variant::BOOL)
	SC_BIND_RANGE(ScatterLayer, raster_resolution, Variant::FLOAT, "0.05,4,0.01,or_greater,suffix:m/px")

	ADD_GROUP("Transform", "");
	SC_BIND_RANGE(ScatterLayer, scale_min, Variant::FLOAT, "0.01,50,0.01,or_greater")
	SC_BIND_RANGE(ScatterLayer, scale_max, Variant::FLOAT, "0.01,50,0.01,or_greater")
	SC_BIND_RANGE(ScatterLayer, y_scale_variation, Variant::FLOAT, "0,1,0.01")
	SC_BIND_RANGE(ScatterLayer, yaw_random, Variant::FLOAT, "0,1,0.01")
	SC_BIND_RANGE(ScatterLayer, tilt_max_degrees, Variant::FLOAT, "0,90,0.1,suffix:deg")
	SC_BIND_RANGE(ScatterLayer, align_to_normal, Variant::FLOAT, "0,1,0.01")
	SC_BIND_RANGE(ScatterLayer, sink_depth, Variant::FLOAT, "-5,5,0.01,or_less,or_greater,suffix:m")
	SC_BIND_RANGE(ScatterLayer, color_variation, Variant::FLOAT, "0,1,0.01")

	ADD_GROUP("Filters", "");
	SC_BIND_RANGE(ScatterLayer, slope_min_degrees, Variant::FLOAT, "0,90,0.1,suffix:deg")
	SC_BIND_RANGE(ScatterLayer, slope_max_degrees, Variant::FLOAT, "0,90,0.1,suffix:deg")
	SC_BIND_RANGE(ScatterLayer, height_min, Variant::FLOAT, "-1000,1000,0.1,or_less,or_greater,suffix:m")
	SC_BIND_RANGE(ScatterLayer, height_max, Variant::FLOAT, "-1000,1000,0.1,or_less,or_greater,suffix:m")
	SC_BIND(ScatterLayer, allowed_textures, Variant::PACKED_INT32_ARRAY)
	SC_BIND(ScatterLayer, forbidden_textures, Variant::PACKED_INT32_ARRAY)
	SC_BIND_RANGE(ScatterLayer, texture_min_weight, Variant::FLOAT, "0,1,0.01")
	SC_BIND(ScatterLayer, noise_enabled, Variant::BOOL)
	SC_BIND_RANGE(ScatterLayer, noise_frequency, Variant::FLOAT, "0.0001,2,0.0001,or_greater,suffix:/m")
	SC_BIND_RANGE(ScatterLayer, noise_threshold, Variant::FLOAT, "0,1,0.01")
	SC_BIND_RANGE(ScatterLayer, noise_softness, Variant::FLOAT, "0,0.5,0.01")
	SC_BIND_RANGE(ScatterLayer, noise_octaves, Variant::INT, "1,6,1")

	ADD_GROUP("Overlap", "");
	ClassDB::bind_method(D_METHOD("set_avoid", "value"), &ScatterLayer::set_avoid);
	ClassDB::bind_method(D_METHOD("get_avoid"), &ScatterLayer::get_avoid);
	ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "avoid", PROPERTY_HINT_TYPE_STRING, typed_array_hint("ScatterAvoidRule")), "set_avoid", "get_avoid");
}

void ScatterProfile::_bind_methods() {
	SC_BIND(ScatterProfile, global_seed, Variant::INT)
	ClassDB::bind_method(D_METHOD("set_layers", "value"), &ScatterProfile::set_layers);
	ClassDB::bind_method(D_METHOD("get_layers"), &ScatterProfile::get_layers);
	ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "layers", PROPERTY_HINT_TYPE_STRING, typed_array_hint("ScatterLayer")), "set_layers", "get_layers");
}
