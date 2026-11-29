#pragma once

// B2: engine-independent geometry for the in-viewport volume outline editor (tested by tests/core_test.cpp).
// Everything works on the world XZ plane; heights are added afterwards by draping on the terrain.

#include <algorithm>
#include <cmath>
#include <vector>

namespace sc {

struct P2 {
	float x = 0.f, z = 0.f;
	P2() {}
	P2(float p_x, float p_z) : x(p_x), z(p_z) {}
};

// Absolute area of a closed polygon (shoelace).
inline float polygon_area(const std::vector<P2> &p) {
	const size_t n = p.size();
	if (n < 3) return 0.f;
	double a = 0.0;
	for (size_t i = 0; i < n; i++) {
		const P2 &u = p[i], &v = p[(i + 1) % n];
		a += (double)u.x * v.z - (double)v.x * u.z;
	}
	return (float)std::fabs(a * 0.5);
}

// Even-odd point in polygon test (closed polygon).
inline bool point_in_polygon(const std::vector<P2> &p, P2 q) {
	bool in = false;
	const size_t n = p.size();
	for (size_t i = 0, j = n - 1; i < n; j = i++) {
		const P2 &a = p[i], &b = p[j];
		if ((a.z > q.z) != (b.z > q.z)) {
			const float x = (b.x - a.x) * (q.z - a.z) / (b.z - a.z) + a.x;
			if (q.x < x) in = !in;
		}
	}
	return n >= 3 && in;
}

// Area centroid of a closed polygon. Falls back to the mean of the points when the area is (nearly) zero.
inline P2 polygon_centroid(const std::vector<P2> &p) {
	const size_t n = p.size();
	if (n == 0) return P2();
	double a = 0.0, cx = 0.0, cz = 0.0;
	for (size_t i = 0; i < n; i++) {
		const P2 &u = p[i], &v = p[(i + 1) % n];
		const double cr = (double)u.x * v.z - (double)v.x * u.z;
		a += cr;
		cx += (u.x + v.x) * cr;
		cz += (u.z + v.z) * cr;
	}
	if (std::fabs(a) < 1e-6) {
		double mx = 0.0, mz = 0.0;
		for (const P2 &q : p) {
			mx += q.x;
			mz += q.z;
		}
		return P2((float)(mx / n), (float)(mz / n));
	}
	return P2((float)(cx / (3.0 * a)), (float)(cz / (3.0 * a)));
}

inline float dist_point_segment(P2 q, P2 a, P2 b) {
	const float dx = b.x - a.x, dz = b.z - a.z;
	const float l2 = dx * dx + dz * dz;
	float t = l2 > 0.f ? ((q.x - a.x) * dx + (q.z - a.z) * dz) / l2 : 0.f;
	t = std::max(0.f, std::min(1.f, t));
	const float px = a.x + t * dx - q.x, pz = a.z + t * dz - q.z;
	return std::sqrt(px * px + pz * pz);
}

// segs[i] is the sampled curve between control point i and i+1 (the last one closes back to point 0).
// Returns the segment closest to q, which is where a new point is inserted (after point i). -1 when there are no segments.
inline int nearest_segment(const std::vector<std::vector<P2>> &segs, P2 q, float *r_dist = nullptr) {
	int best = -1;
	float best_d = 1e30f;
	for (size_t i = 0; i < segs.size(); i++) {
		const std::vector<P2> &s = segs[i];
		for (size_t k = 0; k + 1 < s.size(); k++) {
			const float d = dist_point_segment(q, s[k], s[k + 1]);
			if (d < best_d) {
				best_d = d;
				best = (int)i;
			}
		}
		if (s.size() == 1) {
			const float d = std::hypot(q.x - s[0].x, q.z - s[0].z);
			if (d < best_d) {
				best_d = d;
				best = (int)i;
			}
		}
	}
	if (r_dist) *r_dist = best_d;
	return best;
}

// Points every `spacing` along a closed polyline (the input points are kept as corners). At most max_count points:
// the spacing grows when the outline is very long, so drawing stays cheap.
inline std::vector<P2> resample_closed(const std::vector<P2> &p, float spacing, size_t max_count) {
	std::vector<P2> out;
	const size_t n = p.size();
	if (n < 2) return p;
	double perim = 0.0;
	for (size_t i = 0; i < n; i++) perim += std::hypot(p[(i + 1) % n].x - p[i].x, p[(i + 1) % n].z - p[i].z);
	if (max_count > 0 && perim / std::max(spacing, 1e-3f) > (double)max_count) spacing = (float)(perim / (double)max_count);
	spacing = std::max(spacing, 1e-3f);
	for (size_t i = 0; i < n; i++) {
		const P2 a = p[i], b = p[(i + 1) % n];
		const float len = std::hypot(b.x - a.x, b.z - a.z);
		const int steps = std::max(1, (int)std::ceil(len / spacing));
		for (int s = 0; s < steps; s++) {
			const float t = (float)s / (float)steps;
			out.emplace_back(a.x + (b.x - a.x) * t, a.z + (b.z - a.z) * t);
		}
	}
	return out;
}

// D3: the same for an open polyline (no closing segment; the last point is kept).
inline std::vector<P2> resample_open(const std::vector<P2> &p, float spacing, size_t max_count) {
	std::vector<P2> out;
	const size_t n = p.size();
	if (n < 2) return p;
	double len_total = 0.0;
	for (size_t i = 0; i + 1 < n; i++) len_total += std::hypot(p[i + 1].x - p[i].x, p[i + 1].z - p[i].z);
	if (max_count > 1 && len_total / std::max(spacing, 1e-3f) > (double)(max_count - 1)) spacing = (float)(len_total / (double)(max_count - 1));
	spacing = std::max(spacing, 1e-3f);
	for (size_t i = 0; i + 1 < n; i++) {
		const P2 a = p[i], b = p[i + 1];
		const float len = std::hypot(b.x - a.x, b.z - a.z);
		const int steps = std::max(1, (int)std::ceil(len / spacing));
		for (int s = 0; s < steps; s++) {
			const float t = (float)s / (float)steps;
			out.emplace_back(a.x + (b.x - a.x) * t, a.z + (b.z - a.z) * t);
		}
	}
	out.push_back(p[n - 1]);
	return out;
}

// Scaling factor for a radius drag: how far the mouse is from the centre now, over how far it was when the drag started.
// Clamped so the shape never collapses (min_radius metres) and never flips.
inline float radius_drag_factor(P2 centre, P2 start, P2 now, float start_radius, float min_radius) {
	const float d0 = std::hypot(start.x - centre.x, start.z - centre.z);
	const float d1 = std::hypot(now.x - centre.x, now.z - centre.z);
	if (!(d0 > 1e-4f)) return 1.f;
	float f = d1 / d0;
	if (start_radius > 1e-4f) f = std::max(f, min_radius / start_radius);
	return std::max(f, 1e-3f);
}

// Catmull-Rom style tangent for a smooth point between prev and next (bezier out handle; the in handle is its negative).
inline P2 smooth_tangent(P2 prev, P2 next) {
	return P2((next.x - prev.x) / 6.f, (next.z - prev.z) / 6.f);
}

} // namespace sc
