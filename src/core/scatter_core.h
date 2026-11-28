// Engine-independent scatter core. No Godot types: plain C++17, thread-safe per job.
// Every random decision is a pure function of (global grid index, layer seed), so any cell
// can be generated independently and neighbouring cells always agree (no seams, no ordering).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "footprint.h"
#include "terrain_delta.h"
#include "variant_import.h"

namespace sc {

// ---------------------------------------------------------------- hashing / rng
inline uint64_t splitmix64(uint64_t x) {
	x += 0x9E3779B97F4A7C15ull;
	x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
	x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
	return x ^ (x >> 31);
}
inline uint64_t hash_i(uint64_t seed, int64_t a, int64_t b, uint64_t salt = 0) {
	uint64_t h = splitmix64(seed ^ (salt * 0xD6E8FEB86659FD93ull));
	h = splitmix64(h ^ (uint64_t)a);
	h = splitmix64(h ^ ((uint64_t)b * 0xA24BAED4963EE407ull));
	return h;
}
// Uniform [0,1) from a hash and a stream index.
inline float u01(uint64_t h, uint32_t stream) {
	uint64_t v = splitmix64(h + stream * 0x9E3779B97F4A7C15ull);
	return float(v >> 40) * (1.0f / 16777216.0f);
}

inline float smoothstep(float a, float b, float x) {
	if (b <= a) return x >= b ? 1.f : 0.f;
	float t = std::min(1.f, std::max(0.f, (x - a) / (b - a)));
	return t * t * (3.f - 2.f * t);
}

// Hash-based value noise, FBM. Cheap, seedable, deterministic.
inline float value_noise(uint64_t seed, float x, float y) {
	int ix = (int)std::floor(x), iy = (int)std::floor(y);
	float fx = x - ix, fy = y - iy;
	float sx = fx * fx * (3.f - 2.f * fx), sy = fy * fy * (3.f - 2.f * fy);
	auto v = [&](int a, int b) { return u01(hash_i(seed, a, b), 0); };
	float a = v(ix, iy), b = v(ix + 1, iy), c = v(ix, iy + 1), d = v(ix + 1, iy + 1);
	float ab = a + (b - a) * sx, cd = c + (d - c) * sx;
	return ab + (cd - ab) * sy;
}
inline float fbm(uint64_t seed, float x, float y, int octaves) {
	float sum = 0.f, amp = 0.5f, norm = 0.f;
	for (int i = 0; i < octaves; i++) {
		sum += amp * value_noise(seed + i * 101, x, y);
		norm += amp;
		x *= 2.f;
		y *= 2.f;
		amp *= 0.5f;
	}
	return sum / norm;
}

// ---------------------------------------------------------------- terrain access
// A read-only view over Terrain3D region maps. Pointers must outlive the view.
struct RegionView {
	const float *height = nullptr; // region_size^2 floats (row-major, y*size+x)
	const uint32_t *control = nullptr; // region_size^2 packed control words (may be null)
};

struct TerrainView {
	int region_size = 256;
	float vertex_spacing = 1.f;
	std::unordered_map<uint64_t, RegionView> regions; // key = pack(rx, ry)

	static uint64_t key(int rx, int ry) { return ((uint64_t)(uint32_t)rx << 32) | (uint32_t)ry; }
	static int floor_div(int a, int b) { int q = a / b; return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q; }
	static int posmod(int a, int b) { int m = a % b; return m < 0 ? m + b : m; }

	void add_region(int rx, int ry, const float *h, const uint32_t *c) { regions[key(rx, ry)] = { h, c }; }

	// Cached last-region lookup (per thread: TerrainView::Cursor).
	struct Cursor {
		int rx = INT32_MIN, ry = INT32_MIN;
		const RegionView *rv = nullptr;
	};

	const RegionView *region_at(int vx, int vy, int &px, int &py, Cursor &cur) const {
		int rx = floor_div(vx, region_size), ry = floor_div(vy, region_size);
		px = posmod(vx, region_size);
		py = posmod(vy, region_size);
		if (rx != cur.rx || ry != cur.ry) {
			auto it = regions.find(key(rx, ry));
			cur.rx = rx;
			cur.ry = ry;
			cur.rv = it == regions.end() ? nullptr : &it->second;
		}
		return cur.rv;
	}

