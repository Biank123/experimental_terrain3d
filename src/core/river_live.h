#pragma once
// Live interaction: bodies (the player, animals, thrown things) push the water of a finished river around while the game
// runs. Nothing to do with the baked simulation (river_sim.h, river_swe.h): that makes the water, this disturbs it.
//
// A grid of wave heights that stays near the player. Every step:
//   1. what is there drifts with the river's current;
//   2. each body adds the change of the water it displaces, against the water that carried it: B(now) - B(before, drifted).
//      Standing in a current, wading and jumping in all come out of that: a bow wave, a wake, a ring;
//   3. waves spread (a wave equation; the speed follows the depth, so they slow down and bend in the shallows);
//   4. foam is made where the water is torn up, drifts and fades.
#include "river_obstacle.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace sc {

// The surface of the river(s): level, current and wave speed, looked up by position. Made from the water meshes.
struct WaterMap {
	static constexpr int N = 32; // cells per tile
	static constexpr float CELL = 0.5f;
	struct Sample {
		float y = 0.f, fx = 0.f, fz = 0.f, c = 0.f; // level, current (m/s), wave speed (m/s); c 0 = no water
	};
	struct Tile {
		Sample s[N * N];
	};
	std::unordered_map<uint64_t, Tile> tiles;

	static uint64_t key(int x, int z) { return ((uint64_t)(uint32_t)x << 32) | (uint32_t)z; }
	static int floor_div(int a) { return a >= 0 ? a / N : -((N - 1 - a) / N); }
	const Sample *cell(int x, int z) const {
		const int tx = floor_div(x), tz = floor_div(z);
		auto it = tiles.find(key(tx, tz));
		if (it == tiles.end()) return nullptr;
		const Sample &s = it->second.s[(z - tz * N) * N + (x - tx * N)];
		return s.c > 0.f ? &s : nullptr;
	}
	struct Vert {
		float x, y, z, fx, fz, c;
	};
	void add_triangle(const Vert &a, const Vert &b, const Vert &d) {
		const float den = (b.z - d.z) * (a.x - d.x) + (d.x - b.x) * (a.z - d.z);
		if (std::fabs(den) < 1e-8f) return; // seen edge-on from above
		const int x0 = (int)std::floor(std::min(a.x, std::min(b.x, d.x)) / CELL - 0.5f), x1 = (int)std::ceil(std::max(a.x, std::max(b.x, d.x)) / CELL - 0.5f);
		const int z0 = (int)std::floor(std::min(a.z, std::min(b.z, d.z)) / CELL - 0.5f), z1 = (int)std::ceil(std::max(a.z, std::max(b.z, d.z)) / CELL - 0.5f);
		for (int z = z0; z <= z1; z++)
			for (int x = x0; x <= x1; x++) {
				const float px = (x + 0.5f) * CELL, pz = (z + 0.5f) * CELL;
				const float u = ((b.z - d.z) * (px - d.x) + (d.x - b.x) * (pz - d.z)) / den;
				const float v = ((d.z - a.z) * (px - d.x) + (a.x - d.x) * (pz - d.z)) / den;
				const float w = 1.f - u - v;
				if (u < -1e-4f || v < -1e-4f || w < -1e-4f) continue;
				const float c = u * a.c + v * b.c + w * d.c;
				if (c <= 0.f) continue;
				Sample &s = tiles[key(floor_div(x), floor_div(z))].s[(z - floor_div(z) * N) * N + (x - floor_div(x) * N)];
				const float y = u * a.y + v * b.y + w * d.y;
				if (s.c > 0.f && s.y >= y) continue; // the upper surface counts
				s = { y, u * a.fx + v * b.fx + w * d.fx, u * a.fz + v * b.fz + w * d.fz, c };
			}
	}
	// false: no water there. Blended between the cells around the place that have water.
	bool at(float p_x, float p_z, Sample &r) const {
		const float gx = p_x / CELL - 0.5f, gz = p_z / CELL - 0.5f;
		const int x = (int)std::floor(gx), z = (int)std::floor(gz);
		const float tx = gx - x, tz = gz - z;
		const Sample *best = cell(tx < 0.5f ? x : x + 1, tz < 0.5f ? z : z + 1);
		if (!best) return false;
		Sample o;
		float sum = 0.f;
		for (int k = 0; k < 4; k++) {
			const Sample *s = cell(x + (k & 1), z + (k >> 1));
			if (!s || std::fabs(s->y - best->y) > 1.5f) continue; // not across a fall
			const float w = ((k & 1) ? tx : 1.f - tx) * ((k >> 1) ? tz : 1.f - tz);
			o.y += s->y * w;
			o.fx += s->fx * w;
			o.fz += s->fz * w;
			o.c += s->c * w;
			sum += w;
		}
		if (sum < 1e-4f) {
			r = *best;
			return true;
		}
		r = { o.y / sum, o.fx / sum, o.fz / sum, o.c / sum };
		return true;
	}
};

