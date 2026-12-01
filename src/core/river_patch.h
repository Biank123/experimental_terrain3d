// A finer simulation of a part of a river (around rocks), inside the result of the coarse one. Engine-free, unit-tested in
// tests/core_test.cpp.
//
// The patch's grid lies on the coarse one: every k-th of its points is a coarse point. Along its border the water is held
// at the coarse result (strictly in the outer cells, then ever more loosely over 2 m, so waves leave instead of bouncing
// back); inside it flows by itself, around the rocks as the finer grid sees them.
#pragma once

#include <functional>

#include "river_swe.h"

namespace sc {

// A rectangle of coarse points, x0..x1, z0..z1 (both included).
struct PatchRect {
	int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
	bool overlaps(const PatchRect &o) const { return x0 <= o.x1 + 1 && o.x0 <= x1 + 1 && z0 <= o.z1 + 1 && o.z0 <= z1 + 1; }
};

// Overlapping (or touching) rectangles become one.
inline void merge_rects(std::vector<PatchRect> &r) {
	for (bool again = true; again;) {
		again = false;
		for (size_t i = 0; i < r.size() && !again; i++)
			for (size_t j = i + 1; j < r.size() && !again; j++)
				if (r[i].overlaps(r[j])) {
					r[i] = { std::min(r[i].x0, r[j].x0), std::min(r[i].z0, r[j].z0), std::max(r[i].x1, r[j].x1), std::max(r[i].z1, r[j].z1) };
					r.erase(r.begin() + j);
					again = true;
				}
	}
}

struct RiverPatch {
	RiverSim S; // the fine grid; b is filled by the caller after prepare()
	PatchRect rect;
	int k = 4; // fine cells per coarse one
	std::vector<int> coarse; // per fine cell: the nearest coarse one
	std::vector<float> hold; // per fine cell: 1 held at the coarse result .. 0 free
	std::vector<float> td, tu, tv, tf; // the coarse result there

	// The grid. Cells are active where the coarse ones are.
	void prepare(const RiverSim &C, const PatchRect &p_rect, int p_k) {
		rect = p_rect;
		k = p_k;
		S.cell = C.cell / (float)k;
		S.resize((rect.x1 - rect.x0) * k + 1, (rect.z1 - rect.z0) * k + 1);
		S.ox = C.ox + rect.x0 * C.cell;
		S.oz = C.oz + rect.z0 * C.cell;
		S.gravity = C.gravity;
		S.manning = C.manning;
		const size_t n = (size_t)S.nx * S.nz;
		coarse.resize(n);
		hold.assign(n, 0.f);
		if (!C.manning_at.empty()) S.manning_at.assign(n, C.manning);
		const float reach = std::max(2.f, 4.f * S.cell);
		for (int z = 0; z < S.nz; z++)
			for (int x = 0; x < S.nx; x++) {
				const int i = S.idx(x, z);
				const int c = C.idx(std::min(rect.x1, rect.x0 + (x + k / 2) / k), std::min(rect.z1, rect.z0 + (z + k / 2) / k));
				coarse[i] = c;
				S.kind[i] = C.kind[c] == RiverSim::INACTIVE ? RiverSim::INACTIVE : RiverSim::WATER;
				if (!C.manning_at.empty()) S.manning_at[i] = C.manning_at[c];
				const float e = (float)std::min(std::min(x, S.nx - 1 - x), std::min(z, S.nz - 1 - z)) * S.cell;
				hold[i] = e < 2.5f * S.cell ? 1.f : std::max(0.f, 1.f - e / reach);
				if (C.kind[c] == RiverSim::SOURCE || C.kind[c] == RiverSim::OUTLET) hold[i] = 1.f;
			}
	}

	// What the coarse run found, as the start and the border. After it finished, and after S.b was filled.
	void from_coarse(const RiverSim &C) {
		const size_t n = (size_t)S.nx * S.nz;
		for (auto *a : { &td, &tu, &tv, &tf }) a->assign(n, 0.f);
		for (int z = 0; z < S.nz; z++)
			for (int x = 0; x < S.nx; x++) {
				const int i = S.idx(x, z);
				if (S.kind[i] == RiverSim::INACTIVE) continue;
				const float gx = rect.x0 + (float)x / k, gz = rect.z0 + (float)z / k;
				const int x0 = std::min(rect.x1, (int)gx), z0 = std::min(rect.z1, (int)gz);
				float w = 0.f, lv = 0.f, u = 0.f, v = 0.f, f = 0.f;
				for (int q = 0; q < 4; q++) {
					const int xx = std::min(rect.x1, x0 + (q & 1)), zz = std::min(rect.z1, z0 + (q >> 1));
					const int c = C.idx(xx, zz);
					if (C.kind[c] == RiverSim::INACTIVE || C.d[c] < 0.01f) continue;
					const float wk = ((q & 1) ? gx - x0 : 1.f - (gx - x0)) * ((q >> 1) ? gz - z0 : 1.f - (gz - z0));
					lv += wk * (C.b[c] + C.d[c]);
					u += wk * C.u[c];
					v += wk * C.v[c];
					if (!C.foam.empty()) f += wk * C.foam[c];
					w += wk;
				}
				if (w < 1e-3f) continue;
				td[i] = std::max(0.f, lv / w - S.b[i]);
				if (td[i] < 0.01f) td[i] = 0.f;
				tu[i] = u / w;
				tv[i] = v / w;
				tf[i] = f / w;
				S.d[i] = td[i];
			}
	}

	// p_spin s to settle, then the mean of p_mean s. p_go: progress 0..1, false stops it. False: stopped or it blew up.
	bool run(float p_spin, float p_mean, const std::function<bool(float)> &p_go) {
		S.finish_setup();
		SweCpu R;
		R.setup(S);
		const int n = R.G.active;
		for (int i = 0; i < n; i++) {
			const int c = R.G.cell[i];
			R.hu[i] = R.h[i] * tu[c];
			R.hv[i] = R.h[i] * tv[c];
			R.hf[i] = foam_layer(R.h[i]) * tf[c];
		}
		std::vector<int> held;
		for (int i = 0; i < n; i++)
			if (hold[R.G.cell[i]] > 0.f) held.push_back(i);
		int count = 0;
		while (R.time < p_spin + p_mean) {
			const float dt = R.step(R.time > p_spin);
			if (!std::isfinite(dt) || dt < 1e-5f) return false;
			for (int i : held) {
				const int c = R.G.cell[i];
				const float w = hold[c] >= 1.f ? 1.f : std::min(1.f, hold[c] * hold[c] * dt / 0.1f);
				const float h = R.h[i] + (td[c] - R.h[i]) * w;
				R.hu[i] += (td[c] * tu[c] - R.hu[i]) * w;
				R.hv[i] += (td[c] * tv[c] - R.hv[i]) * w;
				R.hf[i] += (foam_layer(td[c]) * tf[c] - R.hf[i]) * w;
				R.h[i] = h;
			}
			if ((++count & 15) == 0 && p_go && !p_go((float)(R.time / (p_spin + p_mean)))) return false;
		}
		R.finish(S);
		for (int c : S.cells)
			if (!std::isfinite(S.d[c]) || S.d[c] > 1.0e3f) return false;
		return true;
	}
};

} // namespace sc