	bool vertex_height(int vx, int vy, float &h, Cursor &cur) const {
		int px, py;
		const RegionView *rv = region_at(vx, vy, px, py, cur);
		if (!rv || !rv->height) return false;
		h = rv->height[py * region_size + px];
		if (std::isnan(h)) return false;
		if (rv->control && ((rv->control[py * region_size + px] >> 2) & 1u)) return false; // hole
		return true;
	}
};

struct TerrainSample {
	float y = 0.f;
	float nx = 0.f, ny = 1.f, nz = 0.f;
	int base = 0, overlay = 0;
	float blend = 0.f; // 0..1 (overlay weight)
};

// Bilinear height, slope normal from the quad, nearest control pixel. No raycasts.
inline bool sample_terrain(const TerrainView &t, float x, float z, TerrainSample &out, TerrainView::Cursor &cur) {
	const float vs = t.vertex_spacing;
	float gx = x / vs, gz = z / vs;
	int vx = (int)std::floor(gx), vz = (int)std::floor(gz);
	float fx = gx - vx, fz = gz - vz;
	float h00, h10, h01, h11;
	if (!t.vertex_height(vx, vz, h00, cur) || !t.vertex_height(vx + 1, vz, h10, cur) ||
			!t.vertex_height(vx, vz + 1, h01, cur) || !t.vertex_height(vx + 1, vz + 1, h11, cur))
		return false;
	float h0 = h00 + (h10 - h00) * fx, h1 = h01 + (h11 - h01) * fx;
	out.y = h0 + (h1 - h0) * fz;
	// Gradient of the bilinear patch at (fx, fz)
	float dhdx = ((h10 - h00) * (1.f - fz) + (h11 - h01) * fz) / vs;
	float dhdz = ((h01 - h00) * (1.f - fx) + (h11 - h10) * fx) / vs;
	float inv = 1.f / std::sqrt(dhdx * dhdx + 1.f + dhdz * dhdz);
	out.nx = -dhdx * inv;
	out.ny = inv;
	out.nz = -dhdz * inv;
	// Control: nearest vertex
	int cx = (int)std::floor(gx + 0.5f), cz = (int)std::floor(gz + 0.5f);
	int px, py;
	const RegionView *rv = t.region_at(cx, cz, px, py, cur);
	out.base = out.overlay = 0;
	out.blend = 0.f;
	if (rv && rv->control) {
		uint32_t c = rv->control[py * t.region_size + px];
		out.base = (c >> 27) & 0x1F;
		out.overlay = (c >> 22) & 0x1F;
		out.blend = float((c >> 14) & 0xFF) / 255.f;
	}
	return true;
}


// ---------------------------------------------------------------- polygon masks
// Rasterised closed polygon (even-odd). Weight 1 inside, fading to 0 towards the edge over `falloff` metres.
// O(1) lookups, so millions of candidates can be tested cheaply.
struct Mask {
	float x0 = 0.f, z0 = 0.f, res = 1.f;
	int w = 0, h = 0;
	std::vector<uint8_t> v;
	bool intersects(float ax0, float az0, float ax1, float az1) const {
		return !(ax1 <= x0 || ax0 >= x0 + w * res || az1 <= z0 || az0 >= z0 + h * res);
	}
	float sample(float x, float z) const {
		int i = (int)std::floor((x - x0) / res), j = (int)std::floor((z - z0) / res);
		if (i < 0 || j < 0 || i >= w || j >= h) return 0.f;
		return v[(size_t)j * w + i] * (1.f / 255.f);
	}
};

inline std::shared_ptr<Mask> build_mask(const std::vector<std::pair<float, float>> &poly, float falloff, float min_res = 0.5f) {
	if (poly.size() < 3) return nullptr;
	float minx = 1e30f, maxx = -1e30f, minz = 1e30f, maxz = -1e30f;
	for (auto &p : poly) {
		minx = std::min(minx, p.first); maxx = std::max(maxx, p.first);
		minz = std::min(minz, p.second); maxz = std::max(maxz, p.second);
	}
	auto m = std::make_shared<Mask>();
	m->res = std::max(min_res, std::max(maxx - minx, maxz - minz) / 2048.f);
	m->x0 = minx - m->res;
	m->z0 = minz - m->res;
	m->w = (int)std::ceil((maxx - minx) / m->res) + 3;
	m->h = (int)std::ceil((maxz - minz) / m->res) + 3;
	const int W = m->w, H = m->h;
	std::vector<uint8_t> in((size_t)W * H, 0);
	std::vector<float> xs;
	for (int j = 0; j < H; j++) {
		float zc = m->z0 + (j + 0.5f) * m->res;
		xs.clear();
		for (size_t k = 0; k < poly.size(); k++) {
			const auto &a = poly[k], &b = poly[(k + 1) % poly.size()];
			if ((a.second <= zc && b.second > zc) || (b.second <= zc && a.second > zc))
				xs.push_back(a.first + (zc - a.second) / (b.second - a.second) * (b.first - a.first));
		}
		std::sort(xs.begin(), xs.end());
		for (size_t k = 0; k + 1 < xs.size(); k += 2) {
			int i0 = std::max(0, (int)std::ceil((xs[k] - m->x0) / m->res - 0.5f));
			int i1 = std::min(W - 1, (int)std::floor((xs[k + 1] - m->x0) / m->res - 0.5f));
			for (int i = i0; i <= i1; i++) in[(size_t)j * W + i] = 1;
		}
	}
	m->v.assign((size_t)W * H, 0);
	if (falloff <= 0.f) {
		for (size_t i = 0; i < in.size(); i++) m->v[i] = in[i] ? 255 : 0;
		return m;
	}
	// two-pass chamfer distance to the nearest outside texel
	const float INF = 1e9f, D = 1.4142f;
	std::vector<float> d((size_t)W * H);
	for (size_t i = 0; i < d.size(); i++) d[i] = in[i] ? INF : 0.f;
	auto at = [&](int i, int j) -> float { return (i < 0 || j < 0 || i >= W || j >= H) ? 0.f : d[(size_t)j * W + i]; };
	for (int j = 0; j < H; j++)
		for (int i = 0; i < W; i++) {
			float &c = d[(size_t)j * W + i];
			if (c == 0.f) continue;
			c = std::min({ c, at(i - 1, j) + 1.f, at(i, j - 1) + 1.f, at(i - 1, j - 1) + D, at(i + 1, j - 1) + D });
		}
	for (int j = H - 1; j >= 0; j--)
		for (int i = W - 1; i >= 0; i--) {
			float &c = d[(size_t)j * W + i];
			if (c == 0.f) continue;
			c = std::min({ c, at(i + 1, j) + 1.f, at(i, j + 1) + 1.f, at(i + 1, j + 1) + D, at(i - 1, j + 1) + D });
		}
	for (size_t i = 0; i < d.size(); i++) {
		if (!in[i]) continue;
		float dist = std::max(0.f, (d[i] - 0.5f) * m->res);
		m->v[i] = (uint8_t)std::lround(smoothstep(0.f, falloff, dist) * 255.f);
	}
	return m;
}

// ---------------------------------------------------------------- layer params
struct AvoidRule {
	int layer = -1; // index into LayerSet::layers (must be higher priority = lower index)
	// Overlap offset in metres, added to the two footprint radii. > 0 keeps a gap, 0 = just don't overlap,
	// < 0 lets the footprints overlap by that much (the summed distance never drops below 0).
	float distance = 0.f;
	// D2 soft mode: instead of only keeping the footprints apart, the layer shrinks and thins out near the target.
	// Distances are measured from the edge of the target's footprint to the candidate's position.
	bool soft = false;
	float hard_core = 0.f; // nothing closer than this (m)
	float falloff = 2.f; // the effect fades out over this distance from the edge (m)
	float scale_at_edge = 0.3f; // scale multiplier right at the edge
	float density_at_edge = 0.2f; // density multiplier right at the edge
	std::vector<float> falloff_lut; // influence 1 (full effect) .. 0 (none) over t = 0 (edge) .. 1 (falloff); empty = linear
	// D2: only these mesh ids of the target layer count (empty = all of them). Applies to hard rules too.
	std::vector<int> only_mesh_ids;
};

// D9: the opposite of avoid: stay near the instances of a higher-priority layer.
struct AttractRule {
	int layer = -1; // index into the scene's layers (higher priority = lower index)
	float max_distance = 4.f; // m from the target's footprint edge; beyond it no influence
	float min_distance = 0.f; // m: nothing closer than this (keep out of the trunk)
	bool scale_with_target = false; // both distances follow the target instance's scale
	bool only_near = true; // nothing of this layer beyond max_distance
	float strength = 1.f; // density multiplier right at the target
	float softness = 1.f; // 0 = hard ring up to max_distance, 1 = smooth fade across the whole range
	std::vector<float> falloff_lut; // replaces softness: influence 1..0 over t = 0 (min) .. 1 (max distance)
	int orient = 0; // 0 none, 1 local +Z points away from the target, 2 toward it
	float inherit_scale = 0.f; // 0..1: how much of the target's scale the instance takes on
	std::vector<int> only_mesh_ids; // only these mesh ids of the target count (empty = all)
};

// F1 / D6 (first part): how a layer's instances change the terrain around them. Distances are in metres for an
// unscaled instance and grow with each instance's scale.
struct TerrainInfluence {
	bool enabled = false;
	int type = 0; // 0 mound (raise), 1 dip (lower)
	int shape = 1; // 0 circle (the layer's footprint), 1 object outline (LayerParams::footprints, circle when missing)
	float height = 0.3f; // m at full strength
	float offset = 0.15f; // m beyond the shape that is still at full height (< 0: inside the shape)
	float falloff = 1.f; // m: then fades to 0 over this distance
	float height_random = 0.3f; // 0..1: each instance's mound is up to this much lower
	float size_random = 0.25f; // 0..1: each instance's offset and falloff are up to this much smaller
	float noise_amount = 0.25f; // m: the edge wobbles in and out by up to this much
	float noise_scale = 1.5f; // m: size of the wobbles and bumps
	float bumpiness = 0.3f; // 0..1: the top goes up and down by up to this fraction of the height
	uint64_t seed = 0;
	float extent = 0.f; // mesh units: furthest outline point from the origin (set with the footprints; 0 = footprint)
};

struct LayerParams {
	std::string name;
	std::vector<int> mesh_ids; // owned Terrain3D mesh asset ids (variants)
	std::vector<float> mesh_weights; // D8: relative weight per mesh_ids entry (empty = all equal)
	uint64_t seed = 0;

