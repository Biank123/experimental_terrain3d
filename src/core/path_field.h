// D3: road and river paths. Engine-free, unit-tested in tests/core_test.cpp.
//
// A path is a centre line sampled about every metre: position, target height of the centre, half width of the flat
// part and shoulder width. The field answers "how far is (x, z) from each path, and what height does that path want
// there", with a bucket grid so a long river costs only its nearby segments.
//
// Cross-section, for one path, at lateral distance d from the centre:
//   |d| <= half width        the path itself: target = centre height - depth * bank(|d| / half width)
//   ... + shoulder           blends from the path's edge height back to your terrain (smooth)
//   ... + slope_reach        P5: with bank_slope the shoulder widens where the height difference is large, so the
//                            ground beside the path is never steeper than the bank angle (a cut laid back, an
//                            embankment spread out), up to slope_reach metres further
// Paths are applied in order; where they overlap, the later one wins (road over river = a ford).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace sc {

inline float lut_sample(const std::vector<float> &p_lut, float p_t); // scatter_core.h
inline float smoothstep(float a, float b, float x);
inline float value_noise(uint64_t seed, float x, float y);

struct PathSample {
	float x = 0.f, z = 0.f;
	float y = 0.f; // target height of the centre line
	float hw = 2.f; // half width of the flat part
	float sh = 2.f; // shoulder width
	float dd = 0.f; // P8: extra depth here (m, a pool > 0, a riffle < 0), added to PathDef::depth
};

struct PathDef {
	std::vector<PathSample> s; // centre line, in order
	bool carve = true; // change the terrain height
	bool river = false; // rivers that overlap merge their channels (the deeper wins); anything else: the later wins
	float depth = 0.f; // m below the centre height at the middle (rivers); 0 = flat (roads)
	std::vector<float> bank; // cross profile: depth fraction from the centre (t = 0) to the edge (t = 1); empty = bowl
	float bank_slope = 0.f; // P5: tan(bank angle); 0 = off (the shoulder blend alone)
	float slope_reach = 0.f; // P5: metres beyond the shoulder the laid-back bank may reach
	// paint
	int center_tex[4] = { -1, -1, -1, -1 }, n_center = 0;
	int shoulder_tex[4] = { -1, -1, -1, -1 }, n_shoulder = 0;
	float paint_strength = 1.f;
	float shoulder_strength = 0.7f; // overlay blend of the shoulder textures
	float center_falloff = 1.5f; // m: the centre paint fades over this width around the path's edge
	float edge_noise = 0.3f; // m: the painted edges wobble
	float noise_scale = 4.f; // m: size of the edge wobbles
	float blend_noise = 0.f; // 0..1: the paint's strength varies by up to this much, so the ground shows through in places
	float mix_scale = 2.5f; // m: size of the patches when several textures are listed
	// scatter
	float clearance = 1.f; // m beyond the shoulder where scatter still thins out
	float edge_density = 0.f; // density multiplier at the path's edge (fades to 1 over shoulder + clearance)
	float edge_scale = 0.5f; // scale multiplier at the path's edge
	uint64_t seed = 0;

	float reach() const {
		float m = 0.f;
		for (const PathSample &p : s) m = std::max(m, p.hw + p.sh);
		return m + std::max(0.f, clearance) + std::max(0.f, edge_noise) + 0.5f * std::max(0.f, center_falloff) + extra_reach();
	}
	float extra_reach() const { return bank_slope > 0.f ? std::max(0.f, slope_reach) : 0.f; }
	float bank_at(float t) const {
		t = std::min(1.f, std::max(0.f, t));
		return bank.empty() ? 1.f - t * t : lut_sample(bank, t);
	}
};

