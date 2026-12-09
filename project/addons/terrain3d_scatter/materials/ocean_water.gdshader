// Terrain3D Scatter: open-ocean surface with distance LOD (near = waves+foam+refraction, far = cheap).
// Wave displacement must stay in sync with src/core/ocean_waves.h (get_ocean_height_at).
shader_type spatial;
render_mode blend_mix, depth_draw_always, cull_disabled, diffuse_burley, specular_schlick_ggx;

group_uniforms colour;
uniform vec3 absorption = vec3(0.28, 0.07, 0.045);
uniform vec3 scatter_color : source_color = vec3(0.02, 0.08, 0.12);
uniform float turbidity : hint_range(0.0, 4.0) = 0.35;

group_uniforms waves;
uniform float wave_amp = 0.45;
uniform float wave_length = 28.0;
uniform float wave_speed = 1.2;
uniform float wave_chop = 0.55;
uniform float patch_amp = 0.4;
uniform float patch_scale = 180.0;
/** Seconds; kept in sync with TerrainScatter::get_ocean_height_at. */
uniform float ocean_time = 0.0;
/** How many lake AABB holes to skip (0..8). */
uniform int lake_count = 0;
uniform vec4 lake_rect_0 = vec4(0.0);
uniform vec4 lake_rect_1 = vec4(0.0);
uniform vec4 lake_rect_2 = vec4(0.0);
uniform vec4 lake_rect_3 = vec4(0.0);
uniform vec4 lake_rect_4 = vec4(0.0);
uniform vec4 lake_rect_5 = vec4(0.0);
uniform vec4 lake_rect_6 = vec4(0.0);
uniform vec4 lake_rect_7 = vec4(0.0);
/** 0 near (full), 1 mid, 2 far (cheap). */
instance uniform float lod_tier = 0.0;

group_uniforms surface;
uniform float roughness : hint_range(0.0, 1.0) = 0.04;
uniform float refraction : hint_range(0.0, 0.2) = 0.04;
uniform float shore_fade = 0.35;
uniform float foam_depth = 1.2;
uniform float foam_amount : hint_range(0.0, 2.0) = 0.85;
uniform vec3 foam_color : source_color = vec3(0.92, 0.94, 0.93);
uniform sampler2D foam_noise : filter_linear_mipmap, repeat_enable, hint_default_white;
uniform float reflectivity = 1.15;

uniform sampler2D screen_tex : hint_screen_texture, filter_linear_mipmap, repeat_disable;
uniform sampler2D depth_tex : hint_depth_texture, filter_nearest, repeat_disable;

varying vec3 world_pos;
varying float wave_h;
varying float patch_f;

