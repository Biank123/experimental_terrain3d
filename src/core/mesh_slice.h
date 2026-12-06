#pragma once
// W1: cuts tall triangles into horizontal bands, so a wind bend computed per vertex can curve along them.
//
// A vertex shader moves only vertices. A low-poly grass card has vertices at its bottom and top only, so whatever the
// bend curve, the card shears in a straight line: halfway up it moves half as far as the tip, and the blades drawn on it
// slide from the root instead of curving. Cutting the card at a few heights gives the bend rows to curve with.
//
// Every new vertex lies on an original edge at a cut height, and is shared by the triangles of that edge (no cracks
// when the wind moves it). The triangles' facing is kept. Engine-free.

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <vector>

namespace sc {

struct SliceMesh {
	int stride = 3; // floats per vertex; the position (x, y, z) comes first
	int normal_at = -1; // offset of a normal (3 floats), normalised again after interpolation; -1 = none
	int tangent_at = -1; // offset of a tangent (x, y, z, sign); -1 = none
	std::vector<float> v;
	std::vector<int> idx; // triangles
	int vertex_count() const { return stride > 0 ? (int)(v.size() / (size_t)stride) : 0; }
};

// Cuts at y = p_y0 + k * p_step (every k). Triangles that no cut crosses are kept as they are.
inline SliceMesh slice_by_height(const SliceMesh &m, float p_y0, float p_step) {
	SliceMesh o = m;
	o.idx.clear();
	const int S = m.stride;
	if (S < 3 || !(p_step > 0.f)) {
		o.idx = m.idx;
		return o;
	}
	auto P = [&](int i, int c) { return o.v[(size_t)i * S + c]; };
	std::map<std::tuple<int, int, long>, int> made; // (edge's lower index, higher index, cut) -> vertex
	auto cut = [&](int a, int b, long k) -> int {
		if (a > b) std::swap(a, b);
		const auto key = std::make_tuple(a, b, k);
		auto it = made.find(key);
		if (it != made.end()) return it->second;
		const float c = p_y0 + (float)k * p_step;
		const float ya = P(a, 1), yb = P(b, 1);
		const float t = std::fabs(yb - ya) > 0.f ? (c - ya) / (yb - ya) : 0.5f;
		const int n = o.vertex_count();
		for (int f = 0; f < S; f++) {
			const float va = o.v[(size_t)a * S + f], vb = o.v[(size_t)b * S + f];
			o.v.push_back(va + (vb - va) * t);
		}
		float *nv = &o.v[(size_t)n * S];
		nv[1] = c; // exactly on the cut
		auto normalise3 = [](float *p) {
			const float l = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
			if (l > 1e-12f)
				for (int q = 0; q < 3; q++) p[q] /= l;
		};
		if (m.normal_at >= 0) normalise3(nv + m.normal_at);
		if (m.tangent_at >= 0) {
			normalise3(nv + m.tangent_at);
			nv[m.tangent_at + 3] = t < 0.5f ? o.v[(size_t)a * S + m.tangent_at + 3] : o.v[(size_t)b * S + m.tangent_at + 3];
		}
		made[key] = n;
		return n;
	};
	auto cross_dot = [&](int i0, int i1, int i2, const float n[3]) {
		const float ux = P(i1, 0) - P(i0, 0), uy = P(i1, 1) - P(i0, 1), uz = P(i1, 2) - P(i0, 2);
		const float wx = P(i2, 0) - P(i0, 0), wy = P(i2, 1) - P(i0, 1), wz = P(i2, 2) - P(i0, 2);
		const float cx = uy * wz - uz * wy, cy = uz * wx - ux * wz, cz = ux * wy - uy * wx;
		if (!n) return cx * cx + cy * cy + cz * cz;
		return cx * n[0] + cy * n[1] + cz * n[2];
	};
	struct Pt {
		int i;
		float y;
	};
	for (size_t t = 0; t + 2 < m.idx.size(); t += 3) {
		const int i0 = m.idx[t], i1 = m.idx[t + 1], i2 = m.idx[t + 2];
		const float ymin = std::min({ P(i0, 1), P(i1, 1), P(i2, 1) }), ymax = std::max({ P(i0, 1), P(i1, 1), P(i2, 1) });
		const float eps = 1e-5f * std::max(ymax - ymin, 1e-3f);
		long k0 = (long)std::floor((ymin - p_y0) / p_step);
		while (p_y0 + (float)k0 * p_step <= ymin + eps) k0++;
		long k1 = (long)std::ceil((ymax - p_y0) / p_step);
		while (p_y0 + (float)k1 * p_step >= ymax - eps) k1--;
		if (k0 > k1) {
			o.idx.insert(o.idx.end(), { i0, i1, i2 });
			continue;
		}
		float nrm[3];
		{
			const float ux = P(i1, 0) - P(i0, 0), uy = P(i1, 1) - P(i0, 1), uz = P(i1, 2) - P(i0, 2);
			const float wx = P(i2, 0) - P(i0, 0), wy = P(i2, 1) - P(i0, 1), wz = P(i2, 2) - P(i0, 2);
			nrm[0] = uy * wz - uz * wy;
			nrm[1] = uz * wx - ux * wz;
			nrm[2] = ux * wy - uy * wx;
		}
		int s[3] = { i0, i1, i2 }; // A (lowest), B, C (highest)
		std::sort(s, s + 3, [&](int a, int b) { return P(a, 1) < P(b, 1) || (P(a, 1) == P(b, 1) && a < b); });
		const int A = s[0], B = s[1], C = s[2];
		const float yB = P(B, 1);
		std::vector<Pt> left{ { A, P(A, 1) } }, right{ { A, P(A, 1) } }; // left: along A-C; right: along A-B-C
		bool b_done = false;
		for (long k = k0; k <= k1; k++) {
			const float c = p_y0 + (float)k * p_step;
			left.push_back({ cut(A, C, k), c });
			if (!b_done && yB < c - eps) {
				right.push_back({ B, yB });
				b_done = true;
			}
			if (std::fabs(c - yB) <= eps) {
				right.push_back({ B, yB });
				b_done = true;
			} else
				right.push_back({ yB > c ? cut(A, B, k) : cut(B, C, k), c });
		}
		if (!b_done) right.push_back({ B, yB });
		left.push_back({ C, P(C, 1) });
		right.push_back({ C, P(C, 1) });
		std::vector<float> lv{ P(A, 1) };
		for (long k = k0; k <= k1; k++) lv.push_back(p_y0 + (float)k * p_step);
		lv.push_back(P(C, 1));
		for (size_t j = 0; j + 1 < lv.size(); j++) {
			const float lo = lv[j] - eps, hi = lv[j + 1] + eps;
			std::vector<int> poly;
			auto add = [&](int i) {
				if (poly.empty() || (poly.back() != i && poly.front() != i)) poly.push_back(i);
			};
			for (const Pt &p : right)
				if (p.y >= lo && p.y <= hi) add(p.i);
			for (auto it = left.rbegin(); it != left.rend(); ++it)
				if (it->y >= lo && it->y <= hi) add(it->i);
			for (size_t q = 1; q + 1 < poly.size(); q++) {
				int a = poly[0], b = poly[q], c = poly[q + 1];
				if (cross_dot(a, b, c, nullptr) <= 1e-14f) continue; // a sliver with no area
				if (cross_dot(a, b, c, nrm) < 0.f) std::swap(b, c); // face the same way as the original
				o.idx.insert(o.idx.end(), { a, b, c });
			}
		}
	}
	return o;
}

} // namespace sc