	float density = 0.05f; // candidates per m^2 (one per jittered grid cell)
	float min_spacing = 0.f; // same-layer blue-noise spacing; 0 = off
	float footprint = 0.5f; // radius used for overlap rules (before scale)

	float scale_min = 0.8f, scale_max = 1.2f;
	float y_scale_variation = 0.f; // extra random stretch on Y, 0..1
	float yaw_random = 1.f; // 0..1 of full circle
	float tilt_max = 0.f; // radians of random tilt
	float align_to_normal = 0.f; // 0..1
	float sink = 0.f; // metres into the ground (scaled)
	float color_variation = 0.f; // darkening 0..1

	float slope_min = 0.f, slope_max = 90.f; // degrees
	float height_min = -1e9f, height_max = 1e9f;
	std::vector<int> allowed_tex; // empty = any
	std::vector<int> forbidden_tex;
	float tex_min_weight = 0.5f;

	bool noise_enabled = false;
	float noise_freq = 0.02f, noise_threshold = 0.5f, noise_softness = 0.1f;
	int noise_octaves = 3;

	// D4: soft fades by slope and height. Each is a lookup table of multipliers (0..1) sampled evenly over its domain
	// (slope: 0..90 degrees; height: height_curve_from..height_curve_to metres). Empty = 1 (no effect).
	// Density multipliers thin instances out (deterministic acceptance); scale multipliers shrink them.
	std::vector<float> slope_density, slope_scale, height_density, height_scale;
	float height_curve_from = 0.f, height_curve_to = 100.f;

	std::vector<AvoidRule> avoid;
	std::vector<AttractRule> attract; // D9
	bool ignore_soft_rules = false; // D2: soft avoid rules act like hard ones (full size, full density)
	bool use_raster = false; // dense layers: O(1) exclusion lookups
	float raster_res = 0.5f; // metres per texel

	// D7: a layer of an earlier TerrainScatter node, rebuilt here only so this node's rules can see it. It is placed
	// exactly as that node places it (same seed, same rules) but never emitted (never written by this node).
	bool emit = true;
	// D7: such a layer lives inside the earlier node's volumes, not this scene's: it brings its own masks.
	bool has_own_masks = false;
	std::shared_ptr<const Mask> own_region; // null = everywhere (that node scatters the whole terrain)
	std::vector<std::shared_ptr<const Mask>> own_holes;

	TerrainInfluence influence; // F1
	std::vector<std::shared_ptr<const Footprint>> footprints; // F1: ground outline per mesh slot (null = circle)

