// F1 / D6: the ground outline of a mesh, as a small signed distance map in the mesh's own XZ plane. Engine-free.
//
// Built once per mesh from the triangles of its base slice (everything within `slice` of the lowest vertex), so a tree
// gives the outline of its trunk and roots, not of its canopy. distance() is negative inside the outline, positive
// outside, in mesh units. Lookups are a clamp and a bilinear read, so mounds that follow the object's shape cost about
// the same as round ones.
#pragma once

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace sc {

struct Footprint {
	int n = 0; // grid is n x n
	float x0 = 0.f, z0 = 0.f, cell = 1.f; // grid origin (cell centre of [0][0] is x0 + cell/2) and cell size
	std::vector<float> d; // signed distance per cell
	float extent = 0.f; // furthest outline point from the mesh origin (for neighbour lookups)

	float distance(float lx, float lz) const {
		const float gx = (lx - x0) / cell - 0.5f, gz = (lz - z0) / cell - 0.5f;
		const float cx = std::min((float)(n - 1), std::max(0.f, gx)), cz = std::min((float)(n - 1), std::max(0.f, gz));
		const int ix = std::min(n - 2, (int)cx), iz = std::min(n - 2, (int)cz);
		const float fx = cx - ix, fz = cz - iz;
		const float a = d[iz * n + ix], b = d[iz * n + ix + 1], c = d[(iz + 1) * n + ix], e = d[(iz + 1) * n + ix + 1];
		const float v = (a + (b - a) * fx) * (1.f - fz) + (c + (e - c) * fx) * fz;
		// outside the grid: add the distance to it (continuous, exact enough far away)
		const float ox = (gx - cx) * cell, oz = (gz - cz) * cell;
		return v + std::sqrt(ox * ox + oz * oz);
	}
};

// p_tris: x, y, z of every triangle corner (9 floats per triangle), in the mesh's own space.
// Returns null when no triangle reaches the base slice (then the caller uses a circle).
inline std::shared_ptr<Footprint> build_footprint(const std::vector<float> &p_tris, float p_slice, int p_n = 48) {
	const size_t nt = p_tris.size() / 9;
	if (nt == 0) return nullptr;
	float miny = 1e30f;
	for (size_t i = 1; i < p_tris.size(); i += 3) miny = std::min(miny, p_tris[i]);
	const float cut = miny + std::max(1e-4f, p_slice);

	// clip every triangle to y <= cut, keep its XZ outline as triangles
	struct T2 { float ax, az, bx, bz, cx, cz; };
	std::vector<T2> tris;
	for (size_t t = 0; t < nt; t++) {
		const float *p = &p_tris[t * 9];
		float poly[8][3];
		int np = 0;
		for (int k = 0; k < 3; k++) {
			const float *a = p + k * 3, *b = p + ((k + 1) % 3) * 3;
			const bool ia = a[1] <= cut, ib = b[1] <= cut;
			if (ia) { poly[np][0] = a[0]; poly[np][1] = a[1]; poly[np][2] = a[2]; np++; }
			if (ia != ib) {
				const float f = (cut - a[1]) / (b[1] - a[1]);
				poly[np][0] = a[0] + (b[0] - a[0]) * f;
				poly[np][1] = cut;
				poly[np][2] = a[2] + (b[2] - a[2]) * f;
				np++;
			}
		}
		for (int k = 1; k + 1 < np; k++) tris.push_back({ poly[0][0], poly[0][2], poly[k][0], poly[k][2], poly[k + 1][0], poly[k + 1][2] });
	}
	if (tris.empty()) return nullptr;
	float bx0 = 1e30f, bz0 = 1e30f, bx1 = -1e30f, bz1 = -1e30f;
	for (const T2 &t : tris) {
		bx0 = std::min({ bx0, t.ax, t.bx, t.cx });
		bx1 = std::max({ bx1, t.ax, t.bx, t.cx });
		bz0 = std::min({ bz0, t.az, t.bz, t.cz });
		bz1 = std::max({ bz1, t.az, t.bz, t.cz });
	}
	auto fp = std::make_shared<Footprint>();
	const int n = std::max(8, p_n);
	const float size = std::max({ bx1 - bx0, bz1 - bz0, 1e-3f });
	fp->n = n;
	fp->cell = size / (float)(n - 4); // two free cells on every side
	fp->x0 = (bx0 + bx1) * 0.5f - fp->cell * n * 0.5f;
	fp->z0 = (bz0 + bz1) * 0.5f - fp->cell * n * 0.5f;

	// rasterise (cell centres), each triangle only over its own bounds
	std::vector<char> in((size_t)n * n, 0);
	for (const T2 &t : tris) {
		const float area = (t.bx - t.ax) * (t.cz - t.az) - (t.cx - t.ax) * (t.bz - t.az);
		if (std::fabs(area) < 1e-12f) continue; // a vertical wall seen from above: no area
		const int i0 = std::max(0, (int)std::floor((std::min({ t.ax, t.bx, t.cx }) - fp->x0) / fp->cell - 0.5f));
		const int i1 = std::min(n - 1, (int)std::ceil((std::max({ t.ax, t.bx, t.cx }) - fp->x0) / fp->cell - 0.5f));
		const int j0 = std::max(0, (int)std::floor((std::min({ t.az, t.bz, t.cz }) - fp->z0) / fp->cell - 0.5f));
		const int j1 = std::min(n - 1, (int)std::ceil((std::max({ t.az, t.bz, t.cz }) - fp->z0) / fp->cell - 0.5f));
		for (int j = j0; j <= j1; j++)
			for (int i = i0; i <= i1; i++) {
				const float px = fp->x0 + (i + 0.5f) * fp->cell, pz = fp->z0 + (j + 0.5f) * fp->cell;
				const float w0 = (t.bx - t.ax) * (pz - t.az) - (t.bz - t.az) * (px - t.ax);
				const float w1 = (t.cx - t.bx) * (pz - t.bz) - (t.cz - t.bz) * (px - t.bx);
				const float w2 = (t.ax - t.cx) * (pz - t.cz) - (t.az - t.cz) * (px - t.cx);
				if ((w0 >= 0 && w1 >= 0 && w2 >= 0) || (w0 <= 0 && w1 <= 0 && w2 <= 0)) in[(size_t)j * n + i] = 1;
			}
	}
	// thin outlines (trunk walls only, no caps) leave no filled cell: mark the cells the edges pass through
	bool any = false;
	for (char c : in) any = any || c;
	if (!any) {
		for (const T2 &t : tris) {
			const float xs[3] = { t.ax, t.bx, t.cx }, zs[3] = { t.az, t.bz, t.cz };
			for (int k = 0; k < 3; k++) {
				const int i = std::min(n - 1, std::max(0, (int)((xs[k] - fp->x0) / fp->cell)));
				const int j = std::min(n - 1, std::max(0, (int)((zs[k] - fp->z0) / fp->cell)));
				in[(size_t)j * n + i] = 1;
			}
		}
	}

	// signed distance (brute force against the boundary cells; once per mesh, n = 48: well under a millisecond)
	std::vector<std::pair<int, int>> edge_in, edge_out;
	for (int j = 0; j < n; j++)
		for (int i = 0; i < n; i++) {
			const bool v = in[(size_t)j * n + i];
			bool border = false;
			const int nb[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
			for (auto &o : nb) {
				const int a = i + o[0], b = j + o[1];
				const bool w = (a >= 0 && a < n && b >= 0 && b < n) ? (bool)in[(size_t)b * n + a] : false;
				if (w != v) border = true;
			}
			if (border) (v ? edge_in : edge_out).push_back({ i, j });
		}
	fp->d.assign((size_t)n * n, 0.f);
	for (int j = 0; j < n; j++)
		for (int i = 0; i < n; i++) {
			const bool v = in[(size_t)j * n + i];
			const auto &list = v ? edge_out : edge_in;
			float best = 1e30f;
			for (const auto &e : list) {
				const float dx = (float)(e.first - i), dz = (float)(e.second - j);
				best = std::min(best, dx * dx + dz * dz);
			}
			const float dist = list.empty() ? (float)n : std::sqrt(best);
			fp->d[(size_t)j * n + i] = (v ? -(dist - 0.5f) : (dist - 0.5f)) * fp->cell;
		}
	float ext = 0.f;
	for (int j = 0; j < n; j++)
		for (int i = 0; i < n; i++) {
			if (!in[(size_t)j * n + i]) continue;
			const float px = fp->x0 + (i + 0.5f) * fp->cell, pz = fp->z0 + (j + 0.5f) * fp->cell;
			ext = std::max(ext, std::sqrt(px * px + pz * pz) + fp->cell);
		}
	fp->extent = ext;
	return fp;
}

} // namespace sc
