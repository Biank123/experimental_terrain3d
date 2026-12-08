// Flood-fill lakes from seed points by filling each closed depression up to its spill height.
// Engine-free; unit-tested in tests/core_test.cpp.
#pragma once

#include "scatter_core.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <vector>

namespace sc {

struct LakePoint {
	float x = 0.f, y = 0.f, z = 0.f;
};

struct LakeSeed {
	float x = 0.f, z = 0.f;
};

struct LakeFillParams {
	float fill_ratio = 1.f; // 0..1 between floor and spill
	float water_level = -1.5f; // unused for height (kept for API compat)
	float cell_m = 2.f;
	float max_radius_m = 512.f; // window must contain the basin rim
	int max_cells = 400000;
};

struct LakeBody {
	std::vector<LakePoint> outline;
	std::vector<LakePoint> cells_xz;
	std::vector<LakePoint> seeds_used;
	float water_y = 0.f;
	float max_depth = 0.f;
	float cell_m = 2.f;
	int cells = 0;
	float area_m2 = 0.f;
};

struct LakeFillResult {
	std::vector<LakeBody> lakes;
	const char *message = "";
	float seed_terrain_y = NAN;
	float water_y_used = NAN;
	float spill_y = NAN;
};

inline bool lake_sample_y(const TerrainView &t, float x, float z, float &r_y, TerrainView::Cursor &cur) {
	TerrainSample s;
	if (!sample_terrain(t, x, z, s, cur)) return false;
	r_y = s.y;
	return std::isfinite(r_y);
}

inline float lake_seg_len_xz(const LakePoint &a, const LakePoint &b) {
	const float dx = b.x - a.x, dz = b.z - a.z;
	return std::sqrt(dx * dx + dz * dz);
}

inline void lake_mask_outline(const std::vector<uint8_t> &mask, int nx, int nz, float origin_x, float origin_z, float cell, float water_y,
		std::vector<LakePoint> &r_out) {
	r_out.clear();
	auto inside = [&](int ix, int iz) { return ix >= 0 && iz >= 0 && ix < nx && iz < nz && mask[(size_t)iz * (size_t)nx + (size_t)ix] != 0; };
	int sx = -1, sz = -1;
	for (int iz = 0; iz < nz && sx < 0; iz++)
		for (int ix = 0; ix < nx; ix++) {
			if (!inside(ix, iz)) continue;
			if (!inside(ix - 1, iz) || !inside(ix + 1, iz) || !inside(ix, iz - 1) || !inside(ix, iz + 1)) {
				sx = ix;
				sz = iz;
				break;
			}
		}
	if (sx < 0) return;

	static const int DX[8] = { 1, 1, 0, -1, -1, -1, 0, 1 };
	static const int DZ[8] = { 0, 1, 1, 1, 0, -1, -1, -1 };
	int cx = sx, cz = sz;
	int dir = 4;
	const int max_steps = nx * nz * 4 + 8;
	for (int step = 0; step < max_steps; step++) {
		LakePoint p;
		p.x = origin_x + ((float)cx + 0.5f) * cell;
		p.z = origin_z + ((float)cz + 0.5f) * cell;
		p.y = water_y;
		if (r_out.empty() || lake_seg_len_xz(r_out.back(), p) > cell * 0.25f) r_out.push_back(p);
		int found = -1;
		for (int k = 0; k < 8; k++) {
			const int nd = (dir + 6 + k) % 8;
			if (inside(cx + DX[nd], cz + DZ[nd])) {
				found = nd;
				break;
			}
		}
		if (found < 0) break;
		cx += DX[found];
		cz += DZ[found];
		dir = found;
		if (cx == sx && cz == sz && step > 2) break;
	}
	if (r_out.size() >= 3) {
		if (lake_seg_len_xz(r_out.front(), r_out.back()) > cell * 0.1f) r_out.push_back(r_out.front());
	} else
		r_out.clear();
}

inline int lake_flood(const std::vector<float> &h, int side, int start_ix, int start_iz, float level, int max_cells, std::vector<uint8_t> *r_mask) {
	const int n = side * side;
	std::vector<uint8_t> local;
	std::vector<uint8_t> &mask = r_mask ? *r_mask : local;
	mask.assign((size_t)n, 0);
	auto idx = [&](int ix, int iz) { return iz * side + ix; };
	auto inb = [&](int ix, int iz) { return ix >= 0 && iz >= 0 && ix < side && iz < side; };
	if (!inb(start_ix, start_iz)) return 0;
	const float hs = h[(size_t)idx(start_ix, start_iz)];
	if (!std::isfinite(hs) || hs >= level) return 0;

	std::queue<int> q;
	q.push(idx(start_ix, start_iz));
	mask[(size_t)idx(start_ix, start_iz)] = 1;
	int count = 0;
	static const int DX[4] = { 1, -1, 0, 0 };
	static const int DZ[4] = { 0, 0, 1, -1 };
	while (!q.empty() && count < max_cells) {
		const int i = q.front();
		q.pop();
		count++;
		const int ix = i % side, iz = i / side;
		for (int k = 0; k < 4; k++) {
			const int jx = ix + DX[k], jz = iz + DZ[k];
			if (!inb(jx, jz)) continue;
			const int j = idx(jx, jz);
			if (mask[(size_t)j]) continue;
			const float hy = h[(size_t)j];
			if (!std::isfinite(hy) || hy >= level) continue;
			mask[(size_t)j] = 1;
			q.push(j);
		}
	}
	return count;
}

// Pour-point spill: cheapest path (max-height along path) from the seed to the window border.
// Closed pits → spill ≈ rim. Flat ground → spill ≈ floor (rejected later).
inline float lake_find_spill(const std::vector<float> &h, int side, int six, int siz, float seed_h, int max_cells) {
	const int n = side * side;
	auto idx = [&](int ix, int iz) { return iz * side + ix; };
	auto inb = [&](int ix, int iz) { return ix >= 0 && iz >= 0 && ix < side && iz < side; };
	const int start = idx(six, siz);
	if (!std::isfinite(h[(size_t)start])) return seed_h;

	struct Node {
		float w;
		int i;
		bool operator>(const Node &o) const { return w > o.w; }
	};
	std::priority_queue<Node, std::vector<Node>, std::greater<Node>> pq;
	std::vector<float> best((size_t)n, std::numeric_limits<float>::infinity());
	best[(size_t)start] = std::max(seed_h, h[(size_t)start]);
	pq.push({ best[(size_t)start], start });

	static const int DX[4] = { 1, -1, 0, 0 };
	static const int DZ[4] = { 0, 0, 1, -1 };
	int steps = 0;
	while (!pq.empty() && steps < max_cells) {
		const Node cur = pq.top();
		pq.pop();
		if (cur.w > best[(size_t)cur.i] + 1e-3f) continue;
		steps++;
		const int ix = cur.i % side, iz = cur.i / side;
		if (ix <= 0 || iz <= 0 || ix >= side - 1 || iz >= side - 1) return cur.w;

		for (int k = 0; k < 4; k++) {
			const int jx = ix + DX[k], jz = iz + DZ[k];
			if (!inb(jx, jz)) return cur.w;
			const int j = idx(jx, jz);
			const float hy = h[(size_t)j];
			if (!std::isfinite(hy)) continue;
			const float nw = std::max(cur.w, hy);
			if (nw + 1e-4f < best[(size_t)j]) {
				best[(size_t)j] = nw;
				pq.push({ nw, j });
			}
		}
	}
	return seed_h;
}

inline LakeFillResult fill_lakes(const TerrainView &t, const std::vector<LakeSeed> &seeds, const LakeFillParams &params) {
	LakeFillResult out;
	if (t.regions.empty()) {
		out.message = "no terrain";
		return out;
	}
	if (seeds.empty()) {
		out.message = "no lake seeds";
		return out;
	}

	const float cell = std::max(1.f, params.cell_m);
	const float max_r = std::max(cell * 8.f, params.max_radius_m);
	const int half = std::max(4, (int)std::ceil(max_r / cell));
	const int side = half * 2 + 1;
	const int n = side * side;
	TerrainView::Cursor cur;

	for (const LakeSeed &seed : seeds) {
		float seed_h = NAN;
		if (!lake_sample_y(t, seed.x, seed.z, seed_h, cur)) continue;
		if (!std::isfinite(out.seed_terrain_y)) out.seed_terrain_y = seed_h;

		const float origin_x = seed.x - ((float)half + 0.5f) * cell;
		const float origin_z = seed.z - ((float)half + 0.5f) * cell;
		std::vector<float> h((size_t)n, NAN);
		for (int iz = 0; iz < side; iz++)
			for (int ix = 0; ix < side; ix++) {
				const float x = origin_x + ((float)ix + 0.5f) * cell;
				const float z = origin_z + ((float)iz + 0.5f) * cell;
				float y = 0.f;
				if (lake_sample_y(t, x, z, y, cur)) h[(size_t)iz * (size_t)side + (size_t)ix] = y;
			}

		const int six = half, siz = half;
		if (!std::isfinite(h[(size_t)siz * (size_t)side + (size_t)six])) continue;

		const float spill = lake_find_spill(h, side, six, siz, seed_h, params.max_cells);
		out.spill_y = spill;
		if (!(spill > seed_h + 0.35f)) continue;

		const float full = spill - 0.02f;
		const float ratio = std::min(1.f, std::max(0.05f, params.fill_ratio));
		float wl = (ratio >= 0.999f) ? full : (seed_h + (full - seed_h) * ratio);
		if (!(wl > seed_h + 0.15f)) continue;

		std::vector<uint8_t> mask;
		const int count = lake_flood(h, side, six, siz, wl, params.max_cells, &mask);
		if (count < 8) continue;

		float bed_min = wl;
		for (int i = 0; i < n; i++) {
			if (!mask[(size_t)i]) continue;
			const float hy = h[(size_t)i];
			if (std::isfinite(hy)) bed_min = std::min(bed_min, hy);
		}

		LakeBody body;
		body.cells = count;
		body.area_m2 = (float)count * cell * cell;
		body.water_y = wl;
		body.max_depth = std::max(0.15f, wl - bed_min);
		body.cell_m = cell;
		body.seeds_used.push_back({ seed.x, seed_h, seed.z });
		body.cells_xz.reserve((size_t)count);
		for (int iz = 0; iz < side; iz++)
			for (int ix = 0; ix < side; ix++) {
				if (!mask[(size_t)iz * (size_t)side + (size_t)ix]) continue;
				LakePoint p;
				p.x = origin_x + ((float)ix + 0.5f) * cell;
				p.z = origin_z + ((float)iz + 0.5f) * cell;
				p.y = wl;
				body.cells_xz.push_back(p);
			}
		lake_mask_outline(mask, side, side, origin_x, origin_z, cell, wl, body.outline);
		out.water_y_used = wl;
		out.lakes.push_back(std::move(body));
	}

	// Several seeds in the same pond → keep one lake (largest cell count) when AABBs overlap.
	if (out.lakes.size() > 1) {
		std::vector<LakeBody> merged;
		std::vector<char> used(out.lakes.size(), 0);
		auto aabb = [](const LakeBody &b, float &minx, float &maxx, float &minz, float &maxz) {
			minx = 1e30f;
			maxx = -1e30f;
			minz = 1e30f;
			maxz = -1e30f;
			for (const LakePoint &p : b.cells_xz) {
				minx = std::min(minx, p.x);
				maxx = std::max(maxx, p.x);
				minz = std::min(minz, p.z);
				maxz = std::max(maxz, p.z);
			}
		};
		for (size_t i = 0; i < out.lakes.size(); i++) {
			if (used[i]) continue;
			LakeBody best = std::move(out.lakes[i]);
			used[i] = 1;
			float b0, b1, b2, b3;
			aabb(best, b0, b1, b2, b3);
			for (size_t j = i + 1; j < out.lakes.size(); j++) {
				if (used[j]) continue;
				float j0, j1, j2, j3;
				aabb(out.lakes[j], j0, j1, j2, j3);
				if (b1 < j0 || j1 < b0 || b3 < j2 || j3 < b2) continue;
				used[j] = 1;
				if (out.lakes[j].cells > best.cells) {
					best = std::move(out.lakes[j]);
					aabb(best, b0, b1, b2, b3);
				}
			}
			merged.push_back(std::move(best));
		}
		out.lakes = std::move(merged);
	}

	if (out.lakes.empty())
		out.message = "no closed basin at seeds (need a depression with a rim; open valleys drain and will not hold water)";
	else
		out.message = "ok";
	return out;
}

} // namespace sc