	// derived
	float max_radius() const { return footprint * scale_max; }
	float influence_reach() const {
		if (!influence.enabled) return 0.f;
		const float shape = influence.shape == 1 && influence.extent > 0.f ? influence.extent : footprint;
		return (shape + std::max(0.f, influence.offset) + std::max(0.f, influence.falloff)) * scale_max + std::max(0.f, influence.noise_amount);
	}
	bool rule_is_soft(const AvoidRule &a) const { return a.soft && !ignore_soft_rules; }
	bool has_hard_rules() const {
		for (const AvoidRule &a : avoid)
			if (!rule_is_soft(a)) return true;
		return false;
	}
	bool has_soft_rules() const {
		for (const AvoidRule &a : avoid)
			if (rule_is_soft(a)) return true;
		return false;
	}
	// D9: attraction can make a layer denser than its density, so candidates come from a denser grid and the
	// acceptance probability brings them back down (far from targets: exactly `density` again).
	float grid_multiplier() const {
		float g = 1.f;
		for (const AttractRule &a : attract) g = std::max(g, a.strength);
		return g;
	}
};

struct Instance {
	float ox, oy, oz; // output origin (world, after sink)
	float gx, gz; // ground position used for overlap tests
	float b[9]; // basis columns: x(3) y(3) z(3), includes scale
	float color; // brightness multiplier
	int mesh_slot; // index into layer.mesh_ids
	float r; // scaled footprint radius
	float rank; // blue-noise rank
};

// F1: height change one instance of L makes at (x, z). Mounds and dips scale with the instance; the shape is the
// object's ground outline (or its footprint circle), pushed out by `offset`, with per-instance randomness and noise.
inline float influence_value(const LayerParams &L, const Instance &o, float x, float z) {
	const TerrainInfluence &t = L.influence;
	const float s = L.footprint > 1e-6f ? o.r / L.footprint : 1.f;
	const float wx = x - o.gx, wz = z - o.gz;
	const float d2 = wx * wx + wz * wz;
	const float reach = L.influence_reach() * (s / std::max(1e-6f, L.scale_max)) + std::max(0.f, t.noise_amount);
	if (d2 >= reach * reach) return 0.f; // cheap circle test first
	// per-instance randomness, from the instance's position (deterministic)
	uint32_t bx, bz;
	std::memcpy(&bx, &o.gx, 4);
	std::memcpy(&bz, &o.gz, 4);
	const uint64_t ih = hash_i(t.seed, bx, bz, 31);
	const float ks = 1.f - std::min(1.f, std::max(0.f, t.size_random)) * u01(ih, 0);
	const float kh = 1.f - std::min(1.f, std::max(0.f, t.height_random)) * u01(ih, 1);
	// distance outside the shape (m)
	float d;
	const Footprint *fp = nullptr;
	if (t.shape == 1 && o.mesh_slot >= 0 && o.mesh_slot < (int)L.footprints.size()) fp = L.footprints[o.mesh_slot].get();
	if (fp) {
		// into the mesh's own XZ plane: inverse of the basis' XZ part (yaw, scale, a little tilt)
		const float a = o.b[0], b = o.b[6], c = o.b[2], e = o.b[8];
		const float det = a * e - b * c;
		if (std::fabs(det) < 1e-12f) return 0.f;
		const float lx = (e * wx - b * wz) / det, lz = (-c * wx + a * wz) / det;
		d = fp->distance(lx, lz) * std::sqrt(std::fabs(det));
	} else {
		d = std::sqrt(d2) - o.r;
	}
	const float ns = std::max(0.05f, t.noise_scale);
	if (t.noise_amount > 0.f) d -= t.noise_amount * (2.f * value_noise(t.seed ^ 0x51ED27ull, x / ns, z / ns) - 1.f);
	const float R = t.offset * s * ks, F = std::max(0.f, t.falloff) * s * ks;
	if (d >= R + F) return 0.f;
	const float v = F > 0.f ? 1.f - smoothstep(R, R + F, d) : (d < R ? 1.f : 0.f);
	float h = t.height * s * kh;
	if (t.bumpiness > 0.f) h *= std::max(0.f, 1.f + t.bumpiness * (2.f * value_noise(t.seed ^ 0xB0B5ull, x / ns + 17.3f, z / ns - 9.1f) - 1.f));
	return (t.type == 1 ? -h : h) * v;
}

struct CellResult {
	int cx = 0, cz = 0;
	std::vector<std::vector<Instance>> per_layer; // [layer] -> instances emitted by this cell
};

struct Scene {
	std::vector<LayerParams> layers; // sorted: index 0 = highest priority
	const TerrainView *terrain = nullptr; // not owned
	std::shared_ptr<const Mask> region; // optional: only scatter inside (null = everywhere)
	std::vector<std::shared_ptr<const Mask>> holes; // optional: never scatter inside
	// D5: protect-terrain areas (of every node on the terrain). Terrain changes are multiplied by 1 - mask there.
	std::vector<std::shared_ptr<const Mask>> protect;
	float cell_size() const { return 32.f * terrain->vertex_spacing; }
	bool has_influence() const {
		for (const LayerParams &L : layers)
			if (L.emit && L.influence.enabled) return true;
		return false;
	}
	float protect_factor(float x, float z) const {
		float p = 0.f;
		for (const auto &m : protect) p = std::max(p, m->sample(x, z));
		return p;
	}
};

// D4: linear lookup in an evenly sampled table of multipliers over t = 0..1. Empty = 1. Result clamped to 0..1.
inline float lut_sample(const std::vector<float> &p_lut, float p_t) {
	if (p_lut.empty()) return 1.f;
	if (p_lut.size() == 1) return std::min(1.f, std::max(0.f, p_lut[0]));
	const float t = std::min(1.f, std::max(0.f, p_t)) * (float)(p_lut.size() - 1);
	const size_t i = std::min((size_t)t, p_lut.size() - 2);
	const float f = t - (float)i;
	const float v = p_lut[i] + (p_lut[i + 1] - p_lut[i]) * f;
	return std::min(1.f, std::max(0.f, v));
}
inline float slope_degrees(const TerrainSample &ts) {
	return std::acos(std::min(1.f, std::max(-1.f, ts.ny))) * (180.f / 3.14159265f);
}
inline float height_t(const LayerParams &L, float y) {
	const float span = L.height_curve_to - L.height_curve_from;
	return span > 1e-6f ? (y - L.height_curve_from) / span : 0.f;
}
// D4: scale multiplier of a candidate from its ground (slope and height)
inline float env_scale(const LayerParams &L, const TerrainSample &ts) {
	if (L.slope_scale.empty() && L.height_scale.empty()) return 1.f;
	return lut_sample(L.slope_scale, slope_degrees(ts) / 90.f) * lut_sample(L.height_scale, height_t(L, ts.y));
}

// F1: combines cell_influence results into the delta to write, with the protect areas (D5) masked out.
inline void finish_cell_delta(const Scene &p_scene, int cx, int cz, const float *p_pos, const float *p_neg, float *r_out) {
	const int n = DeltaStore::N;
	const float vs = p_scene.terrain->vertex_spacing;
	for (int j = 0; j < n; j++)
		for (int i = 0; i < n; i++) {
			const int k = j * n + i;
			float h = p_pos[k] + p_neg[k];
			if (h != 0.f && !p_scene.protect.empty()) h *= 1.f - p_scene.protect_factor((cx * n + i) * vs, (cz * n + j) * vs);
			r_out[k] = h;
		}
}

// ---------------------------------------------------------------- generator
class CellGenerator {
public:
	explicit CellGenerator(const Scene &p_scene) :
			scene(p_scene) {}