// One collision shape of a body, where it was at the last step and where it is.
struct LiveShape {
	enum Type { SPHERE, CAPSULE, CYLINDER, BOX };
	struct Pose {
		float o[3] = { 0, 0, 0 };
		float ax[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 }; // the shape's own unit axes X, Y, Z in world space
	};
	Type type = SPHERE;
	float radius = 0.4f; // sphere, capsule, cylinder
	float half[3] = { 0.4f, 0.4f, 0.4f }; // box half size; capsule, cylinder: half[1] = half the full height
	Pose before, now;

	float reach() const { return type == SPHERE ? radius : type == BOX ? std::sqrt(half[0] * half[0] + half[1] * half[1] + half[2] * half[2]) : half[1] + radius; }
	// signed distance (inside < 0)
	float sdf(const Pose &p, float wx, float wy, float wz) const {
		const float d[3] = { wx - p.o[0], wy - p.o[1], wz - p.o[2] };
		float q[3];
		for (int i = 0; i < 3; i++) q[i] = d[0] * p.ax[i * 3] + d[1] * p.ax[i * 3 + 1] + d[2] * p.ax[i * 3 + 2];
		switch (type) {
			case SPHERE: return std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]) - radius;
			case CAPSULE: {
				const float h = std::max(0.f, half[1] - radius);
				const float y = q[1] - std::min(h, std::max(-h, q[1]));
				return std::sqrt(q[0] * q[0] + y * y + q[2] * q[2]) - radius;
			}
			case CYLINDER: return std::max(std::sqrt(q[0] * q[0] + q[2] * q[2]) - radius, std::fabs(q[1]) - half[1]);
			default: return std::max(std::fabs(q[0]) - half[0], std::max(std::fabs(q[1]) - half[1], std::fabs(q[2]) - half[2]));
		}
	}
};

// A rock: how high it stands, on a grid of its own (river_obstacle.h finds what of a mesh is solid). It doesn't move.
struct LiveRock {
	static constexpr float CELL = 0.125f;
	int x0 = 0, z0 = 0, w = 0, d = 0; // in cells of the world
	std::vector<float> top; // -1e30: nothing

	float bottom = 0.f; // its lowest point

