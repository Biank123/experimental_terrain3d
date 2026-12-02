#include "river_sound.h"

#include <algorithm>
#include <cmath>

#include <godot_cpp/classes/area3d.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/audio_stream_player3d.hpp>
#include <godot_cpp/classes/character_body3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/curve3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/rigid_body3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/shape3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "river_live.h"
#include "river_sound_marker.h"
#include "terrain_path.h"
#include "terrain_scatter.h"

using namespace godot;

namespace {
constexpr int FALL_PLAYERS = 3; // the loudest falls heard at once
constexpr int SHOT_PLAYERS = 6; // splashes and climbing out at once
constexpr int WADE_PLAYERS = 8; // bodies heard wading at once
constexpr float QUIET = 0.003f; // below this a player stops

void find_parts(Node *p_node, std::vector<uint64_t> &r_shapes, std::vector<uint64_t> &r_meshes, bool p_root) {
	if (Object::cast_to<Area3D>(p_node) && !p_root) return; // detection zones aren't part of the body
	if (CollisionShape3D *c = Object::cast_to<CollisionShape3D>(p_node)) r_shapes.push_back(c->get_instance_id());
	if (MeshInstance3D *m = Object::cast_to<MeshInstance3D>(p_node)) r_meshes.push_back(m->get_instance_id());
	for (int i = 0; i < p_node->get_child_count(); i++) find_parts(p_node->get_child(i), r_shapes, r_meshes, false);
}

// the markers under a river, not those of its branches (rivers under it)
void find_markers(Node *p_node, std::vector<uint64_t> &r_out) {
	for (int i = 0; i < p_node->get_child_count(); i++) {
		Node *c = p_node->get_child(i);
		if (Object::cast_to<TerrainPath>(c)) continue;
		if (RiverSoundMarker *m = Object::cast_to<RiverSoundMarker>(c)) r_out.push_back(m->get_instance_id());
		find_markers(c, r_out);
	}
}

float approach(float p_from, float p_to, float p_rate, double p_delta) {
	return p_from + (p_to - p_from) * std::min(1.f, (float)(p_rate * p_delta));
}
} // namespace

RiverSound::RiverSound(TerrainPath *p_path) :
		path(p_path) {}

RiverSound::~RiverSound() { silence(); }

AudioStreamPlayer3D *RiverSound::player(uint64_t p_id) const {
	return p_id ? Object::cast_to<AudioStreamPlayer3D>(UtilityFunctions::instance_from_id((int64_t)p_id)) : nullptr;
}

uint64_t RiverSound::make_player(const Ref<AudioStream> &p_stream, Node *p_parent, const char *p_name) {
	AudioStreamPlayer3D *p = memnew(AudioStreamPlayer3D);
	p->set_name(p_name);
	p->set_stream(p_stream);
	p->set_bus(path->get_sound_bus());
	// a river is a long source: its loudness falls off as 1 / distance (a point source would be 1 / distance²)
	p->set_attenuation_model(AudioStreamPlayer3D::ATTENUATION_INVERSE_DISTANCE);
	p->set_attenuation_filter_cutoff_hz(4500.f); // far water loses its hiss first
	p->set_doppler_tracking(AudioStreamPlayer3D::DOPPLER_TRACKING_DISABLED);
	p_parent->add_child(p, false, Node::INTERNAL_MODE_BACK);
	return p->get_instance_id();
}

void RiverSound::free_player(uint64_t &r_id) {
	started.erase(r_id);
	if (AudioStreamPlayer3D *p = player(r_id)) {
		p->stop();
		p->queue_free();
	}
	r_id = 0;
}