	// All instances emitted by cell (cx, cz) for every layer.
	CellResult generate(int cx, int cz) {
		CellResult res;
		res.cx = cx;
		res.cz = cz;
		res.per_layer.resize(scene.layers.size());
		if (scene.region) {
			const float cs = scene.cell_size();
			if (!scene.region->intersects(cx * cs, cz * cs, (cx + 1) * cs, (cz + 1) * cs)) return res; // untouched cell
		}
		for (size_t i = 0; i < scene.layers.size(); i++) {
			if (!scene.layers[i].emit) continue; // D7: obstacle-only layer of an earlier node
			res.per_layer[i] = placed((int)i, cx, cz); // copy out of memo
		}
		return res;
	}

	// F1: this scene's terrain change for cell (cx, cz), 32 x 32 pixels (row-major, pixel (i, j) at world
	// ((cx*32+i)*spacing, (cz*32+j)*spacing)). Accumulates into r_pos (max) and r_neg (min), so several scenes (volumes)
	// combine the same way instances of one scene do. Protect masks are not applied here (see finish_cell_delta).
	void cell_influence(int cx, int cz, float *r_pos, float *r_neg) {
		const int n = DeltaStore::N;
		const float vs = scene.terrain->vertex_spacing;
		const float x0 = cx * n * vs, z0 = cz * n * vs, x1 = x0 + n * vs, z1 = z0 + n * vs;
		if (scene.region) { // nothing of this scene can reach a cell far from its volume
			float reach = 0.f;
			for (const LayerParams &L : scene.layers)
				if (L.emit) reach = std::max(reach, L.influence_reach());
			if (!scene.region->intersects(x0 - reach, z0 - reach, x1 + reach, z1 + reach)) return;
		}
		std::vector<Infl> infl;
		influences_near((int)scene.layers.size(), x0, z0, x1, z1, infl);
		if (infl.empty()) return;
		for (int j = 0; j < n; j++)
			for (int i = 0; i < n; i++) {
				const float x = (cx * n + i) * vs, z = (cz * n + j) * vs;
				float &p = r_pos[j * n + i], &q = r_neg[j * n + i];
				for (const Infl &f : infl) {
					const float v = influence_value(*f.L, *f.o, x, z);
					p = std::max(p, v);
					q = std::min(q, v);
				}
			}
	}

private:
	const Scene &scene;
	TerrainView::Cursor cursor;
	std::map<std::tuple<int, int, int>, std::vector<Instance>> memo;

	struct Cand {
		float x, z;
		uint64_t h;
		float rank;
		TerrainSample ts;
		float mul = 1.f; // D2 / D9: scale multiplier from soft avoid and inherit_scale
		bool has_yaw = false; // D9 orient: base yaw toward / away from the target
		float yaw = 0.f;
	};

	// Candidates of a layer in [x0,x1) x [z0,z1) from the global jittered grid.
	template <typename F>
	void for_each_candidate(const LayerParams &L, float x0, float z0, float x1, float z1, F &&fn) {
		float step = 1.f / std::sqrt(std::max(L.density * L.grid_multiplier(), 1e-6f));
		long long i0 = (long long)std::floor(x0 / step), i1 = (long long)std::floor(x1 / step);
		long long j0 = (long long)std::floor(z0 / step), j1 = (long long)std::floor(z1 / step);
		for (long long j = j0; j <= j1; j++) {
			for (long long i = i0; i <= i1; i++) {
				uint64_t h = hash_i(L.seed, i, j);
				float x = (float(i) + u01(h, 0)) * step;
				float z = (float(j) + u01(h, 1)) * step;
				if (x < x0 || x >= x1 || z < z0 || z >= z1) continue;
				fn(x, z, h);
			}
		}
	}

	struct Infl {
		const Instance *o;
		const LayerParams *L;
	};
	// F1: instances of the emitted, influencing layers placed before layer p_below (all layers: p_below = size) whose
	// mound / dip reaches the rect.
	void influences_near(int p_below, float x0, float z0, float x1, float z1, std::vector<Infl> &r_out) {
		for (int j = 0; j < p_below && j < (int)scene.layers.size(); j++) {
			const LayerParams &T = scene.layers[j];
			if (!T.emit || !T.influence.enabled) continue;
			std::vector<const Instance *> tmp;
			obstacles_near(j, x0, z0, x1, z1, T.influence_reach(), tmp);
			for (const Instance *o : tmp) r_out.push_back({ o, &T });
		}
	}
	// Mounds take the highest, dips the deepest value (overlapping mounds do not pile up), then protect areas mask.
	float influence_height(const std::vector<Infl> &p_infl, float x, float z) const {
		float pos = 0.f, neg = 0.f;
		for (const Infl &f : p_infl) {
			const float v = influence_value(*f.L, *f.o, x, z);
			pos = std::max(pos, v);
			neg = std::min(neg, v);
		}
		const float h = pos + neg;
		return h == 0.f || scene.protect.empty() ? h : h * (1.f - scene.protect_factor(x, z));
	}