	// Points all over the mesh, close enough together to leave no cell out: upright walls cover no cell's middle.
	template <typename F>
	void over_surface(const std::vector<float> &p_tris, F p_do) const {
		for (size_t t = 0; t + 8 < p_tris.size(); t += 9) {
			const float *a = &p_tris[t];
			float u[3], v[3], lu = 0.f, lv = 0.f;
			for (int q = 0; q < 3; q++) {
				u[q] = a[3 + q] - a[q];
				v[q] = a[6 + q] - a[q];
				lu += u[q] * u[q];
				lv += v[q] * v[q];
			}
			const int nu = std::min(1024, 1 + (int)std::ceil(std::sqrt(lu) / (0.7f * CELL))), nv = std::min(1024, 1 + (int)std::ceil(std::sqrt(lv) / (0.7f * CELL)));
			for (int i = 0; i <= nu; i++)
				for (int j = 0; j <= nv && i * nv + j * nu <= nu * nv; j++) {
					const float s = (float)i / nu, r = (float)j / nv;
					const int x = (int)std::floor((a[0] + u[0] * s + v[0] * r) / CELL) - x0, z = (int)std::floor((a[2] + u[2] * s + v[2] * r) / CELL) - z0;
					if (x >= 0 && z >= 0 && x < w && z < d) p_do((size_t)z * w + x, a[1] + u[1] * s + v[1] * r);
				}
		}
	}
	// A mesh that moves around (build_moving): how much of the water near the surface it displaces at a column, when it is
	// moved by (dx, dy, dz) from where it was built. An open mesh counts as filled down to its lowest point.
	float displaced(float p_x, float p_z, float p_level, float dx, float dy, float dz, float p_reach) const {
		const float gx = (p_x - dx) / CELL - x0 - 0.5f, gz = (p_z - dz) / CELL - z0 - 0.5f;
		const int x = (int)std::floor(gx), z = (int)std::floor(gz);
		if (x < 0 || z < 0 || x + 1 >= w || z + 1 >= d) return 0.f;
		const float u = gx - x, v = gz - z;
		float s = 0.f;
		for (int q = 0; q < 4; q++) {
			const float t = top[(size_t)(z + (q >> 1)) * w + x + (q & 1)];
			if (t < -1e29f) continue;
			const float d0 = std::max(0.f, p_level - t - dy), d1 = std::max(0.f, p_level - bottom - dy);
			if (d1 <= d0) continue;
			s += ((q & 1) ? u : 1.f - u) * ((q >> 1) ? v : 1.f - v) * p_reach * (std::exp(-d0 / p_reach) - std::exp(-d1 / p_reach));
		}
		return s;
	}
	void build_moving(const std::vector<float> &p_tris) {
		float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
		for (size_t k = 0; k < p_tris.size(); k++) {
			mn[k % 3] = std::min(mn[k % 3], p_tris[k]);
			mx[k % 3] = std::max(mx[k % 3], p_tris[k]);
		}
		top.clear();
		if (p_tris.size() < 9 || mx[0] - mn[0] > 60.f || mx[2] - mn[2] > 60.f) return;
		bottom = mn[1];
		x0 = (int)std::floor(mn[0] / CELL) - 2;
		z0 = (int)std::floor(mn[2] / CELL) - 2;
		w = (int)std::ceil(mx[0] / CELL) + 2 - x0;
		d = (int)std::ceil(mx[2] / CELL) + 2 - z0;
		top.assign((size_t)w * d, -1e30f);
		for (size_t t = 0; t + 8 < p_tris.size(); t += 9) {
			const float *a = &p_tris[t], *b = a + 3, *c = a + 6;
			const float den = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2]);
			if (std::fabs(den) < 1e-10f) continue;
			const int i0 = (int)std::floor(std::min(a[0], std::min(b[0], c[0])) / CELL - 0.5f) - x0, i1 = (int)std::ceil(std::max(a[0], std::max(b[0], c[0])) / CELL - 0.5f) - x0;
			const int j0 = (int)std::floor(std::min(a[2], std::min(b[2], c[2])) / CELL - 0.5f) - z0, j1 = (int)std::ceil(std::max(a[2], std::max(b[2], c[2])) / CELL - 0.5f) - z0;
			for (int j = std::max(0, j0); j <= std::min(d - 1, j1); j++)
				for (int i = std::max(0, i0); i <= std::min(w - 1, i1); i++) {
					const float px = (x0 + i + 0.5f) * CELL, pz = (z0 + j + 0.5f) * CELL;
					const float l0 = ((b[2] - c[2]) * (px - c[0]) + (c[0] - b[0]) * (pz - c[2])) / den, l1 = ((c[2] - a[2]) * (px - c[0]) + (a[0] - c[0]) * (pz - c[2])) / den, l2 = 1.f - l0 - l1;
					if (l0 < -1e-4f || l1 < -1e-4f || l2 < -1e-4f) continue;
					top[(size_t)j * w + i] = std::max(top[(size_t)j * w + i], l0 * a[1] + l1 * b[1] + l2 * c[1]);
				}
		}
		over_surface(p_tris, [&](size_t k, float y) { top[k] = std::max(top[k], y); });
	}

	float at(float p_x, float p_z) const {
		const int x = (int)std::floor(p_x / CELL) - x0, z = (int)std::floor(p_z / CELL) - z0;
		return x >= 0 && z >= 0 && x < w && z < d ? top[z * w + x] : -1e30f;
	}
	// p_tris: 9 floats per triangle. A place is solid when water can't get under the mesh there; the water level stands in
	// for the ground (the rock's rim may be just under it).
	void build(const std::vector<float> &p_tris, const WaterMap &p_map) {
		float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
		for (size_t k = 0; k < p_tris.size(); k++) {
			mn[k % 3] = std::min(mn[k % 3], p_tris[k]);
			mx[k % 3] = std::max(mx[k % 3], p_tris[k]);
		}
		if (p_tris.size() < 9 || mx[0] - mn[0] > 60.f || mx[2] - mn[2] > 60.f) return; // a cliff isn't a rock
		x0 = (int)std::floor(mn[0] / CELL) - 2;
		z0 = (int)std::floor(mn[2] / CELL) - 2;
		w = (int)std::ceil(mx[0] / CELL) + 2 - x0;
		d = (int)std::ceil(mx[2] / CELL) + 2 - z0;
		RiverSim G;
		G.cell = CELL;
		G.resize(w, d);
		G.ox = (x0 + 0.5f) * CELL;
		G.oz = (z0 + 0.5f) * CELL;
		double sum = 0.0;
		int n = 0;
		std::vector<uint8_t> has((size_t)w * d, 0);
		for (int z = 0; z < d; z++)
			for (int x = 0; x < w; x++) {
				WaterMap::Sample s;
				if (!p_map.at(G.ox + x * CELL, G.oz + z * CELL, s)) continue;
				has[G.idx(x, z)] = 1;
				G.b[G.idx(x, z)] = s.y;
				sum += s.y;
				n++;
			}
		if (n == 0) {
			// the simulated water has a hole where it stands: the level around it
			for (float m = 0.5f; m < 3.f && n == 0; m += 0.5f)
				for (int q = 0; q < 8; q++) {
					WaterMap::Sample s;
					const float a = q * 0.785398f;
					if (!p_map.at(0.5f * (mn[0] + mx[0]) + std::cos(a) * (0.5f * (mx[0] - mn[0]) + m), 0.5f * (mn[2] + mx[2]) + std::sin(a) * (0.5f * (mx[2] - mn[2]) + m), s)) continue;
					sum += s.y;
					n++;
				}
		}
		top.clear();
		if (n == 0) return;
		const float mean = (float)(sum / n);
		if (mx[1] < mean - 1.5f || mn[1] > mean + 1.f) return; // deep under it, or over it
		for (size_t i = 0; i < has.size(); i++)
			if (!has[i]) G.b[i] = mean;
		top.assign((size_t)w * d, -1e30f);
		add_obstacle(G, p_tris, top, 0.3f);
		// walls and sheets that come through the surface stand in the water too, with nothing on top or behind them
		std::vector<float> lo(top.size(), 1e30f), hi(top.size(), -1e30f);
		over_surface(p_tris, [&](size_t k, float y) {
			lo[k] = std::min(lo[k], y);
			hi[k] = std::max(hi[k], y);
		});
		for (size_t k = 0; k < top.size(); k++)
			if (hi[k] > -1e29f && lo[k] <= G.b[k] + 0.05f) top[k] = std::max(top[k], hi[k]);
	}
};

