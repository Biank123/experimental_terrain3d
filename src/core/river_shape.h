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
#include <queue>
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
	// Gentle rivers: 0 = off. Otherwise the steepest the riverbed may run (rise over run, 0.02 = 2 %): the course takes
	// the way of least resistance between the pins (swinging along the slope rather than straight down it), and the drop
	// that is left is gathered into short falls (pool and drop) of at most max_fall.
	float max_slope = 0.f;
	float max_fall = 2.f; // m: the tallest fall (and the deepest a gentle reach cuts into the ground before one)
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
	// with max_slope: the riverbed height per sample (reaches no steeper than max_slope, falls between) and which points
	// are fall lips / feet (sharp corners)
	std::vector<float> bed;
	std::vector<uint8_t> sharp; // per point
	int falls = 0;
	float steepest_before = 0.f, steepest_after = 0.f; // the steepest grade of the ground along my line / the new course (over ~10 m)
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

// The steepest downhill grade along a line over about p_span metres (ground smoothed over that span).
inline float steepest_grade(const std::vector<float> &x, const std::vector<float> &z, const std::function<float(float, float)> &ground, float ds, float p_span = 10.f) {
	const int n = (int)x.size();
	if (n < 2) return 0.f;
	std::vector<float> h(n);
	for (int i = 0; i < n; i++) h[i] = ground(x[i], z[i]);
	const int k = std::max(1, (int)std::lround(0.5f * p_span / ds));
	float worst = 0.f;
	for (int i = 0; i < n; i++) {
		const int a = std::max(0, i - k), b = std::min(n - 1, i + k);
		if (b == a || h[a] > 1e8f || h[b] > 1e8f) continue;
		worst = std::max(worst, (h[a] - h[b]) / ((b - a) * ds));
	}
	return worst;
}

// Pool and drop: a riverbed no steeper than p_slope in its reaches, never rising, never above the ground, with the drop
// that is left gathered into falls where a reach would otherwise cut more than p_fall into the ground. Built from the
// mouth upward: each sample is at most p_slope x ds above the next one, and at most its ground; a reach that ends up
// more than p_fall under its ground jumps back up to it (going downstream: a fall). r_falls: sample i with a fall from
// i to i + 1.
inline void stepped_profile(const std::vector<float> &p_ground, float ds, float p_slope, float p_fall, std::vector<float> &r_bed, std::vector<int> &r_falls) {
	const int n = (int)p_ground.size();
	r_bed.assign(n, 0.f);
	r_falls.clear();
	if (n == 0) return;
	std::vector<float> g = p_ground; // never rising: humps are cut through
	for (int i = 1; i < n; i++) g[i] = std::min(g[i], g[i - 1]);
	r_bed[n - 1] = g[n - 1];
	for (int i = n - 2; i >= 0; i--) {
		float b = std::min(g[i], r_bed[i + 1] + p_slope * ds);
		if (g[i] - b > p_fall) { // the reach is in too deep: a fall here brings it back to the ground
			b = g[i];
			r_falls.push_back(i);
		}
		r_bed[i] = b;
	}
	std::reverse(r_falls.begin(), r_falls.end());
}