// Loudness 0..1, with the path's sound_volume_db and p_extra_db on top. A loop starts at a random point, so two rivers or
// falls with the same sound don't play in step; a sound that isn't set to loop is started again.
void RiverSound::set_gain(AudioStreamPlayer3D *p, float p_gain, float p_extra_db, bool p_loop) {
	if (!p) return;
	const uint64_t id = p->get_instance_id();
	auto it = started.find(id);
	if (p_gain < QUIET) {
		if (it != started.end()) {
			p->stop();
			started.erase(it);
		}
		return;
	}
	p->set_volume_db(path->get_sound_volume_db() + p_extra_db + (float)UtilityFunctions::linear_to_db(p_gain));
	if (!p_loop) return;
	// started once; again only when it really ended (a sound not set to loop), not while the audio thread hasn't begun it
	if (it == started.end() || (time - it->second > 0.5 && !p->is_playing())) {
		const Ref<AudioStream> st = p->get_stream();
		const double len = st.is_valid() ? st->get_length() : 0.0;
		p->play(it == started.end() && len > 0.0 ? (float)(UtilityFunctions::randf() * len * 0.9) : 0.f);
		started[id] = time;
	}
}

Ref<AudioStream> RiverSound::kind_stream(int p_kind) const {
	return p_kind == sc::KIND_CALM ? path->get_sound_calm() : p_kind == sc::KIND_RAPIDS ? path->get_sound_rapids() : path->get_sound_fall();
}

Vector3 RiverSound::offset(float p_x, float p_y, float p_z, float p_nx, float p_nz) const {
	const float b = path->get_sound_bank_offset();
	return Vector3(p_x + p_nx * b, p_y + path->get_sound_height(), p_z + p_nz * b);
}

void RiverSound::silence() {
	free_player(calm.player);
	free_player(rapids.player);
	calm = Line();
	rapids = Line();
	for (FallSound &f : falls) free_player(f.player);
	falls.clear();
	for (uint64_t &id : shots) free_player(id);
	shots.clear();
	for (auto &kv : bodies) free_player(kv.second.wade);
	bodies.clear();
	for (auto &kv : markers) free_player(kv.second.player);
	markers.clear();
	started.clear();
	marker_nodes.clear();
	markers_next = 0.0;
}

void RiverSound::streams_changed() { silence(); }

// The water profile, from the path's bank report (made here in a running game, where the editor hasn't).
bool RiverSound::ensure_map(bool p_now) {
	if (path->get_mesh_type() != 2 || !path->is_inside_tree()) return false;
	if (path->bank.empty()) {
		if (!p_now && time < retry) return false;
		retry = time + 1.0;
		TerrainScatter *ts = path->get_scatter();
		const Ref<Curve3D> c = path->get_curve();
		if (!ts || c.is_null() || c->get_point_count() < 2) return false;
		if (!std::isfinite(ts->get_terrain_height(path->get_global_transform().xform(c->get_point_position(0))))) return false; // the terrain isn't loaded yet
		path->compute_bank_report();
		if (path->bank.empty()) return false;
	}
	if (map_version == path->bank_version && modes_version == path->sound_version && !map.empty()) return true;
	map_version = path->bank_version;
	modes_version = path->sound_version;
	const int n = (int)path->bank.size();
	std::vector<sc::RiverSoundSample> in(n);
	float sum = 0.f;
	for (int i = 0; i < n; i++) {
		const TerrainPath::BankSample &b = path->bank[i];
		sc::RiverSoundSample &q = in[i];
		q.x = b.x;
		q.z = b.z;
		q.nx = b.nx;
		q.nz = b.nz;
		q.hw = b.hw;
		q.edge = std::max(b.hw, std::max(b.edge[0], b.edge[1]));
		q.bed = b.bed;
		q.level = b.level;
		sum += b.hw;
	}
	mean_hw = n > 0 ? sum / (float)n : 2.f;
	std::vector<int> modes;
	std::vector<float> fall_heights;
	path->sound_modes_along(n, modes, fall_heights);
	map.build(std::move(in), path->get_sim_roughness(), path->flow_speeds_along(n), modes, fall_heights);
	// the falls may have moved: a player stays with its fall if that is still there (the nearest within 3 m, one each)
	std::vector<uint8_t> taken(map.falls.size(), 0);
	for (FallSound &f : falls) {
		if (f.fall < 0) continue;
		f.fall = -1;
		float best = 3.f;
		for (int k = 0; k < (int)map.falls.size(); k++) {
			const float d = f.foot.distance_to(Vector3(map.falls[k].x, map.falls[k].y, map.falls[k].z));
			if (!taken[k] && d < best) {
				best = d;
				f.fall = k;
			}
		}
		if (f.fall >= 0) taken[f.fall] = 1;
	}
	return !map.empty();
}