// A flat-bottomed cross-section (a natural river bed): full depth to 70 % of the half width, then a smooth rise to the
// bank. On a flat bottom even thin water spreads across the whole width; in a bowl it runs down the middle.
inline std::vector<float> flat_bed_profile(int p_samples = 64) {
	std::vector<float> lut(std::max(2, p_samples));
	for (size_t k = 0; k < lut.size(); k++) {
		const float t = (float)k / (float)(lut.size() - 1);
		const float u = std::min(1.f, std::max(0.f, (t - 0.7f) / 0.3f));
		lut[k] = 1.f - u * u * (3.f - 2.f * u);
	}
	return lut;
}

// D3 "follow terrain, smoothed": moving average over p_window samples on each side, so the path does not copy every
// bump. Ends use the samples that exist.
inline void smooth_heights(std::vector<float> &r_y, int p_window) {
	if (p_window <= 0 || r_y.size() < 3) return;
	const int n = (int)r_y.size();
	std::vector<double> pre(n + 1, 0.0);
	for (int i = 0; i < n; i++) pre[i + 1] = pre[i] + r_y[i];
	std::vector<float> out(n);
	for (int i = 0; i < n; i++) {
		const int a = std::max(0, i - p_window), b = std::min(n - 1, i + p_window);
		out[i] = (float)((pre[b + 1] - pre[a]) / (b - a + 1));
	}
	r_y.swap(out);
}

// D3 rivers: water never flows uphill. The centre height never rises along the path (from its first point).
inline void make_downhill(std::vector<float> &r_y) {
	for (size_t i = 1; i < r_y.size(); i++) r_y[i] = std::min(r_y[i], r_y[i - 1]);
}

// P5: the smoothed centre never goes more than p_max_cut below the ground it was taken from, so on steep ground the
// path follows the slope (rapids) instead of cutting a trench into it. p_ground: the unsmoothed ground per sample (NaN =
// unknown, left alone). The clamp is eased in over a few samples so it leaves no kink.
inline void limit_cut(std::vector<float> &r_y, const std::vector<float> &p_ground, float p_max_cut) {
	if (p_max_cut < 0.f || r_y.size() != p_ground.size()) return;
	auto clamp_up = [&]() {
		for (size_t i = 0; i < r_y.size(); i++)
			if (std::isfinite(p_ground[i])) r_y[i] = std::max(r_y[i], p_ground[i] - p_max_cut);
	};
	clamp_up();
	smooth_heights(r_y, 2);
	clamp_up(); // smoothing may pull a sample back under the limit
}

// P5: on steep stretches a river runs narrower (rapids). Width factor per sample = 1 / (1 + p_amount x 2 x grade),
// grade = rise over run of the centre line (from its neighbours, averaged over +-p_window samples so single bumps don't
// pinch it), so p_amount 1 and a 25 % grade make it two thirds as wide.
inline std::vector<float> steep_width_factors(const std::vector<float> &p_x, const std::vector<float> &p_y, const std::vector<float> &p_z, float p_amount, int p_window = 3) {
	const int n = (int)p_x.size();
	std::vector<float> f(n, 1.f);
	if (p_amount <= 0.f || n < 3 || (int)p_y.size() != n || (int)p_z.size() != n) return f;
	std::vector<float> g(n, 0.f);
	for (int i = 0; i < n; i++) {
		const int a = std::max(0, i - 1), b = std::min(n - 1, i + 1);
		const float run = std::sqrt((p_x[b] - p_x[a]) * (p_x[b] - p_x[a]) + (p_z[b] - p_z[a]) * (p_z[b] - p_z[a]));
		g[i] = run > 1e-4f ? std::fabs(p_y[b] - p_y[a]) / run : 0.f;
	}
	smooth_heights(g, p_window);
	for (int i = 0; i < n; i++) f[i] = 1.f / (1.f + p_amount * 2.f * g[i]);
	return f;
}

struct PathHit {
	int path = -1;
	float d = 0.f; // lateral distance from the centre line (>= 0)
	float y = 0.f, hw = 0.f, sh = 0.f; // interpolated at the nearest point
	float dd = 0.f; // P8: extra depth, interpolated
	float along = 0.f; // 0..1 along the path
};