// A mesh on the move: its shape and how far from there it was and is.
struct LiveMover {
	const LiveRock *rock = nullptr;
	float before[3] = { 0, 0, 0 }, now[3] = { 0, 0, 0 };
};

struct RiverLive {
	static constexpr int N = 192;
	static constexpr float DX = 0.125f;
	static constexpr float SIZE = N * DX;
	static constexpr float DT = 1.f / 60.f;
	static constexpr float MAX_H = 0.4f;
	static constexpr int SHIFT = 16; // the grid follows in steps of this many cells
	static constexpr float REACH = 0.35f; // what a body does this deep (m) counts 1/e

	int ox = 0, oz = 0; // the grid's corner, in cells
	bool placed = false;
	std::vector<float> h, v, foam; // wave height (m), its speed (m/s), foam 0..1
	std::vector<float> th, tv, tf, B; // scratch
	// rocks in the grid: where the water is pushed around by them, every step alike
	struct RockCell {
		int k;
		float s; // the change a step makes (m), as a body's
		float u; // speed of the current that meets it
		float side; // which side of the rock: -1 .. 1
		float phase;
	};
	std::vector<RockCell> rock_cells;
	bool rocks_on = true; // off: nobody is near, let it calm down
	double time = 0.0;
	std::vector<float> bank; // per cell: what is kept per step near a bank (1 = all)
	std::vector<float> level, fx, fz, c2; // of the river, per cell; c2 0 = no water
	float energy = 0.f; // of the last step: 0 when all is quiet
	float strength = 1.f;

	RiverLive() {
		for (auto *a : { &h, &v, &foam, &th, &tv, &tf, &B, &bank, &level, &fx, &fz, &c2 }) a->assign(N * N, 0.f);
	}
	float x_of(int i) const { return (ox + i + 0.5f) * DX; }
	float z_of(int j) const { return (oz + j + 0.5f) * DX; }

	void clear() {
		placed = false;
		energy = 0.f;
		rock_cells.clear();
		for (auto *a : { &h, &v, &foam }) std::fill(a->begin(), a->end(), 0.f);
	}
	// Keeps the grid around (p_x, p_z), with the waves where they are in the world.
	void follow(float p_x, float p_z, const WaterMap &p_map, bool p_force = false, const std::vector<LiveRock> *p_rocks = nullptr) {
		const int wx = (int)std::floor(p_x / DX / SHIFT + 0.5f) * SHIFT - N / 2, wz = (int)std::floor(p_z / DX / SHIFT + 0.5f) * SHIFT - N / 2;
		if (placed && wx == ox && wz == oz && !p_force) return;
		const int dx = wx - ox, dz = wz - oz;
		for (auto *a : { &h, &v, &foam }) {
			std::fill(B.begin(), B.end(), 0.f);
			if (placed)
				for (int j = 0; j < N; j++)
					for (int i = 0; i < N; i++) {
						const int si = i + dx, sj = j + dz;
						if (si >= 0 && sj >= 0 && si < N && sj < N) B[j * N + i] = (*a)[sj * N + si];
					}
			a->swap(B);
		}
		ox = wx;
		oz = wz;
		placed = true;
		for (int j = 0; j < N; j++)
			for (int i = 0; i < N; i++) {
				const int k = j * N + i;
				WaterMap::Sample s;
				if (p_map.at(x_of(i), z_of(j), s)) {
					level[k] = s.y;
					fx[k] = s.fx;
					fz[k] = s.fz;
					c2[k] = s.c * s.c;
				} else {
					c2[k] = 0.f;
					h[k] = v[k] = foam[k] = 0.f;
				}
			}
		rock_cells.clear();
		if (p_rocks && !p_rocks->empty()) rocks(*p_rocks);
		banks();
	}

	static void blur(std::vector<float> &a, std::vector<float> &t, int r) { // box, both ways
		for (int pass = 0; pass < 2; pass++) {
			const int step = pass ? N : 1, line = pass ? 1 : N;
			for (int l = 0; l < N; l++) {
				float sum = 0.f;
				for (int i = -r; i <= r; i++) sum += a[l * line + std::min(N - 1, std::max(0, i)) * step];
				for (int i = 0; i < N; i++) {
					t[l * line + i * step] = sum / (2 * r + 1);
					sum += a[l * line + std::min(N - 1, i + r + 1) * step] - a[l * line + std::max(0, i - r) * step];
				}
			}
			a.swap(t);
		}
	}

