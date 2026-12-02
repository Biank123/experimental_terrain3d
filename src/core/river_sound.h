// River sound: what the water does along a river, for its sound. Engine-free, unit-tested in tests/core_test.cpp.
//
// A river is heard as a line, not a point: along it the water is calm (a soft babble), rapids (white water) or falls.
// Each kind is played by one sound that sits at the loudest point of that kind for the listener (river_sound.cpp), so a
// river of any length costs a few players and never sounds like one speaker. Falls are points of their own.
//
// The kind comes from the flow: the speed by Manning (v = d^(2/3) sqrt(S) / n, from the water's depth and the slope of
// its surface), and white water where the Froude number (v / sqrt(g d)) nears 1 or the bed is steep (over about 2 %,
// stones break the surface). Falls are steep drops of the surface.
//
// Bodies in the water (RiverContact): entering and leaving, with a little hysteresis so bobbing on the surface doesn't
// splash every frame, and loudness from how fast and how big they are.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "river_sim.h"

namespace sc {

struct RiverSoundSample {
	float x = 0.f, z = 0.f; // centre
	float nx = 0.f, nz = 1.f; // unit normal to the left (the flow runs along (nz, -nx), the drawing direction)
	float hw = 1.f; // half width
	float edge = 1.f; // m from the centre to the highest bank (the farther side): beyond it is no water of this river
	float bed = 0.f, level = 0.f; // carved centre, water surface
	float v = 0.f; // current at the centre, m/s
	float froude = 0.f;
	float rapids = 0.f; // 0..1: how much of it is white water
	float calm_gain = 0.f, rapids_gain = 0.f; // 0..1: how loud each kind is here
};

// What the user set for a stretch (TerrainPath point sound modes, per sample): automatic, or one kind, or nothing.
enum RiverSoundMode { SOUND_AUTO = 0, SOUND_CALM = 1, SOUND_RAPIDS = 2, SOUND_FALL = 3, SOUND_SILENT = 4 };
enum RiverSoundKind { KIND_CALM = 0, KIND_RAPIDS = 1, KIND_FALL = 2 };

// The automatic size (m: within it a sound is at full loudness, it carries further the larger) and range (m: beyond it,
// silent) of a kind. p_scale: the river's mean half width for calm and rapids, the fall's height for a fall.
inline void river_sound_reach(int p_kind, float p_scale, float &r_size, float &r_range) {
	if (p_kind == KIND_CALM) {
		r_size = std::min(10.f, std::max(2.f, p_scale));
		r_range = 80.f + 4.f * p_scale;
	} else if (p_kind == KIND_RAPIDS) {
		r_size = std::min(20.f, std::max(3.f, 1.5f * p_scale));
		r_range = 150.f + 6.f * p_scale;
	} else {
		const float h = std::min(10.f, std::max(0.f, p_scale));
		r_size = std::min(25.f, 2.f + 1.5f * h);
		r_range = 100.f + 30.f * h;
	}
}

struct RiverSoundFall {
	float x = 0.f, y = 0.f, z = 0.f; // the foot (where the water lands)
	float height = 0.f; // m
	float nx = 0.f, nz = 1.f; // the river's normal there (to the left)
};

struct RiverSoundMap {
	std::vector<RiverSoundSample> s;
	std::vector<RiverSoundFall> falls;
	float spacing = 1.f;

	bool empty() const { return s.size() < 2; }

