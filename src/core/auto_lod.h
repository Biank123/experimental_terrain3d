// L1 auto LOD: the engine-independent part. Octahedral impostor views, the camera of each view, LOD switch distances
// from screen error, and which simplified index list of each surface makes up each LOD level.
// The impostor shader (addons/terrain3d_scatter/materials/impostor.gdshader) repeats oct_encode, oct_decode and
// frame_basis in GLSL: keep them in step.
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace sc {

struct V3 {
	float x = 0.f, y = 0.f, z = 0.f;
};
inline V3 v3(float x, float y, float z) { return { x, y, z }; }
inline float dot(const V3 &a, const V3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(const V3 &a, const V3 &b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline V3 normalized(const V3 &a) {
	const float l = std::sqrt(dot(a, a));
	return l > 1e-20f ? V3{ a.x / l, a.y / l, a.z / l } : V3{ 0.f, 1.f, 0.f };
}

// A unit direction to [-1, 1]^2 and back. Full sphere: octahedral with +Y up. Hemisphere (y >= 0 only): the upper
// half of the octahedron rotated 45 degrees, so the whole square is used (twice the views per direction).
inline void oct_encode(const V3 &p_n, bool p_hemi, float &r_u, float &r_v) {
	const float s = std::fabs(p_n.x) + std::fabs(p_n.y) + std::fabs(p_n.z);
	float px = p_n.x / s, pz = p_n.z / s;
	if (p_hemi) {
		r_u = px + pz;
		r_v = px - pz;
		return;
	}
	if (p_n.y < 0.f) {
		const float ox = px, oz = pz;
		px = (1.f - std::fabs(oz)) * (ox >= 0.f ? 1.f : -1.f);
		pz = (1.f - std::fabs(ox)) * (oz >= 0.f ? 1.f : -1.f);
	}
	r_u = px;
	r_v = pz;
}
inline V3 oct_decode(float p_u, float p_v, bool p_hemi) {
	float px = p_u, pz = p_v;
	if (p_hemi) {
		px = 0.5f * (p_u + p_v);
		pz = 0.5f * (p_u - p_v);
	}
	V3 n{ px, 1.f - std::fabs(px) - std::fabs(pz), pz };
	if (n.y < 0.f) {
		if (p_hemi) n.y = 0.f; // corners of the hemisphere square: on the horizon
		else {
			const float t = -n.y;
			n.x += n.x >= 0.f ? -t : t;
			n.z += n.z >= 0.f ? -t : t;
		}
	}
	return normalized(n);
}

// The direction of view (i, j) of an n x n grid: the direction from the object's centre toward that view's camera.
inline V3 view_direction(int p_i, int p_j, int p_n, bool p_hemi) {
	return oct_decode((p_i + 0.5f) / p_n * 2.f - 1.f, (p_j + 0.5f) / p_n * 2.f - 1.f, p_hemi);
}

// The camera basis of a view along p_dir (camera at centre + p_dir * distance, looking at the centre), the same as
// Godot's look_at: z = p_dir, x = up x z, y = z x x. Up is +Y, or -Z when looking almost straight down or up.
inline void frame_basis(const V3 &p_dir, V3 &r_x, V3 &r_y) {
	const V3 up = std::fabs(p_dir.y) > 0.999f ? V3{ 0.f, 0.f, -1.f } : V3{ 0.f, 1.f, 0.f };
	r_x = normalized(cross(up, p_dir));
	r_y = cross(p_dir, r_x);
}

// Distance (m) at which geometry that is p_error metres off shows at most p_pixels pixels of error, on a screen
// p_screen_height pixels high with a vertical field of view of p_fov radians.
inline float lod_switch_distance(float p_error, float p_pixels, float p_screen_height = 1080.f, float p_fov = 1.3089969f) {
	return p_error * p_screen_height / (2.f * std::tan(0.5f * p_fov) * std::max(1e-3f, p_pixels));
}

// One simplified index list of a surface: its geometric error (m) and size.
struct LodStep {
	float error = 0.f;
	int indices = 0;
};
// A LOD level: which step each surface uses (-1 = the full surface), its error and its index count.
struct LodLevel {
	std::vector<int> pick;
	float error = 0.f;
	int indices = 0;
};

// Up to p_levels levels below the full mesh, each about half the triangles of the one before (per surface: the most
// simplified step that keeps at least that share). A level that saves less than a fifth over the previous one ends
// the chain. p_full: index count of each surface; p_steps: its simplified lists, from least to most simplified.
inline std::vector<LodLevel> pick_lod_levels(const std::vector<int> &p_full, const std::vector<std::vector<LodStep>> &p_steps, int p_levels) {
	std::vector<LodLevel> out;
	int prev = 0;
	for (int n : p_full) prev += n;
	for (int k = 1; k <= p_levels; k++) {
		const float share = std::pow(0.5f, (float)k);
		LodLevel L;
		for (size_t s = 0; s < p_full.size(); s++) {
			int pick = -1;
			const std::vector<LodStep> &st = s < p_steps.size() ? p_steps[s] : std::vector<LodStep>();
			for (int i = 0; i < (int)st.size(); i++)
				if (st[i].indices >= share * p_full[s] || pick < 0) pick = i; // the last one that still keeps the share
				else break;
			if (pick >= 0 && st[pick].indices >= p_full[s]) pick = -1;
			L.pick.push_back(pick);
			L.indices += pick < 0 ? p_full[s] : st[pick].indices;
			L.error = std::max(L.error, pick < 0 ? 0.f : st[pick].error);
		}
		if (L.indices > 0.8f * prev) break;
		prev = L.indices;
		out.push_back(L);
	}
	return out;
}

} // namespace sc