	// Rocks stand in the grid like bodies that never move: a push where the current meets them. The waves run on under
	// them, where nobody sees it (as banks they would swallow their own ripples); a hole that simulated water has there is
	// filled. That current is the one around them (a simulated one already bends and dies down beside them).
	void rocks(const std::vector<LiveRock> &p_rocks) {
		std::vector<float> &b = B, &t = th;
		std::fill(b.begin(), b.end(), 0.f);
		std::vector<int> holes;
		bool any = false;
		for (const LiveRock &r : p_rocks) {
			if (r.top.empty()) continue;
			const int i0 = std::max(0, r.x0 - ox), i1 = std::min(N, r.x0 + r.w - ox), j0 = std::max(0, r.z0 - oz), j1 = std::min(N, r.z0 + r.d - oz);
			for (int j = j0; j < j1; j++)
				for (int i = i0; i < i1; i++) {
					const int k = j * N + i;
					const float top = r.at(x_of(i), z_of(j));
					if (top < -1e29f) continue;
					const float under = c2[k] > 0.f ? level[k] - top : 0.f;
					if (under > 1.2f) continue;
					if (c2[k] <= 0.f) holes.push_back(k);
					any = true;
					b[k] = std::max(b[k], REACH * std::exp(-std::max(0.f, under) / REACH));
				}
		}
		if (!any) return;
		std::vector<float> um(N * N, 0.f), vm(N * N, 0.f), w(N * N, 0.f), lm(N * N, 0.f), cm(N * N, 0.f);
		for (int k = 0; k < N * N; k++)
			if (c2[k] > 0.f) {
				um[k] = fx[k];
				vm[k] = fz[k];
				lm[k] = level[k];
				cm[k] = c2[k];
				w[k] = 1.f;
			}
		for (auto *a : { &um, &vm, &w, &lm, &cm })
			for (int q = 0; q < 2; q++) blur(*a, t, 12);
		for (int k : holes)
			if (w[k] > 0.02f) { // (near some water)
				level[k] = lm[k] / w[k];
				c2[k] = cm[k] / w[k];
				fx[k] = um[k] / w[k];
				fz[k] = vm[k] / w[k];
			}
		for (int q = 0; q < 2; q++) blur(b, t, 2);
		for (int j = 1; j + 1 < N; j++)
			for (int i = 1; i + 1 < N; i++) {
				const int k = j * N + i;
				if (c2[k] <= 0.f || w[k] < 1e-3f) continue;
				const float gx = (b[k + 1] - b[k - 1]) / (2.f * DX), gz = (b[k + N] - b[k - N]) / (2.f * DX);
				const float g = std::sqrt(gx * gx + gz * gz);
				if (g < 0.01f) continue;
				const float cu = um[k] / w[k], cv = vm[k] / w[k], u = std::sqrt(cu * cu + cv * cv);
				if (u < 0.05f) continue;
				RockCell q;
				q.k = k;
				q.s = DT * (cu * gx + cv * gz);
				q.u = u;
				q.side = (cu * gz - cv * gx) / (u * g);
				q.phase = x_of(i) * 0.9f + z_of(j) * 1.3f;
				rock_cells.push_back(q);
			}
	}

	void push_rocks() {
		if (!rocks_on) return;
		const float t = (float)std::fmod(time, 1000.0);
		for (const RockCell &q : rock_cells) {
			const float tear = std::min(1.f, std::max(0.f, (q.u - 0.3f) / 1.7f));
			const float s = q.s * waver(t, q.phase);
			h[q.k] = std::min(MAX_H, std::max(-MAX_H, h[q.k] + s * 0.4f * strength));
			v[q.k] += (s * 1.1f * std::min(2.5f, q.u) + q.s * lapping(t, q.phase) * tear) * strength;
			float swing = 0.f;
			if (q.s <= 0.f) {
				swing = std::sin(t * (0.9f + 0.5f * q.u) + (q.side > 0.f ? 0.f : 3.14159f));
				v[q.k] += swing * std::fabs(q.side) * 0.9f * tear * DT * strength;
			}
			foam[q.k] = std::min(1.f, foam[q.k] + (std::fabs(s) * 2.5f * tear + DT * 0.9f * tear * std::fabs(q.side) * std::max(0.f, 0.4f + 0.6f * swing)) * std::min(1.5f, strength));
		}
	}
	// Water at a thing that doesn't move isn't still: the push of the current wavers, and it laps at it in short waves
	// that travel off as ripples. p_phase changes along the thing, so they don't come as one ring.
	static float waver(float t, float p_phase) { return 1.f + 0.35f * std::sin(t * 2.3f + p_phase) + 0.25f * std::sin(t * 4.1f - 1.7f * p_phase); }
	static float lapping(float t, float p_phase) {
		return 26.f * (std::sin(t * 9.f + 0.6f * p_phase) + 0.8f * std::sin(t * 13.f - 0.9f * p_phase) + 0.6f * std::sin(t * 18.5f + 1.3f * p_phase)) * (0.7f + 0.5f * std::sin(t * 1.1f + 0.5f * p_phase));
	}

