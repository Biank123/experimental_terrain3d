// Cliffs in a river's bed (TerrainPath.keep_cliffs). Engine-free, unit-tested in tests/core_test.cpp.
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace sc {

struct FallDetectParams {
	float min_height = 0.6f; // m: smaller drops stay part of the surface (a riffle)
	float min_grade = 0.9f; // rise over run (42 degrees): gentler stretches are rapids
};
struct RiverFall {
	int lip = 0; // the last sample before the drop
	int foot = 0; // the first sample after it
	float height = 0.f; // m
};

// p_bed: the bed's height per sample (spring first), p_ds metres apart. A cliff is steep as a whole: a long slope a little
// gentler than min_grade stays a slope, however far it drops.
inline std::vector<RiverFall> detect_falls(const std::vector<float> &p_bed, float p_ds, const FallDetectParams &p) {
	std::vector<RiverFall> out;
	const int n = (int)p_bed.size();
	const float ds = std::max(1e-3f, p_ds);
	const int gap = std::max(1, (int)std::lround(1.f / ds)); // a ledge up to 1 m long doesn't split a fall
	auto grade = [&](int i) { return std::isfinite(p_bed[i]) && std::isfinite(p_bed[i + 1]) ? (p_bed[i] - p_bed[i + 1]) / ds : 0.f; };
	for (int i = 0; i + 1 < n;) {
		if (grade(i) < p.min_grade) {
			i++;
			continue;
		}
		int a = i, b = i + 1, rest = 0;
		for (int k = i + 1; k + 1 < n; k++) {
			if (grade(k) >= p.min_grade) {
				b = k + 1;
				rest = 0;
			} else if (++rest > gap) break;
		}
		const int next = b;
		const bool tall = p_bed[a] - p_bed[b] >= p.min_height; // its steep part alone: a bump on a slope is no fall
		// the rounded lip and foot belong to it, at most a metre of each
		for (int k = 0; k < gap && a > 0 && grade(a - 1) >= 0.5f * p.min_grade && (out.empty() || a > out.back().foot); k++) a--;
		for (int k = 0; k < gap && b + 1 < n && grade(b) >= 0.5f * p.min_grade; k++) b++;
		const float h = p_bed[a] - p_bed[b];
		if (tall && h / ((float)(b - a) * ds) >= 0.6f * p.min_grade) out.push_back({ a, b, h });
		i = std::max(next, std::max(b, i + 1));
	}
	return out;
}

// A river's bed from the ground (Follow terrain), with its cliffs kept: p_prepare works on each stretch between the falls
// by itself (smoothing, the cut limit), so a lip isn't smoothed into a ramp; the faces stay as the ground has them.
template <class F>
void per_reach(std::vector<float> &r_y, const std::vector<RiverFall> &p_falls, F p_prepare) {
	int from = 0;
	const int n = (int)r_y.size();
	for (size_t k = 0; k <= p_falls.size(); k++) {
		const int to = k < p_falls.size() ? p_falls[k].lip : n - 1;
		if (to >= from) {
			std::vector<float> part(r_y.begin() + from, r_y.begin() + to + 1);
			p_prepare(part, from);
			std::copy(part.begin(), part.end(), r_y.begin() + from);
		}
		if (k < p_falls.size()) from = p_falls[k].foot;
	}
}

} // namespace sc
