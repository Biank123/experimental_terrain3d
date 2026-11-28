// C1: engine-independent helpers for collision streaming. Plain C++17, no Godot types, unit-tested in tests/core_test.cpp.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <set>
#include <utility>
#include <vector>

namespace sc {

// ---------------------------------------------------------------- which 32 m cells should have collision
struct CellPlan {
	std::vector<std::pair<int, int>> load; // cells to build, nearest first
	std::vector<std::pair<int, int>> unload; // loaded cells that drifted out of range
};

// Distance from the point (px, pz) to the rectangle of cell (cx, cz); 0 when the point is inside the cell.
inline float cell_distance(float px, float pz, int cx, int cz, float cell_size) {
	const float x0 = cx * cell_size, z0 = cz * cell_size;
	const float dx = std::max(std::max(x0 - px, px - (x0 + cell_size)), 0.f);
	const float dz = std::max(std::max(z0 - pz, pz - (z0 + cell_size)), 0.f);
	return std::sqrt(dx * dx + dz * dz);
}

// Cells closer than `radius` get loaded. A loaded cell is only dropped once it is further than `radius + hysteresis`,
// so a follower standing on the edge of a range does not make cells flicker in and out.
inline CellPlan plan_cells(float px, float pz, float cell_size, float radius, float hysteresis, const std::set<std::pair<int, int>> &loaded) {
	CellPlan plan;
	const int x0 = (int)std::floor((px - radius) / cell_size), x1 = (int)std::floor((px + radius) / cell_size);
	const int z0 = (int)std::floor((pz - radius) / cell_size), z1 = (int)std::floor((pz + radius) / cell_size);
	std::vector<std::pair<float, std::pair<int, int>>> want;
	for (int cz = z0; cz <= z1; cz++)
		for (int cx = x0; cx <= x1; cx++) {
			if (cell_distance(px, pz, cx, cz, cell_size) > radius) continue;
			if (loaded.count({ cx, cz })) continue;
			want.push_back({ cell_distance(px, pz, cx, cz, cell_size), { cx, cz } });
		}
	std::sort(want.begin(), want.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
	for (const auto &w : want) plan.load.push_back(w.second);
	for (const auto &c : loaded)
		if (cell_distance(px, pz, c.first, c.second, cell_size) > radius + hysteresis) plan.unload.push_back(c);
	return plan;
}

// ---------------------------------------------------------------- where Terrain3D keeps the instances of a cell
// Global cell (cx, cz) = floor(world / (32 * vertex_spacing)). Terrain3D stores instances in region[rx, rz] under the local cell
// key (kx, kz), with local coordinates relative to the region's origin. region_size is in vertices and a multiple of 32.
struct CellLocation {
	int rx, rz; // region
	int kx, kz; // cell key inside the region
	float origin_x, origin_z; // world position of the region's corner: world = local + origin
};

inline int floor_div_i(int a, int b) { int q = a / b; return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q; }
inline int pos_mod_i(int a, int b) { int m = a % b; return m < 0 ? m + b : m; }

inline CellLocation locate_cell(int cx, int cz, int region_size, float vertex_spacing) {
	const int per = region_size / 32; // cells per region side
	CellLocation l;
	l.rx = floor_div_i(cx, per);
	l.rz = floor_div_i(cz, per);
	l.kx = pos_mod_i(cx, per);
	l.kz = pos_mod_i(cz, per);
	l.origin_x = (float)l.rx * region_size * vertex_spacing;
	l.origin_z = (float)l.rz * region_size * vertex_spacing;
	return l;
}

// ---------------------------------------------------------------- instance transform -> rotation + scale
// Scatter and Terrain3D store an instance as rotation * diag(sx, sy, sz): every basis column is a rotated axis times its scale.
// Physics shapes must not be scaled, so the scale is taken out here and put into the shape's size instead.
struct InstanceXform {
	float rot[9]; // columns x, y, z, unit length
	float sx = 1.f, sy = 1.f, sz = 1.f;
};

inline bool decompose_basis(const float b[9], InstanceXform &out) {
	float s[3];
	for (int c = 0; c < 3; c++) {
		s[c] = std::sqrt(b[c * 3] * b[c * 3] + b[c * 3 + 1] * b[c * 3 + 1] + b[c * 3 + 2] * b[c * 3 + 2]);
		if (!(s[c] > 1e-5f)) return false; // degenerate / NaN: no collision for this instance
	}
	for (int c = 0; c < 3; c++)
		for (int k = 0; k < 3; k++) out.rot[c * 3 + k] = b[c * 3 + k] / s[c];
	out.sx = s[0];
	out.sy = s[1];
	out.sz = s[2];
	return true;
}

// Instances with nearly the same scale share one physics shape. step = 0.05 means sizes are off by at most 2.5 %.
inline int quantize_scale(float s, float step) {
	return std::max(1, (int)std::lround(s / std::max(step, 1e-3f)));
}

// ---------------------------------------------------------------- sub-shapes of a scene ("From scene")
// A CollisionShape3D inside a scene has its own basis `sub` (rotation, maybe scale), relative to the instance. The instance adds
// diag(sx, sy, sz) on top, so the shape's full linear map is M = diag(s) * sub. Physics shapes cannot be scaled, so M is split
// into a rotation (out_rot, unit orthogonal columns) and a size per local axis (out_len). This is exact when the instance scale
// is uniform or the shape is axis aligned; otherwise it is the closest unskewed fit (a sheared box cannot exist in physics).
// Returns false when M is degenerate.
inline bool scale_sub_basis(const float sub[9], float sx, float sy, float sz, float out_rot[9], float out_len[3]) {
	float m[9];
	for (int c = 0; c < 3; c++) {
		m[c * 3 + 0] = sub[c * 3 + 0] * sx;
		m[c * 3 + 1] = sub[c * 3 + 1] * sy;
		m[c * 3 + 2] = sub[c * 3 + 2] * sz;
	}
	for (int c = 0; c < 3; c++) {
		out_len[c] = std::sqrt(m[c * 3] * m[c * 3] + m[c * 3 + 1] * m[c * 3 + 1] + m[c * 3 + 2] * m[c * 3 + 2]);
		if (!(out_len[c] > 1e-6f)) return false;
	}
	// Gram-Schmidt (x first, then y, z = x cross y so the result is a proper rotation)
	float *x = out_rot, *y = out_rot + 3, *z = out_rot + 6;
	for (int k = 0; k < 3; k++) x[k] = m[k] / out_len[0];
	const float d = x[0] * m[3] + x[1] * m[4] + x[2] * m[5];
	for (int k = 0; k < 3; k++) y[k] = m[3 + k] - d * x[k];
	const float yl = std::sqrt(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]);
	if (!(yl > 1e-6f)) return false;
	for (int k = 0; k < 3; k++) y[k] /= yl;
	z[0] = x[1] * y[2] - x[2] * y[1];
	z[1] = x[2] * y[0] - x[0] * y[2];
	z[2] = x[0] * y[1] - x[1] * y[0]; // boxes, spheres, capsules and cylinders are symmetric, so a mirrored M needs no special case
	return true;
}

// ---------------------------------------------------------------- debug wireframes
enum ShapeKind { SK_BOX = 0, SK_SPHERE = 1, SK_CAPSULE = 2, SK_CYLINDER = 3, SK_CONVEX = 4 };

// Appends line segments (6 floats each: x0 y0 z0 x1 y1 z1, world space) outlining a shape at `pos` rotated by `rot`.
//   box / convex: a, b, c = half extents.   sphere: a = radius.   capsule: a = radius, b = total height.   cylinder: a = radius, b = height.
inline void append_shape_lines(std::vector<float> &out, ShapeKind kind, const float rot[9], float px, float py, float pz, float a, float b, float c) {
	auto xf = [&](float x, float y, float z, float *o) {
		o[0] = rot[0] * x + rot[3] * y + rot[6] * z + px;
		o[1] = rot[1] * x + rot[4] * y + rot[7] * z + py;
		o[2] = rot[2] * x + rot[5] * y + rot[8] * z + pz;
	};
	auto line = [&](float x0, float y0, float z0, float x1, float y1, float z1) {
		float p[3], q[3];
		xf(x0, y0, z0, p);
		xf(x1, y1, z1, q);
		out.insert(out.end(), { p[0], p[1], p[2], q[0], q[1], q[2] });
	};
	const int N = 16;
	const float TAU = 6.2831853f;
	auto circle = [&](int axis, float r, float h) {
		for (int i = 0; i < N; i++) {
			float a0 = TAU * i / N, a1 = TAU * (i + 1) / N;
			float c0 = std::cos(a0) * r, s0 = std::sin(a0) * r, c1 = std::cos(a1) * r, s1 = std::sin(a1) * r;
			if (axis == 1) line(c0, h, s0, c1, h, s1);
			else if (axis == 0) line(h, c0, s0, h, c1, s1);
			else line(c0, s0, h, c1, s1, h);
		}
	};
	switch (kind) {
		case SK_BOX:
		case SK_CONVEX: {
			for (int i = 0; i < 4; i++) {
				float x = (i & 1) ? a : -a, z = (i & 2) ? c : -c;
				line(x, -b, z, x, b, z);
			}
			for (int s = -1; s <= 1; s += 2) {
				line(-a, s * b, -c, a, s * b, -c);
				line(-a, s * b, c, a, s * b, c);
				line(-a, s * b, -c, -a, s * b, c);
				line(a, s * b, -c, a, s * b, c);
			}
		} break;
		case SK_SPHERE: {
			circle(0, a, 0.f);
			circle(1, a, 0.f);
			circle(2, a, 0.f);
		} break;
		case SK_CYLINDER: {
			const float h = b * 0.5f;
			circle(1, a, h);
			circle(1, a, -h);
			for (int i = 0; i < 4; i++) {
				float ang = TAU * i / 4;
				line(std::cos(ang) * a, -h, std::sin(ang) * a, std::cos(ang) * a, h, std::sin(ang) * a);
			}
		} break;
		case SK_CAPSULE: {
			const float h = std::max(0.f, b * 0.5f - a);
			circle(1, a, h);
			circle(1, a, -h);
			for (int i = 0; i < 4; i++) {
				float ang = TAU * i / 4;
				line(std::cos(ang) * a, -h, std::sin(ang) * a, std::cos(ang) * a, h, std::sin(ang) * a);
			}
			const int M = 8;
			for (int cap = -1; cap <= 1; cap += 2) {
				for (int plane = 0; plane < 2; plane++) {
					for (int i = 0; i < M; i++) {
						float a0 = (3.14159265f * 0.5f) * i / M, a1 = (3.14159265f * 0.5f) * (i + 1) / M;
						for (int side = -1; side <= 1; side += 2) {
							float r0 = std::cos(a0) * a * side, y0 = cap * (h + std::sin(a0) * a);
							float r1 = std::cos(a1) * a * side, y1 = cap * (h + std::sin(a1) * a);
							if (plane == 0) line(r0, y0, 0.f, r1, y1, 0.f);
							else line(0.f, y0, r0, 0.f, y1, r1);
						}
					}
				}
			}
		} break;
	}
}

} // namespace sc