	// p_samples: x, z, nx, nz, hw, edge, bed and level set (about 1 m apart). p_manning <= 0: natural roughness from the
	// slope and depth. p_speed: the current's multiplier per sample (may be empty). p_modes: RiverSoundMode per sample
	// (may be empty: all automatic). p_fall_heights: per sample, the height a Fall stretch gets when its own drop is
	// smaller (<= 0: 2 m).
	void build(std::vector<RiverSoundSample> p_samples, float p_manning, const std::vector<float> &p_speed = std::vector<float>(),
			const std::vector<int> &p_modes = std::vector<int>(), const std::vector<float> &p_fall_heights = std::vector<float>()) {
		s = std::move(p_samples);
		falls.clear();
		const int n = (int)s.size();
		if (n < 2) return;
		float len = 0.f;
		for (int i = 1; i < n; i++) len += std::hypot(s[i].x - s[i - 1].x, s[i].z - s[i - 1].z);
		spacing = std::max(0.05f, len / (float)(n - 1));
		// falls: runs where the surface drops steeply (over 30 %), their whole drop at the foot. A cascade often comes as a
		// staircase (a step, a metre of pool, a step): ledges up to 2 samples long don't split it.
		std::vector<uint8_t> in_fall(n, 0);
		auto steep = [&](int q) { return q + 1 < n && std::fabs(s[q + 1].level - s[q].level) >= 0.3f * spacing; };
		for (int i = 0; i + 1 < n;) {
			if (!steep(i)) {
				i++;
				continue;
			}
			int j = i;
			for (;;) {
				while (steep(j)) j++;
				if (steep(j + 1)) j += 1;
				else if (steep(j + 2)) j += 2;
				else break;
			}
			const float drop = std::fabs(s[j].level - s[i].level);
			if (drop >= 0.4f) {
				const int foot = s[j].level < s[i].level ? j : i;
				falls.push_back({ s[foot].x, s[foot].level, s[foot].z, drop, s[foot].nx, s[foot].nz });
				for (int q = i; q <= j; q++) in_fall[q] = 1;
			}
			i = j + 1;
		}
		for (int i = 0; i < n; i++) {
			RiverSoundSample &q = s[i];
			const int a = std::max(0, i - 3), b = std::min(n - 1, i + 3);
			const float slope = std::min(0.5f, std::max(3e-4f, std::fabs(s[a].level - s[b].level) / std::max(spacing, (float)(b - a) * spacing)));
			const float d = std::min(10.f, std::max(0.05f, q.level - q.bed));
			const float mn = p_manning > 0.f ? p_manning : RiverSim::natural_roughness(slope, d);
			const float mul = i < (int)p_speed.size() && p_speed[i] >= 0.f ? p_speed[i] : 1.f;
			q.v = std::min(8.f, std::pow(d, 2.f / 3.f) * std::sqrt(slope) / mn * mul);
			q.froude = q.v / std::sqrt(9.81f * d);
			// white water: a fast, shallow flow, or a steep bed (over a few %, the stones break the surface even when the
			// mean flow is slower: riffles, step pools)
			q.rapids = in_fall[i] ? 1.f : std::max(step01(0.4f, 0.8f, q.froude), step01(0.012f, 0.04f, slope));
			q.calm_gain = std::min(1.f, 0.3f + 0.45f * q.v);
			q.rapids_gain = std::min(1.f, 0.55f + 0.15f * q.v);
		}
		if (p_modes.empty()) return;
		// the user's stretches: a kind of their own, or silent; automatic falls only on automatic stretches
		auto mode = [&](int i) { return i < (int)p_modes.size() ? p_modes[i] : (int)SOUND_AUTO; };
		auto sample_of = [&](const RiverSoundFall &f) {
			int best = 0;
			float bd = 1e30f;
			for (int i = 0; i < n; i++) {
				const float d = (s[i].x - f.x) * (s[i].x - f.x) + (s[i].z - f.z) * (s[i].z - f.z);
				if (d < bd) {
					bd = d;
					best = i;
				}
			}
			return best;
		};
		falls.erase(std::remove_if(falls.begin(), falls.end(), [&](const RiverSoundFall &f) { return mode(sample_of(f)) != SOUND_AUTO; }), falls.end());
		for (int i = 0; i < n;) {
			const int m = mode(i);
			if (m != SOUND_FALL) {
				RiverSoundSample &q = s[i];
				if (m == SOUND_CALM) q.rapids = 0.f;
				if (m == SOUND_RAPIDS) q.rapids = 1.f;
				if (m == SOUND_SILENT) q.calm_gain = q.rapids_gain = 0.f;
				i++;
				continue;
			}
			int j = i; // a Fall stretch: white water along it, one fall at its lowest point, as tall as it drops
			while (j + 1 < n && mode(j + 1) == SOUND_FALL) j++;
			int foot = i;
			float hi = -1e30f, set = 0.f;
			for (int q = std::max(0, i - 1); q <= std::min(n - 1, j + 1); q++) {
				hi = std::max(hi, s[q].level);
				if (s[q].level < s[foot].level) foot = q;
			}
			for (int q = i; q <= j; q++) {
				s[q].rapids = 1.f;
				if (q < (int)p_fall_heights.size()) set = std::max(set, p_fall_heights[q]);
			}
			falls.push_back({ s[foot].x, s[foot].level, s[foot].z, std::max(hi - s[foot].level, set > 0.f ? set : 2.f), s[foot].nx, s[foot].nz });
			i = j + 1;
		}
	}

