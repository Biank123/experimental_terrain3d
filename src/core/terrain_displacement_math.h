// Terrain3D's texture displacement, as its displacement buffer shader works it out. Engine-free, unit-tested.
#pragma once

#include <algorithm>
#include <cmath>

namespace sc {

// Metres a texture moves the ground (along its normal, before the material's displacement_scale). p_h: the texture's
// height (albedo alpha, 0..1); p_offset, p_scale: the asset's displacement_offset / _scale; p_uv_scale: its uv_scale;
// p_control_scale: the control map's scale (1 = none).
inline float t3d_displacement(float p_h, float p_offset, float p_scale, float p_uv_scale, float p_control_scale) {
	const float hs = p_scale * 0.04f / std::max(1e-4f, p_control_scale * p_uv_scale);
	const float v = std::min(1.f, std::max(0.f, p_h * hs + 0.5f + p_offset * hs - 0.5f * hs));
	return (v - 0.5f) * 2.f;
}

// How much one texture of one control point counts: sharper than a plain blend, so the higher texture wins.
inline float t3d_height_weight(float p_weight, float p_id_weight, float p_h, float p_sharpness) {
	const float x = p_weight + p_id_weight + p_h;
	return x <= 0.f ? 0.f : std::exp2(p_sharpness * std::log2(x)) * p_weight;
}

} // namespace sc