	// A current that runs into a bank would push the waves it carries against their own reflection, over and over: they
	// gain energy from it without end. So it is turned along the bank, and banks swallow waves the more the faster the
	// water beside them is (in still water they reflect).
	void banks() {
		static constexpr int R = 3;
		for (int j = 0; j < N; j++)
			for (int i = 0; i < N; i++) {
				const int k = j * N + i;
				bank[k] = 1.f;
				if (c2[k] <= 0.f || i < R || j < R || i >= N - R || j >= N - R) continue;
				float nx = 0.f, nz = 0.f; // toward the water
				int dry = 0;
				for (int b = -R; b <= R; b++)
					for (int a = -R; a <= R; a++)
						if (c2[k + b * N + a] <= 0.f) {
							dry++;
							nx -= a;
							nz -= b;
						}
				if (dry == 0) continue;
				const float len = std::sqrt(nx * nx + nz * nz);
				if (len > 1e-3f) {
					nx /= len;
					nz /= len;
					const float into = fx[k] * nx + fz[k] * nz;
					if (into < 0.f) {
						fx[k] -= into * nx;
						fz[k] -= into * nz;
					}
				}
				const float f = std::min(1.f, dry / (0.35f * (2 * R + 1) * (2 * R + 1)));
				// (the speed around it, not of the cell: the current was just turned)
				bank[k] = std::max(0.5f, 1.f - DT * 12.f * f * std::min(2.5f, speed_near(i, j)));
			}
	}
	float speed_near(int i, int j) const {
		float m = 0.f;
		for (int b = -4; b <= 4; b += 4)
			for (int a = -4; a <= 4; a += 4) {
				const int x = std::min(N - 1, std::max(0, i + a)), z = std::min(N - 1, std::max(0, j + b));
				const int k = z * N + x;
				if (c2[k] > 0.f) m = std::max(m, fx[k] * fx[k] + fz[k] * fz[k]);
			}
		return std::sqrt(m);
	}

	// Water displaced near the surface by p_shape at a column (m, weighted by depth).
	static float displaced(const LiveShape &p_shape, const LiveShape::Pose &p_pose, float wx, float wz, float p_level) {
		static constexpr int S = 5;
		static constexpr float STEP = 0.14f;
		float sum = 0.f;
		for (int s = 0; s < S; s++) {
			const float d = (s + 0.5f) * STEP;
			const float in = std::min(1.f, std::max(0.f, 0.5f - p_shape.sdf(p_pose, wx, p_level - d, wz) / (2.f * DX))); // soft over two cells
			if (in > 0.f) sum += in * STEP * std::exp(-d / REACH);
		}
		return sum;
	}

	// What a body at (p_x, p_z) does to the water of a cell: p_s the change of what it displaces there, p_rel its speed
	// through the water, p_rise its vertical speed. A body at rest in a current wavers like a rock does, or its waves
	// would stand still.
	void disturb(int k, float p_s, float p_rel, float p_rise, float p_rest, float p_phase, float p_side) {
		float s = p_s;
		const float t = (float)std::fmod(time, 1000.0);
		const float tear = std::min(1.f, std::max(0.f, (p_rel - 0.5f) / 2.5f));
		if (p_rest > 0.f) {
			s *= 1.f + p_rest * (waver(t, p_phase) - 1.f);
			v[k] += p_s * p_rest * lapping(t, p_phase) * 0.6f * tear * strength;
			if (p_s < 0.f) v[k] += p_rest * std::sin(t * (0.9f + 0.5f * p_rel) + (p_side > 0.f ? 0.f : 3.14159f)) * std::fabs(p_side) * 0.9f * tear * DT * strength;
		}
		h[k] = std::min(MAX_H, std::max(-MAX_H, h[k] + s * 0.4f * strength));
		// the push of the water it holds back: piles up before it, dips behind it (waves alone come out the same on both
		// sides when the water is slower than they are)
		v[k] += s * 2.2f * std::min(2.5f, p_rel) * strength;
		// torn up around the body: more the faster it goes through the water
		foam[k] = std::min(1.f, foam[k] + std::fabs(s) * (4.f * tear + 2.f * std::min(1.f, p_rise / 3.f)) * strength);
	}

	// the current that meets something around (p_x, p_z): the mean of the cells with water within a few metres
	void current_at(float p_x, float p_z, float &r_u, float &r_v) const {
		r_u = r_v = 0.f;
		int n = 0;
		for (int b = -24; b <= 24; b += 8)
			for (int a = -24; a <= 24; a += 8) {
				const int i = (int)std::floor(p_x / DX) - ox + a, j = (int)std::floor(p_z / DX) - oz + b;
				if (i < 0 || j < 0 || i >= N || j >= N || c2[j * N + i] <= 0.f) continue;
				r_u += fx[j * N + i];
				r_v += fz[j * N + i];
				n++;
			}
		if (n > 0) {
			r_u /= n;
			r_v /= n;
		}
	}