	bool terrain_ok(const LayerParams &L, float x, float z, uint64_t h, TerrainSample &ts, const std::vector<Infl> *p_infl = nullptr) {
		// volume mask first: cheap O(1), rejects most points outside the shape
		float f = 1.f;
		const std::shared_ptr<const Mask> &region = L.has_own_masks ? L.own_region : scene.region;
		const std::vector<std::shared_ptr<const Mask>> &holes = L.has_own_masks ? L.own_holes : scene.holes;
		if (region) {
			f = region->sample(x, z);
			if (f <= 0.f) return false;
		}
		for (const auto &hm : holes) {
			f *= 1.f - hm->sample(x, z);
			if (f <= 0.f) return false;
		}
		if (f < 1.f && u01(h, 11) >= f) return false; // soft edge: thin out density
		if (!sample_terrain(*scene.terrain, x, z, ts, cursor)) return false;
		if (p_infl && !p_infl->empty()) ts.y += influence_height(*p_infl, x, z); // F1: sits on the mounds of earlier layers
		if (ts.y < L.height_min || ts.y > L.height_max) return false;
		float slope = std::acos(std::min(1.f, std::max(-1.f, ts.ny))) * (180.f / 3.14159265f);
		if (slope < L.slope_min || slope > L.slope_max) return false;
		if (!L.allowed_tex.empty() || !L.forbidden_tex.empty()) {
			float wb = ts.base == ts.overlay ? 1.f : 1.f - ts.blend;
			float wo = ts.base == ts.overlay ? 0.f : ts.blend;
			auto weight = [&](int id) { return (ts.base == id ? wb : 0.f) + (ts.overlay == id ? wo : 0.f); };
			for (int id : L.forbidden_tex)
				if (weight(id) >= L.tex_min_weight * 0.5f) return false; // forbidden is stricter
			if (!L.allowed_tex.empty()) {
				bool ok = false;
				for (int id : L.allowed_tex)
					if (weight(id) >= L.tex_min_weight) { ok = true; break; }
				if (!ok) return false;
			}
		}
		if (!L.slope_density.empty() || !L.height_density.empty()) { // D4: soft fade by slope / height
			const float m = lut_sample(L.slope_density, slope / 90.f) * lut_sample(L.height_density, height_t(L, ts.y));
			if (u01(h, 12) >= m) return false;
		}
		if (L.noise_enabled) {
			float n = fbm(L.seed ^ 0x6A09E667ull, x * L.noise_freq, z * L.noise_freq, L.noise_octaves);
			float m = smoothstep(L.noise_threshold - L.noise_softness, L.noise_threshold + L.noise_softness, n);
			if (u01(h, 2) >= m) return false;
		}
		return true;
	}

	// Instances of layer li emitted by cell (cx,cz). Memoised; recursion only goes to higher-priority layers.
	const std::vector<Instance> &placed(int li, int cx, int cz) {
		auto key = std::make_tuple(li, cx, cz);
		auto it = memo.find(key);
		if (it != memo.end()) return it->second;

		const LayerParams &L = scene.layers[li];
		const float cs = scene.cell_size();
		const float x0 = cx * cs, z0 = cz * cs, x1 = x0 + cs, z1 = z0 + cs;

		// 0) D9: targets of the attract rules. A layer that only lives near its targets skips cells without any.
		std::vector<std::vector<const Instance *>> attract_obs(L.attract.size());
		if (!L.attract.empty()) {
			bool all_only_near = true, any = false;
			for (size_t r = 0; r < L.attract.size(); r++) {
				const AttractRule &a = L.attract[r];
				all_only_near = all_only_near && a.only_near;
				if (a.layer < 0 || a.layer >= (int)scene.layers.size()) continue;
				std::vector<const Instance *> tmp;
				obstacles_near(a.layer, x0, z0, x1, z1, attract_reach(a), tmp);
				for (const Instance *o : tmp)
					if (mesh_matches(a.only_mesh_ids, a.layer, *o)) attract_obs[r].push_back(o);
				any = any || !attract_obs[r].empty();
			}
			if (all_only_near && !any) return memo.emplace(key, std::vector<Instance>()).first->second;
		}

		// F1: mounds and dips of layers placed before this one, so this layer sits on them
		std::vector<Infl> infl;
		influences_near(li, x0 - L.min_spacing, z0 - L.min_spacing, x1 + L.min_spacing, z1 + L.min_spacing, infl);

		// 1) own candidates (+ neighbours within min_spacing for blue-noise ranking)
		std::vector<Cand> own;
		for_each_candidate(L, x0, z0, x1, z1, [&](float x, float z, uint64_t h) {
			Cand c{ x, z, h, u01(h, 3), {} };
			if (terrain_ok(L, x, z, h, c.ts, &infl)) own.push_back(c);
		});

		if (L.min_spacing > 0.f && !own.empty()) {
			std::vector<Cand> near_;
			const float m = L.min_spacing;
			for_each_candidate(L, x0 - m, z0 - m, x1 + m, z1 + m, [&](float x, float z, uint64_t h) {
				Cand c{ x, z, h, u01(h, 3), {} };
				if (terrain_ok(L, x, z, h, c.ts, &infl)) near_.push_back(c);
			});
			const float m2 = m * m;
			std::vector<Cand> kept;
			for (const Cand &p : own) {
				bool ok = true;
				for (const Cand &q : near_) {
					if (q.h == p.h) continue;
					float dx = q.x - p.x, dz = q.z - p.z;
					if (dx * dx + dz * dz < m2 && q.rank < p.rank) { ok = false; break; }
				}
				if (ok) kept.push_back(p);
			}
			own.swap(kept);
		}

		// 2a) D2 soft avoid and D9 attract: thin out, shrink, orient
		if (L.has_soft_rules() || !L.attract.empty()) own = apply_soft(L, own, attract_obs, x0, z0, x1, z1);

		// 2b) overlap rules against higher-priority layers
		std::vector<Cand> accepted;
		if (!L.has_hard_rules()) {
			accepted.swap(own);
		} else if (L.use_raster) {
			accepted = filter_raster(L, own, x0, z0, x1, z1);
		} else {
			accepted = filter_exact(L, own, x0, z0, x1, z1);
		}

		// 3) finalize transforms
		std::vector<Instance> out;
		out.reserve(accepted.size());
		for (const Cand &c : accepted) out.push_back(finalize(L, c));
		return memo.emplace(key, std::move(out)).first->second;
	}

	// Collect obstacle instances of layer `ol` whose influence can reach the rect.
	void obstacles_near(int ol, float x0, float z0, float x1, float z1, float reach, std::vector<const Instance *> &out) {
		const float cs = scene.cell_size();
		int ca = (int)std::floor((x0 - reach) / cs), cb = (int)std::floor((x1 + reach) / cs);
		int da = (int)std::floor((z0 - reach) / cs), db = (int)std::floor((z1 + reach) / cs);
		for (int dz = da; dz <= db; dz++)
			for (int dx = ca; dx <= cb; dx++) {
				const std::vector<Instance> &v = placed(ol, dx, dz);
				for (const Instance &o : v) out.push_back(&o);
			}
	}