	// The sample nearest to (x, z); -1 when empty.
	int nearest(float x, float z) const {
		int best = -1;
		float bd = 1e30f;
		for (int i = 0; i < (int)s.size(); i++) {
			const float d = (s[i].x - x) * (s[i].x - x) + (s[i].z - z) * (s[i].z - z);
			if (d < bd) {
				bd = d;
				best = i;
			}
		}
		return best;
	}

	// The water at (x, z) with ground height p_ground: false when this river has none there. r_cx / r_cz: the current
	// (slower toward the banks), p_upstream: the river flows against its drawing direction.
	bool water_at(float x, float z, float p_ground, float &r_level, float &r_depth, float &r_cx, float &r_cz, bool p_upstream = false) const {
		const int i = nearest(x, z);
		if (i < 0) return false;
		const RiverSoundSample &q = s[i];
		const float dx = x - q.x, dz = z - q.z;
		const float tx = q.nz, tz = -q.nx;
		const float along = dx * tx + dz * tz, lat = dx * q.nx + dz * q.nz;
		const bool end = i == 0 || i == (int)s.size() - 1;
		if ((end && std::fabs(along) > 0.75f * spacing) || std::fabs(lat) > q.edge + 0.5f || p_ground >= q.level) return false;
		r_level = q.level;
		r_depth = q.level - p_ground;
		const float t = lat / std::max(0.5f, q.hw);
		const float v = q.v * std::max(0.2f, 1.f - t * t) * (p_upstream ? -1.f : 1.f);
		r_cx = tx * v;
		r_cz = tz * v;
		return true;
	}

	// The loudest point of a kind (0 calm, 1 rapids) for a listener at (x, y, z): the sample whose gain over the distance
	// is largest (p_unit: metres within which it is at full loudness). r_gain: that sample's gain. -1 when none is heard.
	int loudest(int p_kind, float x, float y, float z, float p_unit, float &r_gain) const {
		int best = -1;
		float bs = 0.f;
		r_gain = 0.f;
		for (int i = 0; i < (int)s.size(); i++) {
			const RiverSoundSample &q = s[i];
			const float g = p_kind == 0 ? (1.f - q.rapids) * q.calm_gain : q.rapids * q.rapids_gain;
			if (g < 0.05f) continue;
			const float d = std::sqrt((q.x - x) * (q.x - x) + (q.level - y) * (q.level - y) + (q.z - z) * (q.z - z));
			const float sc = g / std::max(1.f, d / p_unit);
			if (sc > bs) {
				bs = sc;
				best = i;
				r_gain = g;
			}
		}
		return best;
	}

	static float step01(float a, float b, float x) {
		const float t = std::min(1.f, std::max(0.f, (x - a) / (b - a)));
		return t * t * (3.f - 2.f * t);
	}
};

// A body and the water: entered / left, with hysteresis (in at 3 cm under the surface, out at 5 cm above it, or off the
// water). The first look only notes where it is: something that starts in the water doesn't splash.
struct RiverContact {
	enum Event { NONE, ENTERED, LEFT };
	bool in = false, known = false;
	double changed = -1e9; // when it last went in or out
	Event step(bool p_water_here, float p_bottom, float p_level, double p_now) {
		const float under = p_level - p_bottom;
		const bool now = in ? (p_water_here && under > -0.05f) : (p_water_here && under > 0.03f);
		if (!known) {
			known = true;
			in = now;
			return NONE;
		}
		if (now == in) return NONE;
		in = now;
		changed = p_now;
		return now ? ENTERED : LEFT;
	}
};

// Loudness 0..1 of a splash: a fall into the water counts fully, running in a third; a bigger body is louder (p_size:
// the cube root of its volume, m). Below about 0.4 m/s it is no splash, it just wades in.
inline float splash_gain(float p_down_speed, float p_side_speed, float p_size) {
	const float impact = std::max(0.f, p_down_speed) + 0.33f * std::max(0.f, p_side_speed);
	if (impact < 0.4f) return 0.f;
	const float size = std::min(1.6f, std::max(0.4f, p_size / 0.8f));
	return std::min(1.f, impact / 7.f * size + 0.08f);
}

// Pitch of a splash: bigger bodies sound lower.
inline float splash_pitch(float p_size) {
	return std::min(1.5f, std::max(0.7f, 1.1f * std::pow(std::max(0.1f, p_size / 0.8f), -0.35f)));
}

// Loudness 0..1 of wading: the speed through the water (the current counts: standing in a fast river is heard) and
// how deep the body is in it.
inline float wade_gain(float p_rel_speed, float p_submerged) {
	return std::min(1.f, p_rel_speed / 2.5f) * std::min(1.f, std::max(0.25f, p_submerged / 0.4f));
}

} // namespace sc