// The way of least resistance from (ax, az) to (bx, bz) on a grid of p_cell metres, within p_search of the guide line:
// each step costs its length, more where the ground falls steeper than p_slope, much more where it rises, and a little
// for straying from the guide (p_stray: how much). Returns the course as points (both ends included).
inline void least_cost_route(float ax, float az, float bx, float bz, const std::vector<float> &gx, const std::vector<float> &gz, float p_search, float p_cell,
		float p_slope, float p_stray, const std::function<float(float, float)> &ground, std::vector<float> &r_x, std::vector<float> &r_z, float p_turn = 40.f) {
	r_x.clear();
	r_z.clear();
	float x0 = std::min(ax, bx), x1 = std::max(ax, bx), z0 = std::min(az, bz), z1 = std::max(az, bz);
	for (size_t i = 0; i < gx.size(); i++) {
		x0 = std::min(x0, gx[i]);
		x1 = std::max(x1, gx[i]);
		z0 = std::min(z0, gz[i]);
		z1 = std::max(z1, gz[i]);
	}
	x0 -= p_search + p_cell;
	z0 -= p_search + p_cell;
	x1 += p_search + p_cell;
	z1 += p_search + p_cell;
	// the search keeps the direction it arrived in (to charge for turning), so the grid is kept to about 120 k cells
	float cell = p_cell;
	int nx = std::max(2, (int)std::ceil((x1 - x0) / cell) + 1), nz = std::max(2, (int)std::ceil((z1 - z0) / cell) + 1);
	if ((double)nx * nz > 1.2e5) {
		cell *= (float)std::sqrt((double)nx * nz / 1.2e5);
		nx = std::max(2, (int)std::ceil((x1 - x0) / cell) + 1);
		nz = std::max(2, (int)std::ceil((z1 - z0) / cell) + 1);
	}
	const int N = nx * nz;
	std::vector<float> h(N, 1e9f), dev(N, 1e30f);
	for (int i = 0; i < N; i++) {
		const float wx = x0 + (i % nx) * cell, wz = z0 + (i / nx) * cell;
		const float d = dist_to_line(gx, gz, wx, wz);
		if (d > p_search) continue;
		dev[i] = d;
		const float g = ground(wx, wz);
		h[i] = std::isfinite(g) ? g : 1e9f;
	}
	auto cell_of = [&](float px, float pz) {
		const int cx = std::min(nx - 1, std::max(0, (int)std::lround((px - x0) / cell)));
		const int cz = std::min(nz - 1, std::max(0, (int)std::lround((pz - z0) / cell)));
		return cz * nx + cx;
	};
	const int start = cell_of(ax, az), goal = cell_of(bx, bz);
	dev[start] = dev[goal] = 0.f; // the ends are always allowed
	if (h[start] > 1e8f) h[start] = ground(ax, az);
	if (h[goal] > 1e8f) h[goal] = ground(bx, bz);
	const float s = std::max(1e-4f, p_slope);
	// moves of up to 4 cells in any primitive direction (48 of them): on a 4-connected grid every step down a uniform
	// slope is at least as steep as the slope, so only long, shallow-angled steps can find a gentle line across it
	static std::vector<std::pair<int, int>> moves;
	if (moves.empty()) {
		auto gcd = [](int a, int b) { a = std::abs(a); b = std::abs(b); while (b) { const int t = a % b; a = b; b = t; } return a; };
		for (int dz = -4; dz <= 4; dz++)
			for (int dx = -4; dx <= 4; dx++)
				if ((dx || dz) && gcd(dx, dz) == 1) moves.push_back({ dx, dz });
	}
	const int M = (int)moves.size();
	std::vector<float> mlen(M);
	for (int m = 0; m < M; m++) mlen[m] = std::sqrt((float)(moves[m].first * moves[m].first + moves[m].second * moves[m].second));
	// states: (cell, the move that led there); turning from one move to another costs p_turn metres for a U-turn,
	// less for gentler turns, so the course sweeps instead of zig-zagging
	std::vector<double> cost((size_t)N * M, 1e300);
	std::vector<int> from((size_t)N * M, -1);
	using Item = std::pair<double, int>;
	std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
	auto step_cost = [&](int u, int v, int m) {
		const float L = mlen[m] * cell;
		const float grade = (h[v] - h[u]) / L; // < 0: down
		const float down = std::max(0.f, -grade), up = std::max(0.f, grade);
		const float dn = dev[v] / std::max(1.f, p_search);
		return (double)L * (1.0 + p_stray * dn * dn + 8.0 * std::max(0.f, down - s) / s + 40.0 * up / s);
	};
	auto valid = [&](int ux, int uz, int m, int &r_v) {
		const int vx = ux + moves[m].first, vz = uz + moves[m].second;
		if (vx < 0 || vz < 0 || vx >= nx || vz >= nz) return false;
		r_v = vz * nx + vx;
		if (dev[r_v] > p_search || h[r_v] > 1e8f) return false;
		const int mid = ((uz + vz) / 2) * nx + (ux + vx) / 2; // a long step must not jump over a gap
		return dev[mid] <= p_search && h[mid] < 1e8f;
	};
	for (int m = 0; m < M; m++) { // the first step: any direction, no turn
		int v;
		if (!valid(start % nx, start / nx, m, v)) continue;
		const size_t st = (size_t)v * M + m;
		const double c = step_cost(start, v, m);
		if (c < cost[st]) {
			cost[st] = c;
			from[st] = -2 - start; // came from the start cell
			open.push({ c, (int)st });
		}
	}
	int found = -1;
	while (!open.empty()) {
		const Item it = open.top();
		open.pop();
		const int st = it.second;
		if (it.first > cost[st]) continue;
		const int u = st / M, mu = st % M;
		if (u == goal) {
			found = st;
			break;
		}
		const int ux = u % nx, uz = u / nx;
		for (int m = 0; m < M; m++) {
			int v;
			if (!valid(ux, uz, m, v)) continue;
			const float cosang = (moves[mu].first * moves[m].first + moves[mu].second * moves[m].second) / (mlen[mu] * mlen[m]);
			const double c = cost[st] + step_cost(u, v, m) + p_turn * 0.5 * (1.0 - cosang);
			const size_t sv = (size_t)v * M + m;
			if (c < cost[sv]) {
				cost[sv] = c;
				from[sv] = st;
				open.push({ c, (int)sv });
			}
		}
	}
	if (found < 0) { // unreachable within the search: straight
		r_x = { ax, bx };
		r_z = { az, bz };
		return;
	}
	std::vector<int> cells;
	for (int st = found;;) {
		cells.push_back(st / M);
		const int f = from[st];
		if (f <= -2) {
			cells.push_back(-2 - f);
			break;
		}
		if (f < 0) break;
		st = f;
	}
	std::reverse(cells.begin(), cells.end());
	for (size_t i = 0; i < cells.size(); i++) {
		r_x.push_back(x0 + (cells[i] % nx) * cell);
		r_z.push_back(z0 + (cells[i] / nx) * cell);
	}
	r_x.front() = ax; // exactly the anchors
	r_z.front() = az;
	r_x.back() = bx;
	r_z.back() = bz;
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

	r.steepest_before = steepest_grade(x, z, ground, ds);
	const float f = std::min(1.f, std::max(0.f, p.follow_valley));
	const float R = std::max(0.f, p.search);
	if (p.max_slope > 0.f && R > 0.5f) {
		// 1'. gentle river: the way of least resistance between the spring, the pins and the mouth
		const std::vector<uint8_t> lock = lock_mask(x, z);
		std::vector<int> anchors;
		for (int i = 0; i < (int)x.size(); i++)
			if (lock[i]) anchors.push_back(i);
		std::vector<float> nx_, nz_;
		const float cellg = std::max(1.f, ds);
		for (size_t a = 0; a + 1 < anchors.size(); a++) {
			const int i0 = anchors[a], i1 = anchors[a + 1];
			// the guide for this stretch: my line between the two anchors
			std::vector<float> gx2, gz2;
			for (int i = i0; i <= i1 && i < (int)x.size(); i++) {
				gx2.push_back(x[i]);
				gz2.push_back(z[i]);
			}
			std::vector<float> rx, rz;
			least_cost_route(x[i0], z[i0], x[i1], z[i1], gx2, gz2, R, cellg, p.max_slope, 0.5f + 4.f * (1.f - f), ground, rx, rz, 6.f * W);
			for (size_t k = (a == 0 ? 0 : 1); k < rx.size(); k++) {
				nx_.push_back(rx[k]);
				nz_.push_back(rz[k]);
			}
		}
		if (nx_.size() >= 2) {
			x.swap(nx_);
			z.swap(nz_);
			resample(x, z, ds);
			// the grid's corners rounded off: a few smoothing passes that keep the anchors
			for (int it = 0; it < 3; it++) {
				const std::vector<uint8_t> lk = lock_mask(x, z);
				smooth(x, 2, lk);
				smooth(z, 2, lk);
				snap_pins(x, z, lk);
			}
			resample(x, z, ds);
			snap_pins(x, z, lock_mask(x, z));
		}
	} else if (f > 0.f && R > 0.5f) {
		// 1. route: onto the valley floor, near my line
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
		if (p.max_slope > 0.f) slope[i] = std::min(slope[i], p.max_slope); // the bed runs at most this steep (falls take the rest)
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

	// 3'. gentle river: pool and drop
	std::vector<int> falls;
	if (p.max_slope > 0.f) {
		std::vector<float> g(n);
		for (int i = 0; i < n; i++) {
			g[i] = ground(x[i], z[i]);
			if (g[i] > 1e8f) g[i] = i > 0 ? g[i - 1] : 0.f;
		}
		stepped_profile(g, ds, p.max_slope, std::max(0.2f, p.max_fall), r.bed, falls);
		r.falls = (int)falls.size();
		r.steepest_after = 0.f;
		for (int i = 0; i + 1 < n; i++) {
			bool is_fall = false;
			for (int fi : falls) is_fall = is_fall || fi == i;
			if (!is_fall) r.steepest_after = std::max(r.steepest_after, (r.bed[i] - r.bed[i + 1]) / ds);
		}
	} else {
		r.steepest_after = steepest_grade(x, z, ground, ds);
	}

	// 4. points: a quarter wavelength apart in meanders (apex and crossing), about 3 widths on straights; pins always;
	// a fall's lip and foot always (sharp: the bed drops between them)
	const float step = mea > 0.01f ? 11.f * W / 4.f : std::min(40.f, std::max(6.f, 3.f * W));
	const int every = std::max(2, (int)std::lround(step / ds));
	const std::vector<uint8_t> lock = lock_mask(x, z);
	std::vector<uint8_t> pick(n, 0), sharp(n, 0);
	for (int i = 0; i < n; i += every) pick[i] = 1;
	pick[n - 1] = 1;
	for (int fi : falls) { // the lip and the foot; regular points close by give way
		for (int j = std::max(1, fi - 2); j <= std::min(n - 2, fi + 3); j++) pick[j] = 0;
		pick[fi] = 1;
		sharp[fi] = 1;
		if (fi + 1 < n) {
			pick[fi + 1] = 1;
			sharp[fi + 1] = 1;
		}
	}
	for (int i = 0; i < n; i++) {
		if (!lock[i] || i == 0 || i == n - 1) continue;
		for (int j = std::max(1, i - every / 2); j <= std::min(n - 2, i + every / 2); j++)
			if (!sharp[j]) pick[j] = 0; // the pin replaces the nearest regular point
		pick[i] = 1;
	}
	for (int i = 0; i < n; i++)
		if (pick[i]) {
			r.points.push_back(i);
			r.pinned.push_back(lock[i] && i != 0 && i != n - 1 ? 1 : 0);
			r.sharp.push_back(sharp[i]);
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
