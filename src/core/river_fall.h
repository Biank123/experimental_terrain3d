// Waterfalls. Engine-free, unit-tested in tests/core_test.cpp.
//
// A river's water surface (a level per row, or a height per simulation cell) is a height field: it can't hang in the air,
// and a drop over one row becomes a ramp that the rock cuts through. So each fall gets a sheet of its own, from the water
// at its lip to the water at its foot, and the surface above and below it stays as calm as it is. Both kinds of river
// (fixed level and simulated) use this.
//   - detect_falls finds where the bed drops steeply, whatever made it: a Fall point, the stepped bed, the curve's own
//     heights, or a cliff in your terrain;
//   - fall_profile is the sheet's side view: water leaving the lip at the flow's speed falls as a parabola; where the rock
//     is in the way it runs down the rock instead (a cascade).
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace sc {

struct FallDetectParams {
	float min_height = 0.6f; // m: smaller drops stay part of the surface (a riffle)
	float min_grade = 0.577f; // rise over run (30 degrees): gentler stretches are rapids
};
struct RiverFall {
	int lip = 0; // the last sample before the drop
	int foot = 0; // the first sample after it
	float height = 0.f; // m
};

// p_bed: the bed's height per sample (spring first), p_ds metres apart.
inline std::vector<RiverFall> detect_falls(const std::vector<float> &p_bed, float p_ds, const FallDetectParams &p) {
	std::vector<RiverFall> out;
	const int n = (int)p_bed.size();
	const float ds = std::max(1e-3f, p_ds);
	const int gap = std::max(1, (int)std::lround(1.f / ds)); // a ledge up to 1 m long doesn't split a fall
	auto grade = [&](int i) { return std::isfinite(p_bed[i]) && std::isfinite(p_bed[i + 1]) ? (p_bed[i] - p_bed[i + 1]) / ds : 0.f; };
	const float keep = 0.5f * p.min_grade;
	for (int i = 0; i + 1 < n;) {
		if (grade(i) < p.min_grade) {
			i++;
			continue;
		}
		int a = i;
		while (a > 0 && grade(a - 1) >= keep && (out.empty() || a > out.back().foot)) a--; // the rounded lip belongs to it
		int b = i + 1, rest = 0;
		for (int k = i + 1; k + 1 < n; k++) {
			if (grade(k) >= keep) {
				b = k + 1;
				rest = 0;
			} else if (++rest > gap) break;
		}
		const float h = p_bed[a] - p_bed[b];
		if (h >= p.min_height) out.push_back({ a, b, h });
		i = std::max(b, i + 1);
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

struct FallPoint {
	float s = 0.f; // m downstream of the lip (horizontal)
	float y = 0.f; // height
	float flow = 0.f; // 0..: travel time x the sheet's mean speed (m): a pattern in it stretches as the water speeds up
	float t = 0.f; // 0 lip .. 1 landing
};
struct FallParams {
	float lip_y = 0.f, pool_y = 0.f; // the water's height above and below
	float speed = 1.f; // m/s over the lip
	float foot = 1.f; // m: how far downstream of the lip the rock's foot is
	float throw_mult = 1.f; // 0 = it clings to the rock, 1 = as the speed throws it, more = further out
	float thickness = 0.12f; // m: kept off the rock
	float row = 0.35f; // m between rows
	float gravity = 9.81f;
};
// p_ground(s): the rock's height s metres downstream of the lip. A steep drop is cleared (the sheet lands just past the
// rock's foot even when the water is slow); a long slope is followed.
template <class F>
std::vector<FallPoint> fall_profile(const FallParams &p, F p_ground) {
	std::vector<FallPoint> out;
	const float h = p.lip_y - p.pool_y;
	if (h <= 0.02f) return out;
	const float T = std::sqrt(2.f * h / p.gravity);
	const float foot = std::max(0.1f, p.foot);
	float v = std::max(0.05f, p.speed) * std::max(0.f, p.throw_mult);
	const bool steep = foot <= std::max(3.5f, h); // (a carved step is 2-3 m wide on a 1 m terrain grid)
	if (steep && p.throw_mult > 0.f) v = std::max(v, (foot + 0.2f) / T * std::min(1.f, p.throw_mult));
	const float reach = std::max(foot, v * T); // where it meets the pool
	const int n = std::min(160, std::max(8, (int)std::ceil(std::sqrt(reach * reach + h * h) / std::max(0.05f, p.row))));
	float time = 0.f;
	for (int k = 0; k <= n; k++) {
		FallPoint q;
		q.t = (float)k / (float)n;
		q.s = reach * q.t;
		const float air = v > 1e-3f ? p.lip_y - 0.5f * p.gravity * (q.s / v) * (q.s / v) : (k == 0 ? p.lip_y : -1e30f);
		const float rock = p_ground(q.s);
		float y = std::max(air, std::isfinite(rock) ? rock + p.thickness * std::min(1.f, q.t * 4.f) : -1e30f);
		y = std::min(p.lip_y, std::max(p.pool_y, y));
		if (k > 0) y = std::min(y, out.back().y); // it only ever goes down
		if (k == n) y = p.pool_y;
		q.y = y;
		if (k > 0) {
			const FallPoint &o = out.back();
			const float len = std::sqrt((q.s - o.s) * (q.s - o.s) + (q.y - o.y) * (q.y - o.y));
			const float sp = std::sqrt(p.speed * p.speed + 2.f * p.gravity * std::max(0.f, p.lip_y - 0.5f * (q.y + o.y)) * 0.7f);
			time += len / std::max(0.3f, sp);
		}
		q.flow = time;
		out.push_back(q);
	}
	float len = 0.f;
	for (size_t k = 1; k < out.size(); k++) len += std::hypot(out[k].s - out[k - 1].s, out[k].y - out[k - 1].y);
	const float mean = len / std::max(1e-3f, time);
	for (FallPoint &q : out) q.flow *= mean;
	return out;
}

// Critical depth of a free overfall: the depth water of q m2/s has at the lip.
inline float critical_depth(float p_q, float p_gravity = 9.81f) { return std::cbrt(std::max(0.f, p_q) * std::max(0.f, p_q) / p_gravity); }

} // namespace sc