struct PathField {
	std::vector<PathDef> paths;
	float bucket = 8.f;
	std::unordered_map<uint64_t, std::vector<std::pair<int, int>>> grid; // bucket -> (path, segment)

	static uint64_t key(int bx, int bz) { return ((uint64_t)(uint32_t)bx << 32) | (uint32_t)bz; }
	bool empty() const { return paths.empty(); }

	void build() {
		grid.clear();
		for (int p = 0; p < (int)paths.size(); p++) {
			const PathDef &P = paths[p];
			const float r = P.reach();
			for (int i = 0; i + 1 < (int)P.s.size(); i++) {
				const PathSample &a = P.s[i], &b = P.s[i + 1];
				const int bx0 = (int)std::floor((std::min(a.x, b.x) - r) / bucket), bx1 = (int)std::floor((std::max(a.x, b.x) + r) / bucket);
				const int bz0 = (int)std::floor((std::min(a.z, b.z) - r) / bucket), bz1 = (int)std::floor((std::max(a.z, b.z) + r) / bucket);
				for (int bz = bz0; bz <= bz1; bz++)
					for (int bx = bx0; bx <= bx1; bx++) grid[key(bx, bz)].push_back({ p, i });
			}
		}
	}

	// The nearest point of every path within its reach of (x, z), in path order.
	void query(float x, float z, std::vector<PathHit> &r_out) const {
		r_out.clear();
		if (paths.empty()) return;
		auto it = grid.find(key((int)std::floor(x / bucket), (int)std::floor(z / bucket)));
		if (it == grid.end()) return;
		for (const auto &ps : it->second) {
			const PathDef &P = paths[ps.first];
			const PathSample &a = P.s[ps.second], &b = P.s[ps.second + 1];
			const float vx = b.x - a.x, vz = b.z - a.z;
			const float len2 = vx * vx + vz * vz;
			float u = len2 > 1e-12f ? ((x - a.x) * vx + (z - a.z) * vz) / len2 : 0.f;
			u = std::min(1.f, std::max(0.f, u));
			const float px = a.x + vx * u, pz = a.z + vz * u;
			const float d = std::sqrt((x - px) * (x - px) + (z - pz) * (z - pz));
			const float hw = a.hw + (b.hw - a.hw) * u, sh = a.sh + (b.sh - a.sh) * u;
			if (d > hw + sh + P.clearance + P.edge_noise + P.extra_reach()) continue;
			PathHit *h = nullptr;
			for (PathHit &e : r_out)
				if (e.path == ps.first) h = &e;
			if (h && h->d <= d) continue;
			if (!h) {
				r_out.push_back(PathHit());
				h = &r_out.back();
				h->path = ps.first;
			}
			h->d = d;
			h->y = a.y + (b.y - a.y) * u;
			h->hw = hw;
			h->sh = sh;
			h->dd = a.dd + (b.dd - a.dd) * u;
			h->along = P.s.size() > 1 ? (ps.second + u) / (float)(P.s.size() - 1) : 0.f;
		}
		std::sort(r_out.begin(), r_out.end(), [](const PathHit &l, const PathHit &r) { return l.path < r.path; });
	}

