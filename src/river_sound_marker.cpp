#include "river_sound_marker.h"

#include <algorithm>

#include <godot_cpp/core/class_db.hpp>

#include "core/river_sound.h"
#include "terrain_path.h"

TerrainPath *RiverSoundMarker::get_river() const {
	for (Node *n = get_parent(); n; n = n->get_parent())
		if (TerrainPath *p = Object::cast_to<TerrainPath>(n)) return p;
	return nullptr;
}

void RiverSoundMarker::get_reach(float &r_size, float &r_range) const {
	const TerrainPath *p = get_river();
	// automatic: the river's half width for calm and rapids, a 3 m fall
	const float scale = kind == sc::KIND_FALL ? 3.f : (p ? 0.5f * p->get_width() : 2.f);
	if (p) p->sound_reach(kind, scale, r_size, r_range);
	else sc::river_sound_reach(kind, scale, r_size, r_range);
	if (size > 0.f) r_size = size;
	if (range > 0.f) r_range = range;
}

void RiverSoundMarker::set_kind(int v) {
	kind = std::min((int)sc::KIND_FALL, std::max(0, v));
	update_gizmos();
	update_configuration_warnings();
}

void RiverSoundMarker::set_stream(const Ref<AudioStream> &v) {
	stream = v;
	update_configuration_warnings();
}

void RiverSoundMarker::set_range(float v) {
	range = std::max(0.f, v);
	update_gizmos();
}

void RiverSoundMarker::set_size(float v) {
	size = std::max(0.f, v);
	update_gizmos();
}

void RiverSoundMarker::_notification(int p_what) {
	if (p_what == NOTIFICATION_PARENTED || p_what == NOTIFICATION_ENTER_TREE) {
		update_gizmos();
		update_configuration_warnings();
	}
}

PackedStringArray RiverSoundMarker::_get_configuration_warnings() const {
	PackedStringArray w;
	const TerrainPath *p = get_river();
	if (!p) w.push_back("Put it under a river (a TerrainPath with a water mesh): it plays that river's sounds.");
	else if (p->get_mesh_type() != 2) w.push_back("Its TerrainPath has no water mesh (mesh_type Water surface): it stays silent.");
	else if (stream.is_null()) {
		const Ref<AudioStream> s = kind == sc::KIND_CALM ? p->get_sound_calm() : kind == sc::KIND_RAPIDS ? p->get_sound_rapids() : p->get_sound_fall();
		if (s.is_null()) w.push_back("No sound: set this marker's stream, or the river's sound of this kind (Sound group).");
	}
	return w;
}

void RiverSoundMarker::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_kind", "value"), &RiverSoundMarker::set_kind);
	ClassDB::bind_method(D_METHOD("get_kind"), &RiverSoundMarker::get_kind);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "kind", PROPERTY_HINT_ENUM, "Calm,Rapids,Fall"), "set_kind", "get_kind");
	ClassDB::bind_method(D_METHOD("set_stream", "value"), &RiverSoundMarker::set_stream);
	ClassDB::bind_method(D_METHOD("get_stream"), &RiverSoundMarker::get_stream);
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "stream", PROPERTY_HINT_RESOURCE_TYPE, "AudioStream"), "set_stream", "get_stream");
	ClassDB::bind_method(D_METHOD("set_volume_db", "value"), &RiverSoundMarker::set_volume_db);
	ClassDB::bind_method(D_METHOD("get_volume_db"), &RiverSoundMarker::get_volume_db);
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "volume_db", PROPERTY_HINT_RANGE, "-60,24,0.1,suffix:dB"), "set_volume_db", "get_volume_db");
	ClassDB::bind_method(D_METHOD("set_range", "value"), &RiverSoundMarker::set_range);
	ClassDB::bind_method(D_METHOD("get_range"), &RiverSoundMarker::get_range);
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "range", PROPERTY_HINT_RANGE, "0,1000,1,or_greater,suffix:m"), "set_range", "get_range");
	ClassDB::bind_method(D_METHOD("set_size", "value"), &RiverSoundMarker::set_size);
	ClassDB::bind_method(D_METHOD("get_size"), &RiverSoundMarker::get_size);
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "size", PROPERTY_HINT_RANGE, "0,50,0.1,or_greater,suffix:m"), "set_size", "get_size");
}