	void add_mover(const LiveMover &p_m, float p_t0, float p_t1) {
		if (!p_m.rock || p_m.rock->top.empty()) return;
		const LiveRock &R = *p_m.rock;
		float a[3], b[3];
		for (int q = 0; q < 3; q++) {
			a[q] = p_m.before[q] + (p_m.now[q] - p_m.before[q]) * p_t0;
			b[q] = p_m.before[q] + (p_m.now[q] - p_m.before[q]) * p_t1;
		}
		const float mx = (R.x0 + 0.5f * R.w) * R.CELL + b[0], mz = (R.z0 + 0.5f * R.d) * R.CELL + b[2];
		float cu, cv;
		current_at(mx, mz, cu, cv);
		const float rx = (b[0] - a[0]) / DT - cu, rz = (b[2] - a[2]) / DT - cv, rel = std::sqrt(rx * rx + rz * rz), rise = std::fabs(b[1] - a[1]) / DT;
		const float own = std::sqrt((b[0] - a[0]) * (b[0] - a[0]) + (b[2] - a[2]) * (b[2] - a[2])) / DT;
		const float rest = std::max(0.f, 1.f - own / 0.4f);
		const int m = 4;
		const int i0 = std::max(1, R.x0 + (int)std::floor(std::min(a[0], b[0]) / DX) - ox - m), i1 = std::min(N - 2, R.x0 + R.w + (int)std::ceil(std::max(a[0], b[0]) / DX) - ox + m);
		const int j0 = std::max(1, R.z0 + (int)std::floor(std::min(a[2], b[2]) / DX) - oz - m), j1 = std::min(N - 2, R.z0 + R.d + (int)std::ceil(std::max(a[2], b[2]) / DX) - oz + m);
		for (int j = j0; j <= j1; j++)
			for (int i = i0; i <= i1; i++) {
				const int k = j * N + i;
				if (c2[k] <= 0.f) continue;
				const float wx = x_of(i), wz = z_of(j);
				const float s = R.displaced(wx, wz, level[k], b[0], b[1], b[2], REACH) - R.displaced(wx, wz, level[k], a[0] + cu * DT, a[1], a[2] + cv * DT, REACH);
				if (std::fabs(s) < 1e-7f) continue;
				const float dx = wx - mx, dz = wz - mz;
				disturb(k, s, rel, rise, rest, wx * 0.9f + wz * 1.3f, (rx * dz - rz * dx) / std::max(0.1f, rel * std::sqrt(dx * dx + dz * dz)));
			}
	}

	void add_body(const LiveShape &p_shape, float p_t0, float p_t1) {
		// the poses at the start and end of this step
		auto mix = [&](float t) {
			LiveShape::Pose o = p_shape.now;
			for (int k = 0; k < 3; k++) o.o[k] = p_shape.before.o[k] + (p_shape.now.o[k] - p_shape.before.o[k]) * t;
			return o;
		};
		const LiveShape::Pose a = mix(p_t0), b = mix(p_t1);
		const float r = p_shape.reach() + 4.f * DX + 0.15f;
		const int i0 = std::max(1, (int)std::floor((std::min(a.o[0], b.o[0]) - r) / DX) - ox), i1 = std::min(N - 2, (int)std::ceil((std::max(a.o[0], b.o[0]) + r) / DX) - ox);
		const int j0 = std::max(1, (int)std::floor((std::min(a.o[2], b.o[2]) - r) / DX) - oz), j1 = std::min(N - 2, (int)std::ceil((std::max(a.o[2], b.o[2]) + r) / DX) - oz);
		// the same current for the whole body, or the water it displaces would not add up to zero
		float cx = 0.f, cz = 0.f;
		current_at(b.o[0], b.o[2], cx, cz);
		LiveShape::Pose drifted = a;
		drifted.o[0] += cx * DT;
		drifted.o[2] += cz * DT;
		const float rx = (b.o[0] - drifted.o[0]) / DT, rz = (b.o[2] - drifted.o[2]) / DT; // its speed through the water
		const float rel = std::sqrt(rx * rx + rz * rz);
		const float rest = std::max(0.f, 1.f - std::sqrt((b.o[0] - a.o[0]) * (b.o[0] - a.o[0]) + (b.o[2] - a.o[2]) * (b.o[2] - a.o[2])) / DT / 0.4f);
		for (int j = j0; j <= j1; j++)
			for (int i = i0; i <= i1; i++) {
				const int k = j * N + i;
				if (c2[k] <= 0.f) continue;
				const float wx = x_of(i), wz = z_of(j);
				const float now = displaced(p_shape, b, wx, wz, level[k]);
				const float was = displaced(p_shape, drifted, wx, wz, level[k]);
				const float s = now - was;
				if (s == 0.f) continue;
				const float dx = wx - b.o[0], dz = wz - b.o[2];
				disturb(k, s, rel, std::fabs(b.o[1] - a.o[1]) / DT, rest, wx * 0.9f + wz * 1.3f, (rx * dz - rz * dx) / std::max(0.1f, rel * std::sqrt(dx * dx + dz * dz)));
			}
	}

	static float cr(float a, float b, float c, float d, float t) { // Catmull-Rom: keeps ripples that plain blending would wash out
		return b + 0.5f * t * (c - a + t * (2.f * a - 5.f * b + 4.f * c - d + t * (3.f * (b - c) + d - a)));
	}

