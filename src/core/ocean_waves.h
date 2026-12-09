// Deterministic ocean surface height / normal for the clipmap shader (mirrored) and get_ocean_height_at.
// Engine-free; unit-tested in tests/core_test.cpp.
#pragma once

#include <cmath>

namespace sc {

struct OceanWaveParams {
	float sea_level = 0.f;
	float amplitude = 0.45f;
	float wavelength = 28.f;
	float speed = 1.2f;
	float chop = 0.55f;
	float patch_amp = 0.4f; // extra height in rough patches
	float patch_scale = 180.f;
};

inline float ocean_hash2(float x, float z) {
	const float n = std::sin(x * 127.1f + z * 311.7f) * 43758.5453f;
	return n - std::floor(n);
}

// 0..1 soft patches (stormier sectors).
inline float ocean_patch_factor(float x, float z, float scale) {
	const float s = std::max(8.f, scale);
	const float ix = std::floor(x / s), iz = std::floor(z / s);
	const float fx = (x / s) - ix, fz = (z / s) - iz;
	const float a = ocean_hash2(ix, iz);
	const float b = ocean_hash2(ix + 1.f, iz);
	const float c = ocean_hash2(ix, iz + 1.f);
	const float d = ocean_hash2(ix + 1.f, iz + 1.f);
	const float ux = fx * fx * (3.f - 2.f * fx);
	const float uz = fz * fz * (3.f - 2.f * fz);
	const float ab = a + (b - a) * ux;
	const float cd = c + (d - c) * ux;
	return ab + (cd - ab) * uz;
}

// Vertical displacement for get_ocean_height_at (flotation). Visuals use river_water normals.
inline float ocean_displacement(float x, float z, float time, const OceanWaveParams &p) {
	const float wl = std::max(4.f, p.wavelength);
	const float k1 = 6.2831853f / wl;
	const float k2 = 6.2831853f / (wl * 0.47f);
	const float k3 = 6.2831853f / (wl * 1.9f);
	const float w1 = p.speed * k1;
	const float w2 = p.speed * 1.15f * k2;
	const float w3 = p.speed * 0.85f * k3;
	const float patch = ocean_patch_factor(x, z, p.patch_scale);
	const float amp = p.amplitude * (1.f + p.patch_amp * patch);
	float h = 0.f;
	h += amp * 0.55f * std::sin(k1 * (x * 0.82f + z * 0.57f) + time * w1);
	h += amp * 0.28f * std::sin(k2 * (x * -0.55f + z * 0.84f) + time * w2);
	h += amp * 0.17f * std::sin(k3 * (x * 0.31f + z * -0.95f) + time * w3);
	// mild chop: sharpen crests without horizontal Gerstner offset (keeps API simple for boats)
	if (p.chop > 0.01f) h *= 1.f + p.chop * 0.35f * h / std::max(0.05f, amp);
	return h;
}

inline float ocean_height_y(float x, float z, float time, const OceanWaveParams &p) {
	return p.sea_level + ocean_displacement(x, z, time, p);
}

// Approximate unit normal from finite differences (points upward).
inline void ocean_normal(float x, float z, float time, const OceanWaveParams &p, float &r_nx, float &r_ny, float &r_nz) {
	const float e = 0.35f;
	const float hx0 = ocean_displacement(x - e, z, time, p);
	const float hx1 = ocean_displacement(x + e, z, time, p);
	const float hz0 = ocean_displacement(x, z - e, time, p);
	const float hz1 = ocean_displacement(x, z + e, time, p);
	const float dx = (hx1 - hx0) / (2.f * e);
	const float dz = (hz1 - hz0) / (2.f * e);
	float nx = -dx, ny = 1.f, nz = -dz;
	const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
	if (len > 1e-6f) {
		nx /= len;
		ny /= len;
		nz /= len;
	}
	r_nx = nx;
	r_ny = ny;
	r_nz = nz;
}

} // namespace sc