bool RiverSound::water_at(const Vector3 &p_pos, float &r_level, float &r_depth, Vector3 &r_current) {
	if (!ensure_map(true)) return false;
	TerrainScatter *ts = path->get_scatter();
	const float ground = ts ? ts->get_terrain_height(p_pos) : NAN;
	if (!std::isfinite(ground)) return false;
	float cx, cz;
	if (!map.water_at(p_pos.x, p_pos.z, ground, r_level, r_depth, cx, cz, path->get_water_flow_direction() == 1)) return false;
	r_current = Vector3(cx, 0.f, cz);
	return true;
}

int RiverSound::kind_at(const Vector3 &p_pos, float &r_level) {
	r_level = NAN;
	if (!ensure_map(true)) return sc::KIND_RAPIDS;
	for (const sc::RiverSoundFall &f : map.falls)
		if (Vector2(f.x - p_pos.x, f.z - p_pos.z).length() < 8.f) {
			r_level = f.y;
			return sc::KIND_FALL;
		}
	const int i = map.nearest(p_pos.x, p_pos.z);
	if (i < 0) return sc::KIND_RAPIDS;
	r_level = map.s[i].level;
	return map.s[i].rapids >= 0.5f ? sc::KIND_RAPIDS : sc::KIND_CALM;
}

void RiverSound::update_line(Line &r_line, int p_kind, const Vector3 &p_ear, double p_delta) {
	const Ref<AudioStream> st = kind_stream(p_kind);
	if (st.is_null()) {
		free_player(r_line.player);
		r_line = Line();
		return;
	}
	float unit, reach;
	path->sound_reach(p_kind, mean_hw, unit, reach);
	if (!player(r_line.player)) r_line.player = make_player(st, path, p_kind == sc::KIND_CALM ? "RiverCalm" : "RiverRapids");
	AudioStreamPlayer3D *p = player(r_line.player);
	p->set_unit_size(unit);
	p->set_max_distance(reach);
	float g = 0.f;
	int i = map.loudest(p_kind, p_ear.x, p_ear.y, p_ear.z, unit, g);
	if (i >= 0) {
		const sc::RiverSoundSample &q = map.s[i];
		const Vector3 to = offset(q.x, q.level, q.z, q.nx, q.nz);
		if (p_ear.distance_to(to) > reach) i = -1; // out of hearing: it rests
		else {
			const float follow = path->get_sound_follow_speed();
			if (!r_line.placed || follow <= 0.f) r_line.pos = to;
			else r_line.pos += (to - r_line.pos) * std::min(1.f, (float)(follow * p_delta)); // slides along: no jumps between stretches
			r_line.placed = true;
			p->set_global_position(r_line.pos);
		}
	}
	r_line.gain = approach(r_line.gain, i >= 0 ? g : 0.f, 2.f, p_delta);
	set_gain(p, r_line.gain, path->sound_kind_volume_db(p_kind), true);
}

