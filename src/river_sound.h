#pragma once

#include <cstdint>
#include <map>
#include <vector>

#include <godot_cpp/classes/audio_stream.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include "core/river_sound.h"

class TerrainPath;
class RiverSoundMarker;
namespace godot {
class AudioStreamPlayer3D;
class Node;
}

// The sound of one river (a TerrainPath with a water mesh), see core/river_sound.h.
// - The river itself: one player for its calm water and one for its rapids, each at the loudest point of that kind for
//   the listener, so the river sounds like a line; the three loudest falls get a player each. The path's point sound
//   modes override the automatic kinds, its Placement settings move them.
// - Sound markers (RiverSoundMarker children): a player each, where the marker stands.
// - What is in its live_group: a splash when it falls in, a sound when it climbs out, and a wading loop while it moves
//   through the water (or the current runs past it); the signals water_entered / water_exited.
// The players are internal children (never saved). Empty sound slots play nothing. Volumes, ranges and sizes are read
// every frame, so changing them is heard at once.
class RiverSound {
public:
	explicit RiverSound(TerrainPath *p_path);
	~RiverSound();
	// every frame; p_audible false: everything goes quiet and the players are freed
	void tick(double p_delta, bool p_audible);
	void streams_changed(); // a sound or the bus changed: the players are made again
	// The water at a world position (false: none of this river there).
	bool water_at(const godot::Vector3 &p_pos, float &r_level, float &r_depth, godot::Vector3 &r_current);
	// The kind of sound the water makes near a world position (sc::RiverSoundKind), and its surface there (NaN: unknown).
	int kind_at(const godot::Vector3 &p_pos, float &r_level);

private:
	struct Line { // a sound along the river
		uint64_t player = 0;
		float gain = 0.f;
		godot::Vector3 pos;
		bool placed = false;
	};
	struct FallSound {
		uint64_t player = 0;
		int fall = -1;
		float gain = 0.f;
		godot::Vector3 foot; // of its fall (kept when the falls are worked out again)
	};
	struct Marker {
		uint64_t player = 0;
		float gain = 0.f;
		bool seen = false;
	};
	struct Body {
		sc::RiverContact contact;
		godot::Vector3 last, vel;
		bool has_last = false;
		double next = 0.0, seen = 0.0, last_sound = -1e9;
		std::vector<uint64_t> shapes, meshes;
		float level = 0.f, deepest = 0.f; // while in the water
		uint64_t wade = 0;
		float wade_gain = 0.f;
	};

	TerrainPath *path;
	sc::RiverSoundMap map;
	uint32_t map_version = UINT32_MAX, modes_version = UINT32_MAX;
	double retry = 0.0, time = 0.0, markers_next = 0.0;
	float mean_hw = 2.f;
	Line calm, rapids;
	std::vector<FallSound> falls;
	std::vector<uint64_t> shots;
	int next_shot = 0;
	std::map<uint64_t, Body> bodies;
	std::map<uint64_t, Marker> markers; // by marker node
	std::vector<uint64_t> marker_nodes;
	std::map<uint64_t, double> started; // player -> when it was last started (is_playing() is false until the audio thread runs it)

	bool ensure_map(bool p_now);
	godot::AudioStreamPlayer3D *player(uint64_t p_id) const;
	uint64_t make_player(const godot::Ref<godot::AudioStream> &p_stream, godot::Node *p_parent, const char *p_name);
	void free_player(uint64_t &r_id);
	void set_gain(godot::AudioStreamPlayer3D *p, float p_gain, float p_extra_db, bool p_loop);
	godot::Ref<godot::AudioStream> kind_stream(int p_kind) const;
	godot::Vector3 offset(float p_x, float p_y, float p_z, float p_nx, float p_nz) const; // the Placement settings
	void update_line(Line &r_line, int p_kind, const godot::Vector3 &p_ear, double p_delta);
	void update_falls(const godot::Vector3 &p_ear, double p_delta);
	void update_markers(const godot::Vector3 &p_ear, double p_delta);
	void update_bodies(double p_delta);
	void shot(const godot::Ref<godot::AudioStream> &p_stream, const godot::Vector3 &p_pos, float p_gain, float p_extra_db, float p_pitch, float p_unit, float p_range);
	void silence();
};
