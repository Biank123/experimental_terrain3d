#pragma once

#include <godot_cpp/classes/audio_stream.hpp>
#include <godot_cpp/classes/node3d.hpp>

using namespace godot;

class TerrainPath;

// A sound placed by hand on a river: a child of a TerrainPath (with a water mesh), moved like any node. It plays the
// river's sound of its kind (or its own stream) where it stands, with the river's volume, the kind's volume and its own
// on top, and the kind's range and size unless it sets its own. The viewport shows its size (full loudness within) and
// its range (silent beyond) as circles. river_sound.cpp plays it.
class RiverSoundMarker : public Node3D {
	GDCLASS(RiverSoundMarker, Node3D);

private:
	int kind = 1; // sc::RiverSoundKind: Calm, Rapids, Fall
	Ref<AudioStream> stream; // empty = the river's sound of this kind
	float volume_db = 0.f;
	float range = 0.f, size = 0.f; // 0 = the kind's (the river's settings, else automatic)

protected:
	static void _bind_methods();
	void _notification(int p_what);

public:
	void set_kind(int v);
	int get_kind() const { return kind; }
	void set_stream(const Ref<AudioStream> &v);
	Ref<AudioStream> get_stream() const { return stream; }
	void set_volume_db(float v) { volume_db = v; }
	float get_volume_db() const { return volume_db; }
	void set_range(float v);
	float get_range() const { return range; }
	void set_size(float v);
	float get_size() const { return size; }

	TerrainPath *get_river() const; // the TerrainPath it belongs to (its nearest ancestor), or null
	void get_reach(float &r_size, float &r_range) const; // what it uses
	PackedStringArray _get_configuration_warnings() const override;
};