	std::vector<Cand> filter_exact(const LayerParams &L, const std::vector<Cand> &in, float x0, float z0, float x1, float z1) {
		std::vector<const Instance *> obs;
		std::vector<std::pair<const Instance *, float>> list; // obstacle, extra distance
		for (const AvoidRule &a : L.avoid) {
			if (a.layer < 0 || a.layer >= (int)scene.layers.size() || L.rule_is_soft(a)) continue;
			float r = std::max(0.f, scene.layers[a.layer].max_radius() + a.distance + L.max_radius());
			std::vector<const Instance *> tmp;
			obstacles_near(a.layer, x0, z0, x1, z1, r, tmp);
			for (auto *o : tmp)
				if (mesh_matches(a.only_mesh_ids, a.layer, *o)) list.push_back({ o, a.distance });
		}
		std::vector<Cand> out;
		for (const Cand &c : in) {
			float rp = L.footprint * lerp_scale(L, c.h) * env_scale(L, c.ts) * c.mul; // D4 / D2: footprint shrinks with the instance
			bool ok = true;
			for (auto &pr : list) {
				const Instance &o = *pr.first;
				float dx = o.gx - c.x, dz = o.gz - c.z;
				float rr = o.r + pr.second + rp;
				if (rr <= 0.f) continue; // negative offset larger than both footprints: nothing can collide
				if (dx * dx + dz * dz < rr * rr) { ok = false; break; }
			}
			if (ok) out.push_back(c);
		}
		return out;
	}

	std::vector<Cand> filter_raster(const LayerParams &L, const std::vector<Cand> &in, float x0, float z0, float x1, float z1) {
		const float res = std::max(0.05f, L.raster_res);
		const int n = (int)std::ceil((x1 - x0) / res);
		std::vector<uint8_t> mask((size_t)n * n, 0);
		for (const AvoidRule &a : L.avoid) {
			if (a.layer < 0 || a.layer >= (int)scene.layers.size() || L.rule_is_soft(a)) continue;
			float reachMax = std::max(0.f, scene.layers[a.layer].max_radius() + a.distance + L.footprint);
			std::vector<const Instance *> tmp;
			obstacles_near(a.layer, x0, z0, x1, z1, reachMax, tmp);
			for (const Instance *o : tmp) {
				if (!mesh_matches(a.only_mesh_ids, a.layer, *o)) continue;
				float R = o->r + a.distance + L.footprint;
				if (R <= 0.f) continue; // negative offset larger than both footprints
				int ia = std::max(0, (int)std::floor((o->gx - R - x0) / res));
				int ib = std::min(n - 1, (int)std::floor((o->gx + R - x0) / res));
				int ja = std::max(0, (int)std::floor((o->gz - R - z0) / res));
				int jb = std::min(n - 1, (int)std::floor((o->gz + R - z0) / res));
				float R2 = R * R;
				for (int j = ja; j <= jb; j++) {
					float tz = z0 + (j + 0.5f) * res - o->gz;
					for (int i = ia; i <= ib; i++) {
						float tx = x0 + (i + 0.5f) * res - o->gx;
						if (tx * tx + tz * tz < R2) mask[(size_t)j * n + i] = 1;
					}
				}
			}
		}
		std::vector<Cand> out;
		out.reserve(in.size());
		for (const Cand &c : in) {
			int i = std::min(n - 1, std::max(0, (int)((c.x - x0) / res)));
			int j = std::min(n - 1, std::max(0, (int)((c.z - z0) / res)));
			if (!mask[(size_t)j * n + i]) out.push_back(c);
		}
		return out;
	}

	bool mesh_matches(const std::vector<int> &p_only, int p_layer, const Instance &o) const {
		if (p_only.empty()) return true;
		const LayerParams &T = scene.layers[p_layer];
		if (o.mesh_slot < 0 || o.mesh_slot >= (int)T.mesh_ids.size()) return false;
		return std::find(p_only.begin(), p_only.end(), T.mesh_ids[o.mesh_slot]) != p_only.end();
	}
	float target_scale(int p_layer, const Instance &o) const {
		const float f = scene.layers[p_layer].footprint;
		return f > 1e-6f ? o.r / f : 1.f;
	}
	float attract_reach(const AttractRule &a) const {
		const LayerParams &T = scene.layers[a.layer];
		return T.max_radius() + std::max(0.f, a.max_distance) * (a.scale_with_target ? T.scale_max : 1.f);
	}

