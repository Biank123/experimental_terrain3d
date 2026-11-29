// P7: Shape river. Engine-free, unit-tested in tests/core_test.cpp.
//
// From a rough line drawn from the spring to the mouth, make a natural river course:
//   1. route: the line slides sideways onto the valley floor (the lowest ground within reach of your line), smoothed so
//      it doesn't zig-zag; follow_valley balances "the terrain decides" against "my line decides";
//   2. size: hydraulic geometry from the discharge Q: width from Lacey's regime rule (4.8 x sqrt(Q) m), water depth
//      from Manning's equation for that width and the local slope, so steep stretches are shallow and fast, flat ones
//      deep and slow;
//   3. meander: where the ground is flat the course swings with a wavelength of about 11 channel widths (what natural
//      rivers do), but only as far as the ground beside it stays low; pools on the outside of bends, riffles between;
//   4. points: the course is cut into points, a quarter wavelength apart in meanders (apex and crossing), wider on
//      straights; pinned positions are always points, exactly where they were.
// Everything is a pure function of the ground, the line, the pins and the settings.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

namespace sc {

struct ShapeParams {
	float follow_valley = 0.7f; // 0 = keep my line, 1 = the lowest ground decides
	float search = 20.f; // m: how far the river may move from the line
	float meander = 0.5f; // 0 = straight, 1 = strong bends
	float discharge = 3.f; // m3/s
	float manning = 0.035f; // roughness of a natural channel
	float freeboard = 0.3f; // m between the water and the bank top
	uint64_t seed = 1;
};

struct ShapeResult {
	std::vector<float> x, z; // the course, evenly sampled from spring to mouth
	std::vector<float> dd; // per sample: extra depth (deeper where flatter, pools in bends, riffles between)
	std::vector<int> points; // sample indices that become the path's points (first and last included)
	std::vector<int> pinned; // for each point: 1 if it is a pin
	float width = 4.f; // channel width (m)
	float water_depth = 1.f; // mean water depth (m)
	float spacing = 1.f; // m between samples
	float rise = 0.f; // m the ground rises along the course somewhere (0 = always down or flat)
	float cut_needed = 0.f; // m: the deepest cut below the ground a bed that always goes down needs (a gorge through rises)
	bool ok = false;
};

using GroundFn = std::function<float(float, float)>; // height at world (x, z); NaN off the terrain

namespace shape_detail {

inline float poly_length(const std::vector<float> &x, const std::vector<float> &z) {
	float l = 0.f;
	for (size_t i = 1; i < x.size(); i++) l += std::sqrt((x[i] - x[i - 1]) * (x[i] - x[i - 1]) + (z[i] - z[i - 1]) * (z[i] - z[i - 1]));
	return l;
}

// Evenly spaced resample (ends kept), carrying extra per-sample channels along.
inline void resample(std::vector<float> &x, std::vector<float> &z, float ds, std::vector<std::vector<float> *> extra = {}) {
	const int n = (int)x.size();
	if (n < 2) return;
	std::vector<float> acc(n, 0.f);
	for (int i = 1; i < n; i++) acc[i] = acc[i - 1] + std::sqrt((x[i] - x[i - 1]) * (x[i] - x[i - 1]) + (z[i] - z[i - 1]) * (z[i] - z[i - 1]));
	const float len = acc[n - 1];
	const int m = std::max(2, (int)std::lround(len / std::max(0.1f, ds)) + 1);
	std::vector<float> nx(m), nz(m);
	std::vector<std::vector<float>> ne(extra.size(), std::vector<float>(m));
	int seg = 0;
	for (int k = 0; k < m; k++) {
		const float d = len * (float)k / (float)(m - 1);
		while (seg < n - 2 && acc[seg + 1] < d) seg++;
		const float span = acc[seg + 1] - acc[seg];
		const float u = span > 1e-6f ? std::min(1.f, std::max(0.f, (d - acc[seg]) / span)) : 0.f;
		nx[k] = x[seg] + (x[seg + 1] - x[seg]) * u;
		nz[k] = z[seg] + (z[seg + 1] - z[seg]) * u;
		for (size_t e = 0; e < extra.size(); e++) ne[e][k] = (*extra[e])[seg] + ((*extra[e])[seg + 1] - (*extra[e])[seg]) * u;
	}
	x.swap(nx);
	z.swap(nz);
	for (size_t e = 0; e < extra.size(); e++) extra[e]->swap(ne[e]);
}

inline void normals(const std::vector<float> &x, const std::vector<float> &z, std::vector<float> &r_nx, std::vector<float> &r_nz) {
	const int n = (int)x.size();
	r_nx.assign(n, 0.f);
	r_nz.assign(n, 1.f);
	for (int i = 0; i < n; i++) {
		const int a = std::max(0, i - 1), b = std::min(n - 1, i + 1);
		float dx = x[b] - x[a], dz = z[b] - z[a];
		const float l = std::sqrt(dx * dx + dz * dz);
		if (l < 1e-6f) continue;
		dx /= l;
		dz /= l;
		r_nx[i] = -dz; // left
		r_nz[i] = dx;
	}
}

// Moving average over +-w samples; samples with p_lock set keep their value and anchor their neighbours.
inline void smooth(std::vector<float> &v, int w, const std::vector<uint8_t> &p_lock) {
	if (w <= 0 || v.size() < 3) return;
	const int n = (int)v.size();
	std::vector<float> o(n);
	for (int i = 0; i < n; i++) {
		if (p_lock[i]) {
			o[i] = v[i];
			continue;
		}
		float s = 0.f;
		int c = 0;
		for (int k = std::max(0, i - w); k <= std::min(n - 1, i + w); k++, c++) s += v[k];
		o[i] = s / (float)c;
	}
	v.swap(o);
}

// Distance from (px, pz) to the polyline (gx, gz).
inline float dist_to_line(const std::vector<float> &gx, const std::vector<float> &gz, float px, float pz) {
	float best = 1e30f;
	for (size_t i = 0; i + 1 < gx.size(); i++) {
		const float vx = gx[i + 1] - gx[i], vz = gz[i + 1] - gz[i];
		const float l2 = vx * vx + vz * vz;
		float t = l2 > 1e-12f ? ((px - gx[i]) * vx + (pz - gz[i]) * vz) / l2 : 0.f;
		t = std::min(1.f, std::max(0.f, t));
		const float dx = px - (gx[i] + vx * t), dz = pz - (gz[i] + vz * t);
		best = std::min(best, dx * dx + dz * dz);
	}
	return std::sqrt(best);
}

inline uint64_t mix(uint64_t x) {
	x += 0x9E3779B97F4A7C15ull;
	x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
	x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
	return x ^ (x >> 31);
}
inline float noise1(uint64_t seed, float t) { // smooth 0..1
	const float f = std::floor(t);
	const int64_t i = (int64_t)f;
	auto knot = [&](int64_t k) { return (float)(mix(seed ^ (uint64_t)k * 0xD1B54A32D192ED03ull) >> 40) / (float)(1ull << 24); };
	float u = t - f;
	u = u * u * (3.f - 2.f * u);
	return knot(i) + (knot(i + 1) - knot(i)) * u;
}

} // namespace shape_detail

// Lacey's regime width for a discharge (m3/s), metres.
inline float regime_width(float p_q) { return 4.8f * std::sqrt(std::max(0.01f, p_q)); }
// Manning's normal depth of a wide rectangular channel: Q = (1/n) W d^(5/3) S^(1/2).
inline float normal_depth(float p_q, float p_width, float p_slope, float p_n) {
	return std::pow(p_q * p_n / (std::max(0.1f, p_width) * std::sqrt(std::max(5e-4f, p_slope))), 0.6f);
}

// p_gx / p_gz: the rough line (any spacing, spring first). p_pin_x / p_pin_z: positions that must stay (they should lie
// on or near the line). p_ground: the terrain without this river's own carve.
inline ShapeResult shape_river(std::vector<float> p_gx, std::vector<float> p_gz, const std::vector<float> &p_pin_x, const std::vector<float> &p_pin_z,
		const GroundFn &p_ground, const ShapeParams &p) {
	using namespace shape_detail;
	ShapeResult r;
	if (p_gx.size() < 2 || p_gx.size() != p_gz.size()) return r;
	const float W = regime_width(p.discharge);
	r.width = W;
	const float ds = std::min(4.f, std::max(1.f, W / 3.f));
	r.spacing = ds;
	resample(p_gx, p_gz, ds);
	const std::vector<float> guide_x = p_gx, guide_z = p_gz;
	std::vector<float> x = p_gx, z = p_gz;
	auto ground = [&](float px, float pz) {
		const float h = p_ground(px, pz);
		return std::isfinite(h) ? h : 1e9f;
	};
	auto lock_mask = [&](const std::vector<float> &lx, const std::vector<float> &lz) {
		std::vector<uint8_t> lock(lx.size(), 0);
		lock.front() = lock.back() = 1;
		for (size_t k = 0; k < p_pin_x.size(); k++) {
			float best = 1e30f;
			int bi = -1;
			for (size_t i = 0; i < lx.size(); i++) {
				const float d = (lx[i] - p_pin_x[k]) * (lx[i] - p_pin_x[k]) + (lz[i] - p_pin_z[k]) * (lz[i] - p_pin_z[k]);
				if (d < best) {
					best = d;
					bi = (int)i;
				}
			}
			if (bi >= 0) lock[bi] = 1; // (snap_pins moves the sample onto the pin)
		}
		return lock;
	};
	auto snap_pins = [&](std::vector<float> &lx, std::vector<float> &lz, const std::vector<uint8_t> &lock) {
		for (size_t k = 0; k < p_pin_x.size(); k++) {
			float best = 1e30f;
			int bi = -1;
			for (size_t i = 0; i < lx.size(); i++) {
				if (!lock[i]) continue;
				const float d = (lx[i] - p_pin_x[k]) * (lx[i] - p_pin_x[k]) + (lz[i] - p_pin_z[k]) * (lz[i] - p_pin_z[k]);
				if (d < best) {
					best = d;
					bi = (int)i;
				}
			}
			if (bi >= 0) {
				lx[bi] = p_pin_x[k];
				lz[bi] = p_pin_z[k];
			}
		}
	};

	// 1. route: onto the valley floor, near my line
	const float f = std::min(1.f, std::max(0.f, p.follow_valley));
	const float R = std::max(0.f, p.search);
	if (f > 0.f && R > 0.5f) {
		const float lambda = (1.f - f) * 4.f / std::max(1.f, R * R); // at the edge of the search: (1 - f) x 4 m of height
		const int smooth_w = std::max(2, (int)std::lround(1.5f * W / ds) + 2);
		for (int it = 0; it < 3; it++) {
			std::vector<uint8_t> lock = lock_mask(x, z);
			std::vector<float> nx, nz;
			normals(x, z, nx, nz);
			const int n = (int)x.size();
			std::vector<float> off(n, 0.f);
			for (int i = 0; i < n; i++) {
				if (lock[i]) continue;
				float best = 1e30f, bt = 0.f;
				for (float t = -R; t <= R + 1e-3f; t += 0.5f) {
					const float px = x[i] + nx[i] * t, pz = z[i] + nz[i] * t;
					const float g = dist_to_line(guide_x, guide_z, px, pz);
					if (g > R) continue;
					const float sc = ground(px, pz) + lambda * g * g;
					if (sc < best) {
						best = sc;
						bt = t;
					}
				}
				off[i] = bt;
			}
			smooth(off, smooth_w, lock);
			smooth(off, smooth_w, lock); // twice: a smooth swing, not a staircase
			for (int i = 0; i < n; i++) {
				x[i] += nx[i] * off[i];
				z[i] += nz[i] * off[i];
			}
			resample(x, z, ds);
			snap_pins(x, z, lock_mask(x, z));
		}
	}

	// 2. size: the slope along the course (smoothed ground, never rising) and the water depth from it
	int n = (int)x.size();
	std::vector<float> gh(n);
	for (int i = 0; i < n; i++) gh[i] = ground(x[i], z[i]);
	for (int i = 0; i < n; i++)
		if (gh[i] > 1e8f) gh[i] = i > 0 ? gh[i - 1] : 0.f; // off the terrain: carry the last height
	{
		const std::vector<float> raw = gh;
		std::vector<uint8_t> none(n, 0);
		smooth(gh, std::max(1, (int)std::lround(10.f / ds)), none);
		float low = gh[0];
		for (int i = 0; i < n; i++) {
			r.rise = std::max(r.rise, raw[i] - low - 2.f > 0.f ? raw[i] - low : 0.f);
			low = std::min(low, gh[i]);
			gh[i] = low; // water goes down
		}
	}
	const int k = std::max(1, (int)std::lround(10.f / ds));
	std::vector<float> slope(n), depth(n);
	float dmean = 0.f;
	for (int i = 0; i < n; i++) {
		const int a = std::max(0, i - k), b = std::min(n - 1, i + k);
		slope[i] = std::max(5e-4f, (gh[a] - gh[b]) / std::max(ds, (b - a) * ds));
		depth[i] = std::min(4.f, std::max(0.15f, normal_depth(p.discharge, W, slope[i], p.manning)));
		dmean += depth[i];
	}
	dmean /= (float)n;
	r.water_depth = dmean;

	// 3. meander where it's flat, as far as the ground beside it stays low; pools and riffles
	std::vector<float> dd(n);
	for (int i = 0; i < n; i++) dd[i] = depth[i] - dmean; // flatter = deeper
	const float mea = std::min(1.f, std::max(0.f, p.meander));
	if (mea > 0.01f && n > 8) {
		const float wavelength = 11.f * W;
		std::vector<float> nx, nz;
		normals(x, z, nx, nz);
		const std::vector<uint8_t> lock = lock_mask(x, z);
		std::vector<float> amp(n), phase(n), m(n);
		float s = 0.f;
		const uint64_t seed = mix(p.seed);
		const float ph0 = 6.2831853f * noise1(seed, 0.37f);
		for (int i = 0; i < n; i++) {
			if (i > 0) s += ds;
			const float flat = std::min(1.f, std::max(0.f, 1.f - slope[i] / 0.02f)); // none above a 2 % slope
			amp[i] = mea * 1.2f * W * flat;
			// a slowly wandering wavelength, so the bends aren't a perfect sine
			phase[i] = ph0 + 6.2831853f * s / wavelength + 1.4f * (noise1(seed ^ 0xA5A5ull, s / (2.f * wavelength)) - 0.5f);
		}
		// no swing at the ends and at pins (they stay where they are), easing in over a quarter wavelength
		const int ease = std::max(1, (int)std::lround(0.25f * wavelength / ds));
		for (int i = 0; i < n; i++) {
			int dist = n;
			for (int j = 0; j < n; j++)
				if (lock[j]) dist = std::min(dist, std::abs(i - j));
			const float t = std::min(1.f, (float)dist / (float)ease);
			amp[i] *= t * t * (3.f - 2.f * t);
		}
		for (int i = 0; i < n; i++) {
			m[i] = amp[i] * std::sin(phase[i]);
			// only as far as the ground stays low: shrink the swing until the new spot is no higher than half the water
			// depth above the valley floor here
			const float here = ground(x[i], z[i]);
			for (int tries = 0; tries < 5 && std::fabs(m[i]) > 0.05f; tries++) {
				if (ground(x[i] + nx[i] * m[i], z[i] + nz[i] * m[i]) <= here + 0.5f * depth[i]) break;
				m[i] *= 0.6f;
			}
		}
		std::vector<uint8_t> none(n, 0);
		smooth(m, std::max(1, (int)std::lround(0.06f * wavelength / ds)), none);
		for (int i = 0; i < n; i++) {
			x[i] += nx[i] * m[i];
			z[i] += nz[i] * m[i];
			const float bend = std::fabs(std::sin(phase[i])) * (amp[i] > 0.f ? 1.f : 0.f);
			dd[i] += mea * depth[i] * (0.35f * bend - 0.15f * (1.f - bend)) * std::min(1.f, amp[i] / std::max(0.01f, 1.2f * W)); // pool at the apex, riffle at the crossing
		}
		resample(x, z, ds, { &dd });
		snap_pins(x, z, lock_mask(x, z));
		n = (int)x.size();
	}

	// 4. points: a quarter wavelength apart in meanders (apex and crossing), about 3 widths on straights; pins always
	const float step = mea > 0.01f ? 11.f * W / 4.f : std::min(40.f, std::max(6.f, 3.f * W));
	const int every = std::max(2, (int)std::lround(step / ds));
	const std::vector<uint8_t> lock = lock_mask(x, z);
	std::vector<uint8_t> pick(n, 0);
	for (int i = 0; i < n; i += every) pick[i] = 1;
	pick[n - 1] = 1;
	for (int i = 0; i < n; i++) {
		if (!lock[i] || i == 0 || i == n - 1) continue;
		for (int j = std::max(1, i - every / 2); j <= std::min(n - 2, i + every / 2); j++) pick[j] = 0; // the pin replaces the nearest regular point
		pick[i] = 1;
	}
	for (int i = 0; i < n; i++)
		if (pick[i]) {
			r.points.push_back(i);
			r.pinned.push_back(lock[i] && i != 0 && i != n - 1 ? 1 : 0);
		}
	// how deep a bed that never rises has to cut into the ground along the final course
	{
		std::vector<float> raw(n), bed(n);
		for (int i = 0; i < n; i++) {
			raw[i] = ground(x[i], z[i]);
			if (raw[i] > 1e8f) raw[i] = i > 0 ? raw[i - 1] : 0.f;
		}
		bed = raw;
		std::vector<uint8_t> none(n, 0);
		smooth(bed, std::max(1, (int)std::lround(10.f / ds)), none);
		float low = bed[0];
		for (int i = 0; i < n; i++) {
			low = std::min(low, bed[i]);
			r.cut_needed = std::max(r.cut_needed, raw[i] - low);
		}
	}
	r.x = x;
	r.z = z;
	r.dd = dd;
	r.ok = r.points.size() >= 2;
	return r;
}

} // namespace sc