void RiverSound::update_falls(const Vector3 &p_ear, double p_delta) {
	const Ref<AudioStream> st = path->get_sound_fall();
	if (st.is_null() || map.falls.empty()) {
		for (FallSound &f : falls) free_player(f.player);
		falls.clear();
		return;
	}
	auto where = [&](const sc::RiverSoundFall &f) { return offset(f.x, f.y, f.z, f.nx, f.nz); };
	// the loudest falls for the listener
	std::vector<std::pair<float, int>> heard;
	for (int k = 0; k < (int)map.falls.size(); k++) {
		const sc::RiverSoundFall &f = map.falls[k];
		float unit, reach;
		path->sound_reach(sc::KIND_FALL, f.height, unit, reach);
		const float d = p_ear.distance_to(where(f));
		if (d > reach) continue;
		heard.push_back({ std::min(10.f, f.height) / std::max(1.f, d / unit), k });
	}
	std::sort(heard.begin(), heard.end(), [](const std::pair<float, int> &a, const std::pair<float, int> &b) { return a.first > b.first; });
	if ((int)heard.size() > FALL_PLAYERS) heard.resize(FALL_PLAYERS);
	falls.resize(FALL_PLAYERS);
	std::vector<int> wanted;
	for (const auto &e : heard) wanted.push_back(e.second);
	for (FallSound &f : falls) // a player keeps its fall while that is still heard
		if (f.fall >= 0 && std::find(wanted.begin(), wanted.end(), f.fall) == wanted.end()) f.fall = -1;
	for (int k : wanted) {
		if (std::any_of(falls.begin(), falls.end(), [&](const FallSound &f) { return f.fall == k; })) continue;
		for (FallSound &f : falls)
			if (f.fall < 0 && (!player(f.player) || f.gain < 0.05f)) { // (one still loud fades out first)
				f.fall = k;
				f.gain = std::min(f.gain, 0.05f); // fades in
				break;
			}
	}
	for (FallSound &f : falls) {
		if (f.fall < 0) {
			f.gain = approach(f.gain, 0.f, 3.f, p_delta);
			set_gain(player(f.player), f.gain, path->sound_kind_volume_db(sc::KIND_FALL), true);
			if (f.gain < QUIET) free_player(f.player);
			continue;
		}
		const sc::RiverSoundFall &F = map.falls[f.fall];
		const float h = std::min(10.f, F.height);
		f.foot = Vector3(F.x, F.y, F.z);
		if (!player(f.player)) {
			f.player = make_player(st, path, "RiverFall");
			player(f.player)->set_pitch_scale(std::min(1.15f, std::max(0.8f, 1.1f - 0.03f * h))); // taller falls sound deeper
		}
		AudioStreamPlayer3D *p = player(f.player);
		float unit, reach;
		path->sound_reach(sc::KIND_FALL, F.height, unit, reach);
		p->set_unit_size(unit);
		p->set_max_distance(reach);
		p->set_global_position(where(F));
		f.gain = approach(f.gain, std::min(1.f, 0.35f + 0.1f * h), 1.5f, p_delta);
		set_gain(p, f.gain, path->sound_kind_volume_db(sc::KIND_FALL), true);
	}
}

void RiverSound::update_markers(const Vector3 &p_ear, double p_delta) {
	if (time >= markers_next) { // looked up again twice a second (added, deleted, moved in the tree)
		markers_next = time + 0.5;
		marker_nodes.clear();
		find_markers(path, marker_nodes);
	}
	for (auto &kv : markers) kv.second.seen = false;
	for (uint64_t id : marker_nodes) {
		RiverSoundMarker *m = Object::cast_to<RiverSoundMarker>(UtilityFunctions::instance_from_id((int64_t)id));
		if (!m || !m->is_inside_tree()) continue;
		Marker &k = markers[id];
		k.seen = true;
		const Ref<AudioStream> st = m->get_stream().is_valid() ? m->get_stream() : kind_stream(m->get_kind());
		AudioStreamPlayer3D *p = player(k.player);
		if (st.is_null() || !m->is_visible_in_tree()) {
			free_player(k.player);
			k.gain = 0.f;
			continue;
		}
		if (p && p->get_stream() != st) { // another sound: made again
			free_player(k.player);
			p = nullptr;
		}
		if (!p) {
			k.player = make_player(st, m, "MarkerSound"); // a child of the marker: it follows as the marker is moved
			p = player(k.player);
		}
		float unit, reach;
		m->get_reach(unit, reach);
		p->set_unit_size(unit);
		p->set_max_distance(reach);
		k.gain = approach(k.gain, p_ear.distance_to(m->get_global_position()) <= reach ? 1.f : 0.f, 2.f, p_delta);
		set_gain(p, k.gain, path->sound_kind_volume_db(m->get_kind()) + m->get_volume_db(), true);
	}
	for (auto it = markers.begin(); it != markers.end();) { // gone
		if (it->second.seen) {
			++it;
			continue;
		}
		free_player(it->second.player);
		it = markers.erase(it);
	}
}