	void advect() {
		for (int j = 0; j < N; j++)
			for (int i = 0; i < N; i++) {
				const int k = j * N + i;
				if (c2[k] <= 0.f) {
					th[k] = tv[k] = tf[k] = 0.f;
					continue;
				}
				const float gx = i - fx[k] * DT / DX, gz = j - fz[k] * DT / DX;
				const int x = (int)std::floor(gx), z = (int)std::floor(gz);
				if (x < 1 || z < 1 || x > N - 3 || z > N - 3) {
					th[k] = tv[k] = tf[k] = 0.f;
					continue;
				}
				const float tx = gx - x, tz = gz - z;
				const int q = z * N + x;
				// nothing around: the usual case
				float any = 0.f;
				for (int m = -1; m <= 2; m++) any += std::fabs(h[q + m * N]) + std::fabs(h[q + m * N + 1]) + std::fabs(v[q + m * N]) + std::fabs(v[q + m * N + 1]);
				if (any < 1e-6f) {
					th[k] = h[k] * 0.5f;
					tv[k] = v[k] * 0.5f;
				} else {
					float rh[4], rv[4];
					for (int m = 0; m < 4; m++) {
						const float *a = &h[q + (m - 1) * N - 1], *b = &v[q + (m - 1) * N - 1];
						rh[m] = cr(a[0], a[1], a[2], a[3], tx);
						rv[m] = cr(b[0], b[1], b[2], b[3], tx);
					}
					th[k] = cr(rh[0], rh[1], rh[2], rh[3], tz);
					tv[k] = cr(rv[0], rv[1], rv[2], rv[3], tz);
				}
				const float *f = &foam[q];
				tf[k] = (f[0] + (f[1] - f[0]) * tx) * (1.f - tz) + (f[N] + (f[N + 1] - f[N]) * tx) * tz;
			}
		h.swap(th);
		v.swap(tv);
		foam.swap(tf);
	}

	void waves() {
		static constexpr float DAMP_H = 0.35f, DAMP_V = 0.55f, VISC = 0.012f;
		const float inv = 1.f / (DX * DX);
		const float kh = std::exp(-DAMP_H * DT), kv = std::exp(-DAMP_V * DT), kf = std::exp(-DT / 2.2f);
		for (int j = 0; j < N; j++)
			for (int i = 0; i < N; i++) {
				const int k = j * N + i;
				if (c2[k] <= 0.f || i == 0 || j == 0 || i == N - 1 || j == N - 1) {
					tv[k] = 0.f;
					continue;
				}
				// banks reflect: a dry neighbour counts as level with this cell
				auto lap = [&](const std::vector<float> &a) {
					float s = 0.f;
					if (c2[k - 1] > 0.f) s += a[k - 1] - a[k];
					if (c2[k + 1] > 0.f) s += a[k + 1] - a[k];
					if (c2[k - N] > 0.f) s += a[k - N] - a[k];
					if (c2[k + N] > 0.f) s += a[k + N] - a[k];
					return s * inv;
				};
				tv[k] = (v[k] + DT * (c2[k] * lap(h) + VISC * lap(v))) * kv;
			}
		v.swap(tv);
		energy = 0.f;
		for (int j = 0; j < N; j++)
			for (int i = 0; i < N; i++) {
				const int k = j * N + i;
				const int e = std::min(std::min(i, N - 1 - i), std::min(j, N - 1 - j)); // waves leave at the grid's edge
				const float edge = e < 20 ? 1.f - 0.12f * (1.f - e / 20.f) * (1.f - e / 20.f) : 1.f;
				const float keep = edge * bank[k];
				v[k] *= keep;
				h[k] = std::min(MAX_H, std::max(-MAX_H, (h[k] + DT * v[k]) * kh * keep));
				foam[k] *= kf;
				if (std::fabs(v[k]) > 1.2f) foam[k] = std::min(1.f, foam[k] + DT * 1.2f * (std::fabs(v[k]) - 1.2f)); // breaking
				energy = std::max(energy, std::max(std::fabs(h[k]) * 10.f, foam[k]));
			}
	}

	// One frame: p_steps steps of DT, the bodies moving from before to now over them.
	void run(const std::vector<LiveShape> &p_shapes, int p_steps, const std::vector<LiveMover> *p_movers = nullptr) {
		for (int s = 0; s < p_steps; s++) {
			advect();
			time += DT;
			push_rocks();
			for (const LiveShape &b : p_shapes) add_body(b, (float)s / p_steps, (float)(s + 1) / p_steps);
			if (p_movers)
				for (const LiveMover &m : *p_movers) add_mover(m, (float)s / p_steps, (float)(s + 1) / p_steps);
			waves();
		}
	}
	// What the shader reads, per cell: height, foam, slope along x and z.
	void output(std::vector<float> &r) const {
		r.assign((size_t)N * N * 4, 0.f);
		for (int j = 1; j + 1 < N; j++)
			for (int i = 1; i + 1 < N; i++) {
				const int k = j * N + i;
				if (c2[k] <= 0.f) continue;
				auto at = [&](int q) { return c2[q] > 0.f ? h[q] : h[k]; };
				r[k * 4] = h[k];
				r[k * 4 + 1] = foam[k];
				r[k * 4 + 2] = (at(k + 1) - at(k - 1)) / (2.f * DX);
				r[k * 4 + 3] = (at(k + N) - at(k - N)) / (2.f * DX);
			}
	}
};

} // namespace sc