	// D2 / D9: one pass over the candidates. Soft avoid rules multiply scale and density by how close the nearest
	// target is; attract rules raise density near their targets (the strongest rule wins) and may orient and scale the
	// instance after the target it is tied to. Every choice comes from the candidate's own hash: no seams.
	std::vector<Cand> apply_soft(const LayerParams &L, const std::vector<Cand> &in, const std::vector<std::vector<const Instance *>> &attract_obs,
			float x0, float z0, float x1, float z1) {
		std::vector<std::pair<const AvoidRule *, std::vector<const Instance *>>> soft;
		for (const AvoidRule &a : L.avoid) {
			if (!L.rule_is_soft(a) || a.layer < 0 || a.layer >= (int)scene.layers.size()) continue;
			std::vector<const Instance *> tmp, keep;
			obstacles_near(a.layer, x0, z0, x1, z1, scene.layers[a.layer].max_radius() + std::max(a.hard_core, a.falloff), tmp);
			for (const Instance *o : tmp)
				if (mesh_matches(a.only_mesh_ids, a.layer, *o)) keep.push_back(o);
			soft.push_back({ &a, std::move(keep) });
		}
		const float grid = L.grid_multiplier();
		std::vector<Cand> out;
		out.reserve(in.size());
		for (Cand c : in) {
			float dens = 1.f;
			bool ok = true;
			for (const auto &sr : soft) {
				const AvoidRule &a = *sr.first;
				float d = 1e30f; // nearest edge distance
				for (const Instance *o : sr.second) {
					const float dx = o->gx - c.x, dz = o->gz - c.z;
					d = std::min(d, std::sqrt(dx * dx + dz * dz) - o->r);
				}
				if (d < a.hard_core) { ok = false; break; }
				if (a.falloff <= 0.f || d >= a.falloff) continue;
				const float t = std::max(0.f, d) / a.falloff;
				const float infl = a.falloff_lut.empty() ? 1.f - t : lut_sample(a.falloff_lut, t);
				c.mul *= 1.f - (1.f - std::max(0.f, a.scale_at_edge)) * infl;
				dens *= 1.f - (1.f - std::min(1.f, std::max(0.f, a.density_at_edge))) * infl;
			}
			if (!ok) continue;
			if (!L.attract.empty()) {
				float best = -1.f; // strongest rule factor
				const Instance *tie = nullptr; // target the instance is tied to (strongest influence)
				const AttractRule *tie_rule = nullptr;
				float tie_infl = -1.f;
				for (size_t r = 0; r < L.attract.size() && ok; r++) {
					const AttractRule &a = L.attract[r];
					if (a.layer < 0 || a.layer >= (int)scene.layers.size()) continue;
					float infl = 0.f;
					const Instance *near_ = nullptr;
					for (const Instance *o : attract_obs[r]) {
						const float k = a.scale_with_target ? target_scale(a.layer, *o) : 1.f;
						const float mind = a.min_distance * k, maxd = a.max_distance * k;
						const float dx = o->gx - c.x, dz = o->gz - c.z;
						const float d = std::sqrt(dx * dx + dz * dz) - o->r;
						if (d < mind) { ok = false; break; }
						if (d > maxd) continue;
						const float t = maxd > mind ? (d - mind) / (maxd - mind) : 0.f;
						const float v = !a.falloff_lut.empty() ? lut_sample(a.falloff_lut, t) : 1.f - smoothstep(1.f - std::min(1.f, std::max(0.f, a.softness)), 1.f, t);
						if (v > infl || !near_) { infl = std::max(infl, v); near_ = o; }
					}
					if (!ok) break;
					const float f = a.only_near ? a.strength * infl : 1.f + (a.strength - 1.f) * infl;
					best = std::max(best, f);
					if (near_ && infl > tie_infl) { tie_infl = infl; tie = near_; tie_rule = &a; }
				}
				if (!ok) continue;
				dens *= std::max(0.f, best) / grid;
				if (tie && tie_rule) {
					if (tie_rule->orient != 0) {
						float dx = c.x - tie->gx, dz = c.z - tie->gz; // away
						if (tie_rule->orient == 2) { dx = -dx; dz = -dz; }
						if (dx * dx + dz * dz > 1e-8f) {
							c.has_yaw = true;
							c.yaw = std::atan2(-dx, dz); // yaw 0 = local +Z along world +Z (see finalize)
						}
					}
					if (tie_rule->inherit_scale > 0.f) c.mul *= 1.f + (target_scale(tie_rule->layer, *tie) - 1.f) * std::min(1.f, tie_rule->inherit_scale);
				}
			}
			if (dens < 1.f && u01(c.h, 13) >= dens) continue;
			out.push_back(c);
		}
		return out;
	}

	static float lerp_scale(const LayerParams &L, uint64_t h) { return L.scale_min + (L.scale_max - L.scale_min) * u01(h, 4); }

	Instance finalize(const LayerParams &L, const Cand &c) {
		Instance in{};
		const float s = lerp_scale(L, c.h) * env_scale(L, c.ts) * c.mul; // D4: smaller on steep / high ground; D2 / D9
		const float ys = s * (1.f + L.y_scale_variation * (u01(c.h, 5) * 2.f - 1.f));
		// up vector: blend world-up with terrain normal, then random tilt
		float ux = c.ts.nx * L.align_to_normal, uy = 1.f + (c.ts.ny - 1.f) * L.align_to_normal, uz = c.ts.nz * L.align_to_normal;
		if (L.tilt_max > 0.f) {
			float ta = L.tilt_max * u01(c.h, 6), td = 6.2831853f * u01(c.h, 7);
			ux += std::sin(ta) * std::cos(td);
			uz += std::sin(ta) * std::sin(td);
		}
		float ul = std::sqrt(ux * ux + uy * uy + uz * uz);
		ux /= ul; uy /= ul; uz /= ul;
		// right = normalize(cross(up, ref))
		float rx, ry, rz;
		if (std::fabs(uz) < 0.99f) { rx = uy; ry = -ux; rz = 0.f; /* up x (0,0,1) */ }
		else { rx = 0.f; ry = uz; rz = -uy; /* up x (1,0,0) */ }
		float rl = std::sqrt(rx * rx + ry * ry + rz * rz);
		rx /= rl; ry /= rl; rz /= rl;
		// forward = cross(right, up)
		float fx = ry * uz - rz * uy, fy = rz * ux - rx * uz, fz = rx * uy - ry * ux;
		// yaw around up
		// D9 orient: yaw_random then spreads around the direction (0.1 = +-18 degrees) instead of the full circle
		float yaw = c.has_yaw ? c.yaw + 6.2831853f * L.yaw_random * (u01(c.h, 8) - 0.5f) : 6.2831853f * L.yaw_random * u01(c.h, 8);
		float cy = std::cos(yaw), sy = std::sin(yaw);
		float r2x = rx * cy + fx * sy, r2y = ry * cy + fy * sy, r2z = rz * cy + fz * sy;
		// z axis = x cross y = r2 cross up (right-handed, like Godot's Basis). The old code used up cross r2,
		// which is the negated vector: the basis was mirrored (determinant < 0) and normals/winding came out flipped.
		float f2x = r2y * uz - r2z * uy, f2y = r2z * ux - r2x * uz, f2z = r2x * uy - r2y * ux;
		in.b[0] = r2x * s; in.b[1] = r2y * s; in.b[2] = r2z * s;
		in.b[3] = ux * ys; in.b[4] = uy * ys; in.b[5] = uz * ys;
		in.b[6] = f2x * s; in.b[7] = f2y * s; in.b[8] = f2z * s;
		in.ox = c.x - ux * L.sink * s;
		in.oy = c.ts.y - uy * L.sink * s;
		in.oz = c.z - uz * L.sink * s;
		in.r = L.footprint * s;
		in.rank = c.rank;
		in.color = 1.f - L.color_variation * u01(c.h, 9);
		in.mesh_slot = L.mesh_ids.empty() ? 0 : pick_weighted(L.mesh_weights, (int)L.mesh_ids.size(), u01(c.h, 10)); // D8 weights
		in.gx = c.x;
		in.gz = c.z;
		return in;
	}
};

} // namespace sc
