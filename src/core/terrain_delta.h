// F1: non-destructive terrain changes. Engine-free, unit-tested in tests/core_test.cpp.
//
// A TerrainScatter never stores "the terrain it made"; it stores only what it ADDED (a height delta per pixel, in
// 32 x 32 pixel cells, the same cells the scatter uses). Terrain3D's heightmap always holds
//     your terrain + delta(node 1) + delta(node 2) + ...
// so your own terrain is the heightmap minus all deltas, and hand sculpting simply becomes part of it. When a node's delta
// for a cell changes from D to D', only D' - D is added to the heightmap: whatever else happened there (sculpting, other
// nodes) is kept.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace sc {

struct DeltaStore {
	static constexpr int N = 32; // pixels per cell side (Terrain3DInstancer::CELL_SIZE)
	static constexpr int PIXELS = N * N;
	static constexpr float EPS = 1e-5f;

	std::map<std::pair<int, int>, std::vector<float>> cells; // (cx, cz) -> N*N heights, row-major (z * N + x)

	bool empty() const { return cells.empty(); }
	const std::vector<float> *find(int p_cx, int p_cz) const {
		auto it = cells.find({ p_cx, p_cz });
		return it == cells.end() ? nullptr : &it->second;
	}
	// Stores a cell (an all-zero cell is removed).
	void put(int p_cx, int p_cz, const float *p_v) {
		bool any = false;
		for (int i = 0; i < PIXELS && !any; i++) any = std::fabs(p_v[i]) > EPS;
		if (!any) {
			cells.erase({ p_cx, p_cz });
			return;
		}
		std::vector<float> &c = cells[{ p_cx, p_cz }];
		c.assign(p_v, p_v + PIXELS);
	}
	static int fdiv(int a, int b) { int q = a / b; return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q; }
	float at(int p_vx, int p_vz) const {
		const int cx = fdiv(p_vx, N), cz = fdiv(p_vz, N);
		const std::vector<float> *c = find(cx, cz);
		if (!c) return 0.f;
		return (*c)[(p_vz - cz * N) * N + (p_vx - cx * N)];
	}
	// Adds p_sign * delta into one region's heightmap (region_size^2 floats, row-major). Used to rebuild a node's
	// starting terrain from Terrain3D's heights (sign -1). NaN pixels (no data) stay NaN.
	void add_into_region(int p_rx, int p_rz, int p_region_size, float *r_h, float p_sign) const {
		if (cells.empty() || p_region_size % N != 0) return;
		const int per = p_region_size / N;
		const int c0x = p_rx * per, c0z = p_rz * per;
		auto lo = cells.lower_bound({ c0x, -2147483647 - 1 });
		for (auto it = lo; it != cells.end() && it->first.first < c0x + per; ++it) {
			const int cz = it->first.second;
			if (cz < c0z || cz >= c0z + per) continue;
			const int ox = (it->first.first - c0x) * N, oz = (cz - c0z) * N;
			const std::vector<float> &v = it->second;
			for (int j = 0; j < N; j++) {
				float *row = r_h + (size_t)(oz + j) * p_region_size + ox;
				for (int i = 0; i < N; i++) row[i] += p_sign * v[j * N + i];
			}
		}
	}

	// Binary sidecar: "SCTD", version, cell count, then per cell cx, cz (int32) and N*N floats. Little endian.
	std::string serialize() const {
		std::string s;
		auto put32 = [&](uint32_t v) { s.append(reinterpret_cast<const char *>(&v), 4); };
		s.append("SCTD", 4);
		put32(1);
		put32((uint32_t)cells.size());
		for (const auto &kv : cells) {
			put32((uint32_t)kv.first.first);
			put32((uint32_t)kv.first.second);
			s.append(reinterpret_cast<const char *>(kv.second.data()), sizeof(float) * PIXELS);
		}
		return s;
	}
	static bool parse(const std::string &p_s, DeltaStore &r_out) {
		r_out.cells.clear();
		if (p_s.empty()) return true;
		if (p_s.size() < 12 || p_s.compare(0, 4, "SCTD") != 0) return false;
		uint32_t ver, count;
		std::memcpy(&ver, p_s.data() + 4, 4);
		std::memcpy(&count, p_s.data() + 8, 4);
		if (ver != 1) return false;
		const size_t per = 8 + sizeof(float) * PIXELS;
		if (p_s.size() != 12 + per * (size_t)count) return false;
		size_t off = 12;
		for (uint32_t k = 0; k < count; k++) {
			int32_t cx, cz;
			std::memcpy(&cx, p_s.data() + off, 4);
			std::memcpy(&cz, p_s.data() + off + 4, 4);
			std::vector<float> v(PIXELS);
			std::memcpy(v.data(), p_s.data() + off + 8, sizeof(float) * PIXELS);
			r_out.cells[{ cx, cz }] = std::move(v);
			off += per;
		}
		return true;
	}
};

} // namespace sc
