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
		for (auto *a : { &h, &v, &foam }) std::fill(a->begin(), a->end(), 0.f);
	}
	// Keeps the grid around (p_x, p_z), with the waves where they are in the world.
	void follow(float p_x, float p_z, const WaterMap &p_map, bool p_force = false) {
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
		banks();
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
		{
			const int i = (int)std::floor(b.o[0] / DX) - ox, j = (int)std::floor(b.o[2] / DX) - oz;
			if (i >= 0 && j >= 0 && i < N && j < N && c2[j * N + i] > 0.f) {
				cx = fx[j * N + i];
				cz = fz[j * N + i];
			}
		}
		LiveShape::Pose drifted = a;
		drifted.o[0] += cx * DT;
		drifted.o[2] += cz * DT;
		const float rx = (b.o[0] - drifted.o[0]) / DT, rz = (b.o[2] - drifted.o[2]) / DT; // its speed through the water
		const float rel = std::sqrt(rx * rx + rz * rz);
		for (int j = j0; j <= j1; j++)
			for (int i = i0; i <= i1; i++) {
				const int k = j * N + i;
				if (c2[k] <= 0.f) continue;
				const float wx = x_of(i), wz = z_of(j);
				const float now = displaced(p_shape, b, wx, wz, level[k]);
				const float was = displaced(p_shape, drifted, wx, wz, level[k]);
				const float s = now - was;
				if (s == 0.f) continue;
				h[k] = std::min(MAX_H, std::max(-MAX_H, h[k] + s * 0.4f * strength));
				// the push of the water it holds back: piles up before it, dips behind it (waves alone come out the same
				// on both sides when the water is slower than they are)
				v[k] += s * 2.2f * std::min(2.5f, rel) * strength;
				// torn up around the body: more the faster it goes through the water
				const float tear = std::min(1.f, std::max(0.f, (rel - 0.5f) / 2.5f));
				foam[k] = std::min(1.f, foam[k] + std::fabs(s) * (4.f * tear + 2.f * std::min(1.f, std::fabs(b.o[1] - a.o[1]) / DT / 3.f)) * strength);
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
				if (std::fabs(v[k]) > 0.7f) foam[k] = std::min(1.f, foam[k] + DT * 1.2f * (std::fabs(v[k]) - 0.7f)); // breaking
				energy = std::max(energy, std::max(std::fabs(h[k]) * 10.f, foam[k]));
			}
	}

	// One frame: p_steps steps of DT, the bodies moving from before to now over them.
	void run(const std::vector<LiveShape> &p_shapes, int p_steps) {
		for (int s = 0; s < p_steps; s++) {
			advect();
			for (const LiveShape &b : p_shapes) add_body(b, (float)s / p_steps, (float)(s + 1) / p_steps);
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
