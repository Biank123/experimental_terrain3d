// Meshes that stand in a river (rocks). Engine-free, unit-tested in tests/core_test.cpp.
//
// A rock's top counts as ground. What hangs over the water (a bridge, a branch) must not. Which of the two a place under a
// mesh is can't be told from the mesh above it alone: photoscanned rocks are open shells without a bottom, so their top is
// all there is, high over the bed, like a bridge's deck. What tells them apart is whether water can get under it: a shell's
// rim goes down to the ground all around, a bridge is open at its sides. So: the cells where the mesh comes down to the
// ground are its wall, and from outside the water is let in under the rest; what it can't reach is solid.
#pragma once

#include "river_sim.h"

namespace sc {

// One mesh: p_tris has 9 floats per triangle (world x, y, z of its corners). Raises r_top (per grid cell, what stands
// there; start at -1e30) where the mesh is solid ground to the water.
// p_gap: how far over the ground its rim may be (< 0: from its size).
inline void add_obstacle(const RiverSim &S, const std::vector<float> &p_tris, std::vector<float> &r_top, float p_gap = -1.f) {
	const size_t nt = p_tris.size() / 9;
	if (nt == 0) return;
	float x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f, y0 = 1e30f, y1 = -1e30f;
	for (size_t k = 0; k < nt * 3; k++) {
		const float x = p_tris[k * 3], y = p_tris[k * 3 + 1], z = p_tris[k * 3 + 2];
		x0 = std::min(x0, x);
		x1 = std::max(x1, x);
		y0 = std::min(y0, y);
		y1 = std::max(y1, y);
		z0 = std::min(z0, z);
		z1 = std::max(z1, z);
	}
	// its part of the grid, with a ring of empty cells around it (where the water comes from)
	const int gx = std::max(-1, (int)std::floor((x0 - S.ox) / S.cell) - 1), gz = std::max(-1, (int)std::floor((z0 - S.oz) / S.cell) - 1);
	const int w = std::min(S.nx, (int)std::ceil((x1 - S.ox) / S.cell) + 1) - gx + 1, h = std::min(S.nz, (int)std::ceil((z1 - S.oz) / S.cell) + 1) - gz + 1;
	if (w < 3 || h < 3) return;
	std::vector<float> top((size_t)w * h, -1e30f), low((size_t)w * h, 1e30f);
	auto at = [&](int x, int z) { return (size_t)(z - gz) * w + (x - gx); };
	auto inside = [&](int x, int z) { return x >= gx && z >= gz && x < gx + w && z < gz + h; };
	auto touch = [&](float x, float y, float z) { // how far down the mesh comes in the cell around here
		const int cx = (int)std::lround((x - S.ox) / S.cell), cz = (int)std::lround((z - S.oz) / S.cell);
		if (inside(cx, cz)) low[at(cx, cz)] = std::min(low[at(cx, cz)], y);
	};
	for (size_t t = 0; t < nt; t++) {
		const float *a = &p_tris[t * 9], *b = a + 3, *c = a + 6;
		// the edges, close enough together that a rim leaves no gap (steep walls cover no cell's middle)
		const float *e[4] = { a, b, c, a };
		for (int k = 0; k < 3; k++) {
			const float dx = e[k + 1][0] - e[k][0], dy = e[k + 1][1] - e[k][1], dz = e[k + 1][2] - e[k][2];
			const int n = std::min(4096, 1 + (int)std::ceil(2.5f * std::sqrt(dx * dx + dz * dz) / S.cell));
			for (int j = 0; j <= n; j++) {
				const float u = (float)j / (float)n;
				touch(e[k][0] + dx * u, e[k][1] + dy * u, e[k][2] + dz * u);
			}
		}
		const float den = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2]);
		if (std::fabs(den) < 1e-9f) continue;
		const int tx0 = std::max(gx, (int)std::ceil((std::min(a[0], std::min(b[0], c[0])) - S.ox) / S.cell)), tx1 = std::min(gx + w - 1, (int)std::floor((std::max(a[0], std::max(b[0], c[0])) - S.ox) / S.cell));
		const int tz0 = std::max(gz, (int)std::ceil((std::min(a[2], std::min(b[2], c[2])) - S.oz) / S.cell)), tz1 = std::min(gz + h - 1, (int)std::floor((std::max(a[2], std::max(b[2], c[2])) - S.oz) / S.cell));
		for (int z = tz0; z <= tz1; z++)
			for (int x = tx0; x <= tx1; x++) {
				const float px = S.ox + x * S.cell, pz = S.oz + z * S.cell;
				const float l0 = ((b[2] - c[2]) * (px - c[0]) + (c[0] - b[0]) * (pz - c[2])) / den, l1 = ((c[2] - a[2]) * (px - c[0]) + (a[0] - c[0]) * (pz - c[2])) / den, l2 = 1.f - l0 - l1;
				if (l0 < -1e-4f || l1 < -1e-4f || l2 < -1e-4f) continue;
				const float y = l0 * a[1] + l1 * b[1] + l2 * c[1];
				top[at(x, z)] = std::max(top[at(x, z)], y);
				low[at(x, z)] = std::min(low[at(x, z)], y);
			}
	}
	// a rim may stand a little off uneven ground: half a metre, more under a big rock
	const float gap = p_gap >= 0.f ? p_gap : std::max(0.5f, std::min(1.5f, 0.25f * (y1 - y0)));
	auto wall = [&](int x, int z) {
		if (x < 0 || z < 0 || x >= S.nx || z >= S.nz) return false;
		const float g = S.b[S.idx(x, z)];
		return g > -1.0e3f && low[at(x, z)] <= g + gap;
	};
	std::vector<uint8_t> open((size_t)w * h, 0);
	std::vector<std::pair<int, int>> todo;
	auto enter = [&](int x, int z) {
		if (!inside(x, z) || open[at(x, z)] || wall(x, z)) return;
		open[at(x, z)] = 1;
		todo.push_back({ x, z });
	};
	for (int x = gx; x < gx + w; x++) {
		enter(x, gz);
		enter(x, gz + h - 1);
	}
	for (int z = gz; z < gz + h; z++) {
		enter(gx, z);
		enter(gx + w - 1, z);
	}
	while (!todo.empty()) {
		const auto q = todo.back();
		todo.pop_back();
		enter(q.first - 1, q.second); // (not diagonally: a rim is closed when its cells touch at their corners)
		enter(q.first + 1, q.second);
		enter(q.first, q.second - 1);
		enter(q.first, q.second + 1);
	}
	for (int z = std::max(0, gz); z < std::min(S.nz, gz + h); z++)
		for (int x = std::max(0, gx); x < std::min(S.nx, gx + w); x++)
			if (!open[at(x, z)] && top[at(x, z)] > -1e29f) r_top[S.idx(x, z)] = std::max(r_top[S.idx(x, z)], top[at(x, z)]);
}

} // namespace sc