void RiverSound::shot(const Ref<AudioStream> &p_stream, const Vector3 &p_pos, float p_gain, float p_extra_db, float p_pitch, float p_unit, float p_range) {
	if (p_stream.is_null() || p_gain < QUIET) return;
	if (shots.empty()) shots.assign(SHOT_PLAYERS, 0);
	int pick = -1;
	for (int k = 0; k < SHOT_PLAYERS && pick < 0; k++) {
		const int i = (next_shot + k) % SHOT_PLAYERS;
		const AudioStreamPlayer3D *p = player(shots[i]);
		if (!p || !p->is_playing()) pick = i;
	}
	if (pick < 0) pick = next_shot; // all busy: the oldest makes way
	next_shot = (pick + 1) % SHOT_PLAYERS;
	if (!player(shots[pick])) shots[pick] = make_player(p_stream, path, "RiverSplash");
	AudioStreamPlayer3D *p = player(shots[pick]);
	p->stop();
	p->set_stream(p_stream);
	p->set_unit_size(p_unit);
	p->set_max_distance(p_range);
	p->set_global_position(p_pos);
	p->set_pitch_scale(p_pitch);
	p->set_volume_db(path->get_sound_volume_db() + p_extra_db + (float)UtilityFunctions::linear_to_db(p_gain));
	p->play();
	started.erase(p->get_instance_id()); // (a one-shot: never started again)
}