	// Height change at (x, z) over terrain height p_base. Later paths win where they overlap.
	float carve(float x, float z, float p_base, std::vector<PathHit> &r_tmp) const {
		query(x, z, r_tmp);
		float h = p_base;
		// one path's cross-section over ground p_h
		auto one = [&](const PathHit &e, const PathDef &P, float p_h) {
			if (e.d >= e.hw + e.sh + P.extra_reach()) return p_h;
			if (e.d <= e.hw) return e.y - (P.depth + e.dd) * P.bank_at(e.hw > 1e-6f ? e.d / e.hw : 0.f); // P8: + this point's depth
			const float edge = e.y - (P.depth + e.dd) * P.bank_at(1.f); // height at the path's edge
			float sh = e.sh;
			if (P.bank_slope > 0.f) {
				// P5: the shoulder's steepest point (a smoothstep: 1.5 x height / width) no steeper than the bank angle, so
				// a deep cut is laid back and an embankment spreads its foot out, both still soft
				sh = std::min(e.sh + P.extra_reach(), std::max(e.sh, 1.5f * std::fabs(p_h - edge) / P.bank_slope));
			}
			if (e.d >= e.hw + sh) return p_h;
			const float w = 1.f - smoothstep(e.hw, e.hw + sh, e.d);
			return p_h + (edge - p_h) * w;
		};
		// rivers that meet merge: each cuts the same ground and the deepest cut wins, so a tributary joins the main channel
		// instead of filling it in; a road over a river (later in order) still wins: a ford
		bool in_rivers = false;
		float river_ground = p_base;
		for (const PathHit &e : r_tmp) {
			const PathDef &P = paths[e.path];
			if (!P.carve) continue;
			if (P.river) {
				if (!in_rivers) {
					river_ground = h;
					in_rivers = true;
					h = one(e, P, river_ground);
				} else {
					h = std::min(h, one(e, P, river_ground));
				}
			} else {
				h = one(e, P, h);
				in_rivers = false;
			}
		}
		return h - p_base;
	}

	// Paint at (x, z): texture id (-1 = none) and blend. Centre textures on the path, fading out over center_falloff
	// around its edge, shoulder textures beside it; edges wobble (edge_noise / noise_scale), the strength varies
	// (blend_noise), several textures form patches (mix_scale).
	void paint(float x, float z, int &r_tex, float &r_w, std::vector<PathHit> &r_tmp) const {
		query(x, z, r_tmp);
		r_tex = -1;
		r_w = 0.f;
		for (const PathHit &e : r_tmp) {
			const PathDef &P = paths[e.path];
			if (P.n_center == 0 && P.n_shoulder == 0) continue;
			const float ns = std::max(0.1f, P.noise_scale);
			const float n = P.edge_noise > 0.f ? P.edge_noise * (2.f * value_noise(P.seed ^ 0xED6Eull, x / ns, z / ns) - 1.f) : 0.f;
			const float d = std::max(0.f, e.d + n);
			auto pick = [&](const int *ids, int count) {
				const float ms = std::max(0.1f, P.mix_scale);
				const float m = value_noise(P.seed ^ 0x9A7Cull, x / ms, z / ms);
				return ids[std::min(count - 1, (int)(std::min(0.9999f, std::max(0.f, (m - 0.5f) * 1.8f + 0.5f)) * count))];
			};
			int tex = -1;
			float w = 0.f;
			if (P.n_center > 0) {
				const float cf = std::max(0.01f, P.center_falloff);
				w = (1.f - smoothstep(e.hw - 0.5f * cf, e.hw + 0.5f * cf, d)) * std::min(1.f, std::max(0.f, P.paint_strength));
				if (w > 0.f) tex = pick(P.center_tex, P.n_center);
			}
			if (P.n_shoulder > 0 && d < e.hw + e.sh) {
				const float ws = (d < e.hw ? 1.f : 1.f - smoothstep(e.hw, e.hw + e.sh, d)) * std::min(1.f, std::max(0.f, P.shoulder_strength));
				if (tex < 0 || ws > w) {
					tex = pick(P.shoulder_tex, P.n_shoulder);
					w = ws;
				}
			}
			if (tex < 0 || w <= 0.f) continue;
			if (P.blend_noise > 0.f) w *= 1.f - std::min(1.f, P.blend_noise) * value_noise(P.seed ^ 0xB1E4Dull, x / (0.5f * ns), z / (0.5f * ns));
			if (w >= r_w * 0.999f || w > 0.5f) { // later wins where it paints with some strength
				r_tex = tex;
				r_w = w;
			}
		}
	}
};

} // namespace sc
