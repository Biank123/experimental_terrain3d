// D2 paint through F1: non-destructive ground textures. Engine-free, unit-tested in tests/core_test.cpp.
//
// Terrain3D's control map holds one packed word per pixel (base texture, overlay texture, blend, ...). A node that paints
// a pixel remembers the word it found there ("original") and the word it wrote. Later:
//   - the pixel still holds what the node wrote: the node may change or remove its paint (restoring the original);
//   - the pixel holds something else: you painted over it by hand. Your paint wins and becomes the new original.
// Only the overlay texture and the blend are changed, so your base texture stays and the paint fades into it.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace sc {

namespace ctl {
constexpr uint32_t OVERLAY_MASK = 0x1Fu << 22;
constexpr uint32_t BLEND_MASK = 0xFFu << 14;
inline int overlay(uint32_t c) { return (int)((c >> 22) & 0x1F); }
inline int blend(uint32_t c) { return (int)((c >> 14) & 0xFF); }
// p_base with overlay p_tex at p_blend (0..1). Painting the overlay that is already there keeps the stronger blend.
inline uint32_t compose(uint32_t p_base, int p_tex, float p_blend) {
	int b = (int)std::lround(std::min(1.f, std::max(0.f, p_blend)) * 255.f);
	if (overlay(p_base) == p_tex) b = std::max(b, blend(p_base));
	return (p_base & ~(OVERLAY_MASK | BLEND_MASK)) | ((uint32_t)(p_tex & 0x1F) << 22) | ((uint32_t)b << 14);
}
} // namespace ctl

struct PaintCell {
	static constexpr int PIXELS = 32 * 32;
	std::vector<uint32_t> orig, written;
	std::vector<uint8_t> on;
	PaintCell() : orig(PIXELS, 0), written(PIXELS, 0), on(PIXELS, 0) {}
	bool any() const {
		for (uint8_t v : on)
			if (v) return true;
		return false;
	}
};

struct PaintStore {
	static constexpr int N = 32;
	static constexpr int PIXELS = N * N;
	std::map<std::pair<int, int>, PaintCell> cells;

	bool empty() const { return cells.empty(); }
	const PaintCell *find(int cx, int cz) const {
		auto it = cells.find({ cx, cz });
		return it == cells.end() ? nullptr : &it->second;
	}

	// Applies new paint to one cell. r_cur: the cell's 32 x 32 control words as they are now (changed in place).
	// p_tex: texture per pixel (-1 = no paint), p_blend 0..1. Returns true when a word changed.
	bool apply_cell(int cx, int cz, uint32_t *r_cur, const int *p_tex, const float *p_blend) {
		auto it = cells.find({ cx, cz });
		PaintCell *c = it == cells.end() ? nullptr : &it->second;
		bool changed = false;
		for (int k = 0; k < PIXELS; k++) {
			const bool want = p_tex && p_tex[k] >= 0;
			bool had = c && c->on[k];
			uint32_t base = r_cur[k];
			if (had) {
				if (r_cur[k] == c->written[k]) base = c->orig[k];
				else { // painted over by hand: that is the new original, and the node lets go of it
					c->on[k] = 0;
					had = false;
				}
			}
			if (want) {
				const uint32_t v = ctl::compose(base, p_tex[k], p_blend[k]);
				if (!c) {
					c = &cells[{ cx, cz }];
				}
				if (!had) c->orig[k] = base;
				c->written[k] = v;
				c->on[k] = 1;
				if (r_cur[k] != v) {
					r_cur[k] = v;
					changed = true;
				}
			} else if (had) {
				c->on[k] = 0;
				if (r_cur[k] != base) {
					r_cur[k] = base;
					changed = true;
				}
			}
		}
		if (c && !c->any()) cells.erase({ cx, cz });
		return changed;
	}

	// The words the region would hold without this node's paint (pixels painted over by hand stay as they are).
	void restore_into_region(int p_rx, int p_rz, int p_region_size, uint32_t *r_c) const {
		if (cells.empty() || p_region_size % N != 0) return;
		const int per = p_region_size / N;
		const int c0x = p_rx * per, c0z = p_rz * per;
		for (auto it = cells.lower_bound({ c0x, -2147483647 - 1 }); it != cells.end() && it->first.first < c0x + per; ++it) {
			const int cz = it->first.second;
			if (cz < c0z || cz >= c0z + per) continue;
			const int ox = (it->first.first - c0x) * N, oz = (cz - c0z) * N;
			const PaintCell &pc = it->second;
			for (int j = 0; j < N; j++)
				for (int i = 0; i < N; i++) {
					const int k = j * N + i;
					if (!pc.on[k]) continue;
					uint32_t &w = r_c[(size_t)(oz + j) * p_region_size + ox + i];
					if (w == pc.written[k]) w = pc.orig[k];
				}
		}
	}

	// Binary sidecar: "SCTP", version, count, then per cell cx, cz and orig, written (uint32) and on (bytes).
	std::string serialize() const {
		std::string s;
		auto put32 = [&](uint32_t v) { s.append(reinterpret_cast<const char *>(&v), 4); };
		s.append("SCTP", 4);
		put32(1);
		put32((uint32_t)cells.size());
		for (const auto &kv : cells) {
			put32((uint32_t)kv.first.first);
			put32((uint32_t)kv.first.second);
			s.append(reinterpret_cast<const char *>(kv.second.orig.data()), 4 * PIXELS);
			s.append(reinterpret_cast<const char *>(kv.second.written.data()), 4 * PIXELS);
			s.append(reinterpret_cast<const char *>(kv.second.on.data()), PIXELS);
		}
		return s;
	}
	static bool parse(const std::string &p_s, PaintStore &r_out) {
		r_out.cells.clear();
		if (p_s.empty()) return true;
		if (p_s.size() < 12 || p_s.compare(0, 4, "SCTP") != 0) return false;
		uint32_t ver, count;
		std::memcpy(&ver, p_s.data() + 4, 4);
		std::memcpy(&count, p_s.data() + 8, 4);
		if (ver != 1) return false;
		const size_t per = 8 + 9 * (size_t)PIXELS;
		if (p_s.size() != 12 + per * (size_t)count) return false;
		size_t off = 12;
		for (uint32_t k = 0; k < count; k++) {
			int32_t cx, cz;
			std::memcpy(&cx, p_s.data() + off, 4);
			std::memcpy(&cz, p_s.data() + off + 4, 4);
			PaintCell c;
			std::memcpy(c.orig.data(), p_s.data() + off + 8, 4 * PIXELS);
			std::memcpy(c.written.data(), p_s.data() + off + 8 + 4 * PIXELS, 4 * PIXELS);
			std::memcpy(c.on.data(), p_s.data() + off + 8 + 8 * PIXELS, PIXELS);
			r_out.cells[{ cx, cz }] = std::move(c);
			off += per;
		}
		return true;
	}
};

} // namespace sc