float ocean_hash2(vec2 p) {
	return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

float ocean_patch_factor(vec2 xz, float scale) {
	float s = max(8.0, scale);
	vec2 i = floor(xz / s);
	vec2 f = fract(xz / s);
	float a = ocean_hash2(i);
	float b = ocean_hash2(i + vec2(1.0, 0.0));
	float c = ocean_hash2(i + vec2(0.0, 1.0));
	float d = ocean_hash2(i + vec2(1.0, 1.0));
	vec2 u = f * f * (3.0 - 2.0 * f);
	return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

float ocean_displacement(vec2 xz, float time) {
	float wl = max(4.0, wave_length);
	float k1 = 6.2831853 / wl;
	float k2 = 6.2831853 / (wl * 0.47);
	float k3 = 6.2831853 / (wl * 1.9);
	float w1 = wave_speed * k1;
	float w2 = wave_speed * 1.15 * k2;
	float w3 = wave_speed * 0.85 * k3;
	float patch = ocean_patch_factor(xz, patch_scale);
	float amp = wave_amp * (1.0 + patch_amp * patch);
	float h = 0.0;
	h += amp * 0.55 * sin(k1 * (xz.x * 0.82 + xz.y * 0.57) + time * w1);
	h += amp * 0.28 * sin(k2 * (xz.x * -0.55 + xz.y * 0.84) + time * w2);
	h += amp * 0.17 * sin(k3 * (xz.x * 0.31 + xz.y * -0.95) + time * w3);
	if (wave_chop > 0.01) h *= 1.0 + wave_chop * 0.35 * h / max(0.05, amp);
	return h;
}

vec3 scene_view(vec2 p_uv, mat4 p_inv_proj) {
	float d = texture(depth_tex, p_uv).r;
	vec4 v = p_inv_proj * vec4(p_uv * 2.0 - 1.0, d, 1.0);
	return v.xyz / v.w;
}

void vertex() {
	world_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	float lod = lod_tier;
	float h = 0.0;
	if (lod < 1.5) {
		h = ocean_displacement(world_pos.xz, ocean_time);
		if (lod > 0.5) h *= 0.45; // mid: softer displacement
	}
	wave_h = h;
	patch_f = ocean_patch_factor(world_pos.xz, patch_scale);
	VERTEX.y += h;
	if (lod < 1.5) {
		float e = 0.35;
		float hx0 = ocean_displacement(world_pos.xz + vec2(-e, 0.0), ocean_time);
		float hx1 = ocean_displacement(world_pos.xz + vec2(e, 0.0), ocean_time);
		float hz0 = ocean_displacement(world_pos.xz + vec2(0.0, -e), ocean_time);
		float hz1 = ocean_displacement(world_pos.xz + vec2(0.0, e), ocean_time);
		if (lod > 0.5) {
			hx0 *= 0.45;
			hx1 *= 0.45;
			hz0 *= 0.45;
			hz1 *= 0.45;
		}
		// model-space normal so Godot can transform it correctly
		NORMAL = normalize(vec3(-(hx1 - hx0) / (2.0 * e), 1.0, -(hz1 - hz0) / (2.0 * e)));
	}
	world_pos.y += h;
}

bool inside_lake_hole(vec2 xz) {
	vec4 rects[8] = vec4[](lake_rect_0, lake_rect_1, lake_rect_2, lake_rect_3, lake_rect_4, lake_rect_5, lake_rect_6, lake_rect_7);
	int n = clamp(lake_count, 0, 8);
	for (int i = 0; i < n; i++) {
		vec4 r = rects[i];
		if (xz.x >= r.x && xz.y >= r.y && xz.x <= r.z && xz.y <= r.w) return true;
	}
	return false;
}

void fragment() {
	if (inside_lake_hole(world_pos.xz)) discard;

	float lod = lod_tier;
	float dist = length(VERTEX);
	vec3 geo_n = NORMAL;
	vec3 surf_n = normalize((INV_VIEW_MATRIX * vec4(geo_n, 0.0)).xyz);
	if (surf_n.y < 0.0) surf_n = -surf_n;
	vec3 surf_v = VERTEX;
	vec3 surf_w = (INV_VIEW_MATRIX * vec4(surf_v, 1.0)).xyz;
	vec3 bed_v = scene_view(SCREEN_UV, INV_PROJECTION_MATRIX);
	vec3 bed_w = (INV_VIEW_MATRIX * vec4(bed_v, 1.0)).xyz;
	float depth_here = max(0.0, dot(surf_w - bed_w, surf_n));

	// Far LOD: cheap colour + Fresnel, no refraction / foam detail
	if (lod > 1.5) {
		float ndv = clamp(dot(normalize(NORMAL), VIEW), 0.0, 1.0);
		vec3 deep = scatter_color * 1.6;
		ALBEDO = deep;
		EMISSION = deep * 0.35;
		METALLIC = 0.0;
		SPECULAR = clamp(0.3 * reflectivity, 0.0, 1.0);
		ROUGHNESS = 0.12;
		ALPHA = 0.92;
		return;
	}

	vec2 nxy = vec2(0.0);
	if (lod < 0.5) {
		float e = 0.4;
		float hx0 = ocean_displacement(world_pos.xz + vec2(-e, 0.0), ocean_time);
		float hx1 = ocean_displacement(world_pos.xz + vec2(e, 0.0), ocean_time);
		float hz0 = ocean_displacement(world_pos.xz + vec2(0.0, -e), ocean_time);
		float hz1 = ocean_displacement(world_pos.xz + vec2(0.0, e), ocean_time);
		nxy = vec2(-(hx1 - hx0), -(hz1 - hz0)) / (2.0 * e);
	}

	vec2 ruv = SCREEN_UV;
	float rdepth = depth_here;
	vec3 bed = textureLod(screen_tex, SCREEN_UV, 0.0).rgb;
	if (lod < 0.5 && refraction > 0.001) {
		ruv = SCREEN_UV + nxy * refraction * clamp(depth_here * 1.2, 0.0, 1.0) / (1.0 + dist * 0.03);
		vec3 rbed_v = scene_view(ruv, INV_PROJECTION_MATRIX);
		if (rbed_v.z > surf_v.z - 0.01) {
			ruv = SCREEN_UV;
			rbed_v = bed_v;
		}
		vec3 rbed_w = (INV_VIEW_MATRIX * vec4(rbed_v, 1.0)).xyz;
		rdepth = max(0.0, dot(surf_w - rbed_w, surf_n));
		bed = textureLod(screen_tex, ruv, 0.0).rgb;
	}

	float path = max(0.0, length(bed_v) - length(surf_v)) + rdepth;
	vec3 sigma = absorption * (1.0 + turbidity);
	vec3 trans = exp(-sigma * path);
	vec3 inscatter = scatter_color * (1.0 + turbidity * 0.5) * (1.0 - trans);

	float shallow = 1.0 - smoothstep(0.0, foam_depth, depth_here);
	float foam = 0.0;
	if (lod < 0.5) {
		float lace = texture(foam_noise, world_pos.xz * 0.08 + vec2(TIME * 0.03, TIME * -0.02)).r;
		float shore_swash = shallow * foam_amount * mix(0.4, 1.0, lace);
		float chop_foam = smoothstep(0.15, 0.55, length(nxy)) * (0.25 + 0.5 * patch_f) * foam_amount * 0.35;
		foam = clamp(max(shore_swash, chop_foam), 0.0, 1.0);
	} else {
		foam = shallow * foam_amount * 0.35;
	}

	float ndv = clamp(dot(normalize(NORMAL), VIEW), 0.0, 1.0);
	float fres = clamp((0.02 + 0.98 * pow(1.0 - ndv, 5.0)) * reflectivity, 0.0, 1.0);

	EMISSION = bed * trans * (1.0 - fres) * (1.0 - foam);
	ALBEDO = mix(inscatter, foam_color, foam);
	METALLIC = 0.0;
	SPECULAR = clamp(0.28 * reflectivity, 0.0, 1.0);
	ROUGHNESS = mix(roughness + (lod > 0.5 ? 0.06 : 0.0), 0.85, foam);
	ALPHA = clamp(depth_here / max(0.02, shore_fade), 0.0, 1.0);
}