void RiverSound::update_bodies(double p_delta) {
	const StringName group = path->get_live_group();
	SceneTree *tree = path->get_tree();
	TerrainScatter *ts = path->get_scatter();
	if (String(group).is_empty() || !tree || !ts) {
		for (auto &kv : bodies) free_player(kv.second.wade);
		bodies.clear();
		return;
	}
	const Ref<AudioStream> splash = path->get_sound_splash(), out = path->get_sound_exit(), wade = path->get_sound_wade();
	const bool upstream = path->get_water_flow_direction() == 1;
	const float set_size = path->get_sound_interact_size(), set_range = path->get_sound_interact_range();
	auto unit_of = [&](float p_auto) { return set_size > 0.f ? set_size : p_auto; };
	auto range_of = [&](float p_auto) { return set_range > 0.f ? set_range : p_auto; };
	int wading = 0;
	for (auto &kv : bodies) wading += kv.second.wade != 0;
	const TypedArray<Node> nodes = tree->get_nodes_in_group(group);
	for (int i = 0; i < nodes.size(); i++) {
		Node3D *n = Object::cast_to<Node3D>((Object *)nodes[i]);
		if (!n || !n->is_inside_tree()) continue;
		Body &b = bodies[n->get_instance_id()];
		b.seen = time;
		if (time >= b.next) {
			b.shapes.clear();
			b.meshes.clear();
			find_parts(n, b.shapes, b.meshes, true);
			b.next = time + 1.0;
		}
		// where it is and how big: its collision shapes, else what is seen, else its origin
		AABB box;
		bool any = false;
		auto add = [&](const AABB &p_box) {
			box = any ? box.merge(p_box) : p_box;
			any = true;
		};
		for (uint64_t id : b.shapes) {
			CollisionShape3D *c = Object::cast_to<CollisionShape3D>(UtilityFunctions::instance_from_id((int64_t)id));
			if (!c || !c->is_inside_tree() || c->is_disabled() || c->get_shape().is_null()) continue;
			const Ref<ArrayMesh> dm = c->get_shape()->get_debug_mesh();
			if (dm.is_valid()) add(c->get_global_transform().xform(dm->get_aabb()));
		}
		if (!any)
			for (uint64_t id : b.meshes) {
				MeshInstance3D *m = Object::cast_to<MeshInstance3D>(UtilityFunctions::instance_from_id((int64_t)id));
				if (m && m->is_inside_tree() && m->is_visible_in_tree()) add(m->get_global_transform().xform(m->get_aabb()));
			}
		if (!any) box = AABB(n->get_global_position() - Vector3(0.25f, 0.25f, 0.25f), Vector3(0.5f, 0.5f, 0.5f));
		const Vector3 mid = box.get_center();
		const float bottom = box.position.y;
		const float size = std::cbrt(std::max(1e-3f, (float)(box.size.x * box.size.y * box.size.z)));
		// its speed: the physics body's own, else from how it moved
		Vector3 vel;
		if (const CharacterBody3D *cb = Object::cast_to<CharacterBody3D>(n)) vel = cb->get_real_velocity();
		else if (const RigidBody3D *rb = Object::cast_to<RigidBody3D>(n)) vel = rb->get_linear_velocity();
		else if (b.has_last && p_delta > 0.0 && mid.distance_to(b.last) < 5.f) vel = b.vel.lerp((mid - b.last) / (float)p_delta, 0.5f); // (a jump of 5 m: teleported)
		b.vel = vel;
		b.last = mid;
		b.has_last = true;
		// the water there
		const float ground = ts->get_terrain_height(mid);
		float level = 0.f, depth = 0.f, cx = 0.f, cz = 0.f;
		const bool water = std::isfinite(ground) && map.water_at(mid.x, mid.z, ground, level, depth, cx, cz, upstream);
		const sc::RiverContact::Event ev = b.contact.step(water, bottom, water ? level : bottom - 1.f, time);
		const Vector3 hvel(vel.x, 0.f, vel.z);
		if (ev == sc::RiverContact::ENTERED) {
			const Vector3 at(mid.x, level, mid.z);
			b.level = level;
			b.deepest = 0.f;
			if (time - b.last_sound > 0.25) {
				b.last_sound = time;
				shot(splash, at, sc::splash_gain(-vel.y, hvel.length(), size), path->get_sound_splash_volume_db(), sc::splash_pitch(size) * (float)UtilityFunctions::randf_range(0.94, 1.06),
						unit_of(std::min(6.f, std::max(1.5f, 2.f * size))), range_of(70.f));
			}
			path->emit_signal("water_entered", n, at, vel.length());
		} else if (ev == sc::RiverContact::LEFT) {
			const Vector3 at(mid.x, b.level, mid.z);
			if (time - b.last_sound > 0.25) {
				b.last_sound = time;
				const float g = std::min(1.f, 0.3f + vel.length() / 5.f) * std::min(1.f, std::max(0.3f, b.deepest / 0.3f));
				shot(out, at, g, path->get_sound_exit_volume_db(), sc::splash_pitch(size) * (float)UtilityFunctions::randf_range(0.95, 1.05),
						unit_of(std::min(4.f, std::max(1.f, 1.5f * size))), range_of(70.f));
			}
			path->emit_signal("water_exited", n, at, vel.length());
		}
		if (b.contact.in && water) {
			b.level = level;
			b.deepest = std::max(b.deepest, level - bottom);
		}
		// wading: through the water, or the current past it
		float target = 0.f;
		if (b.contact.in && water) target = sc::wade_gain((hvel - Vector3(cx, 0.f, cz)).length(), level - bottom);
		b.wade_gain = approach(b.wade_gain, target, 6.f, p_delta);
		if (wade.is_null() || (b.wade_gain < QUIET && target <= 0.f)) {
			if (b.wade) wading--;
			free_player(b.wade);
			continue;
		}
		if (!player(b.wade)) {
			if (wading >= WADE_PLAYERS) continue;
			b.wade = make_player(wade, path, "RiverWade");
			wading++;
		}
		AudioStreamPlayer3D *p = player(b.wade);
		p->set_unit_size(unit_of(std::min(4.f, std::max(1.f, 1.5f * size))));
		p->set_max_distance(range_of(50.f));
		p->set_global_position(Vector3(mid.x, b.level, mid.z));
		p->set_pitch_scale(0.9f + 0.25f * b.wade_gain);
		set_gain(p, b.wade_gain, path->get_sound_wade_volume_db(), true);
	}
	for (auto it = bodies.begin(); it != bodies.end();) { // gone from the group or the scene
		if (it->second.seen == time) {
			++it;
			continue;
		}
		free_player(it->second.wade);
		it = bodies.erase(it);
	}
}

void RiverSound::tick(double p_delta, bool p_audible) {
	time += p_delta;
	if (!p_audible) {
		silence();
		return;
	}
	Node3D *ear = river_live::listener(path);
	const bool river = ensure_map(false);
	if (ear) {
		const Vector3 e = ear->get_global_position();
		if (river) {
			update_line(calm, sc::KIND_CALM, e, p_delta);
			update_line(rapids, sc::KIND_RAPIDS, e, p_delta);
			update_falls(e, p_delta);
		}
		update_markers(e, p_delta); // markers play even before the river's water is known
	}
	if (river) update_bodies(p_delta);
}
