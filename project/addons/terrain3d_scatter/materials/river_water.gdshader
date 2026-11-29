// Terrain3D Scatter (E1): default river water for ScatterPath meshes with mesh_type "Water surface".
//
// What makes it look like water:
//   - light is absorbed with the distance it travels through the water (Beer-Lambert, per colour: red goes first),
//     so shallow water is clear and shows the bed, deep water turns green-blue and dark;
//   - the bed is seen refracted through the waves (screen texture), never objects above the surface;
//   - Fresnel: reflections of the sky and surroundings (Godot's own: sky, reflection probes, SSR) take over at
//     grazing angles, the water is see-through when you look down into it;
//   - two layers of wave normals flow downstream (UV2 runs along the path in metres, so draw rivers from the spring
//     to the mouth), faster in the middle than at the banks, without the stretching of a plain scroll;
//   - foam where the water is shallow (banks, stones) drifting with the current, soft edges where it meets the ground;
//   - caustics flickering on the bed in shallow water.
//
// Needs the Forward+ or Mobile renderer (depth and screen textures). Every value is a uniform: duplicate the material
// (river_water.tres) to make a muddy river, a glacier stream or a dark forest creek.
shader_type spatial;
render_mode blend_mix, depth_draw_always, cull_disabled, diffuse_burley, specular_schlick_ggx;

group_uniforms colour;
/** How fast each colour is absorbed, per metre travelled through the water (red, green, blue). */
uniform vec3 absorption = vec3(0.42, 0.11, 0.075);
/** Light scattered back by particles in the water: the colour deep water turns to. */
uniform vec3 scatter_color : source_color = vec3(0.035, 0.11, 0.095);
/** Sediment: 0 clear mountain stream, 1 typical river, 3 muddy. Shortens how far you see and strengthens the scatter. */
uniform float turbidity : hint_range(0.0, 4.0) = 0.8;

group_uniforms waves;
uniform sampler2D normal_a : hint_normal, filter_linear_mipmap_anisotropic, repeat_enable;
uniform sampler2D normal_b : hint_normal, filter_linear_mipmap_anisotropic, repeat_enable;
/** Metres per tile of the large waves. */
uniform float wave_scale_a = 7.0;
/** Metres per tile of the small ripples. */
uniform float wave_scale_b = 1.6;
uniform float normal_strength : hint_range(0.0, 2.0) = 0.65;
/** Speed of the current in the middle of the river, metres per second. */
uniform float flow_speed = 0.9;
/** Speed at the banks, as a fraction of flow_speed. */
uniform float edge_speed : hint_range(0.0, 1.0) = 0.3;
/** Seconds per flow cycle (shorter = less distortion, longer = less visible pulsing). */
uniform float flow_cycle = 1.6;

group_uniforms surface;
uniform float roughness : hint_range(0.0, 1.0) = 0.025;
/** How far the bed is shifted by the waves (screen space). */
uniform float refraction : hint_range(0.0, 0.2) = 0.035;
/** Metres of depth over which the water fades in where it meets the ground. */
uniform float shore_fade = 0.12;

group_uniforms foam;
uniform sampler2D foam_noise : filter_linear_mipmap, repeat_enable;
uniform vec3 foam_color : source_color = vec3(0.88, 0.9, 0.88);
/** Depth (m) below which foam forms. */
uniform float foam_depth = 0.3;
uniform float foam_amount : hint_range(0.0, 1.0) = 0.55;
/** Metres per tile of the foam pattern. */
uniform float foam_scale = 2.5;

group_uniforms caustics;
uniform float caustics : hint_range(0.0, 3.0) = 0.7;
/** Metres per tile of the caustic pattern on the bed. */
uniform float caustics_scale = 2.2;
group_uniforms;

uniform sampler2D screen_tex : hint_screen_texture, filter_linear_mipmap, repeat_disable;
uniform sampler2D depth_tex : hint_depth_texture, filter_nearest, repeat_disable;

// View-space position of the opaque scene behind the water at screen position p_uv.
vec3 scene_view(vec2 p_uv, mat4 p_inv_proj) {
	float d = texture(depth_tex, p_uv).r;
	vec4 v = p_inv_proj * vec4(p_uv * 2.0 - 1.0, d, 1.0); // Forward+ / Mobile NDC
	return v.xyz / v.w;
}

// A normal map moved along p_flow (uv units per cycle) in two phases half a cycle apart, crossfaded, so the speed
// may change across the river without the pattern stretching forever. Returns -1..1.
vec3 flow_normal(sampler2D p_tex, vec2 p_uv, vec2 p_flow, float p_t, float p_scale) {
	float p0 = fract(p_t);
	float p1 = fract(p_t + 0.5);
	float w0 = 1.0 - abs(1.0 - 2.0 * p0); // 0 when phase 0 jumps back, 1 half a cycle later
	vec3 n0 = texture(p_tex, (p_uv - p_flow * p0) / p_scale).rgb;
	vec3 n1 = texture(p_tex, (p_uv - p_flow * p1) / p_scale + vec2(0.37, 0.61)).rgb;
	return mix(n1, n0, w0) * 2.0 - 1.0;
}

void fragment() {
	// --- waves, flowing downstream (UV2: x across, y along the path, in metres; COLOR.a: 1 centre, 0 banks)
	float speed = flow_speed * mix(edge_speed, 1.0, COLOR.a);
	vec2 flow = vec2(0.0, speed * flow_cycle);
	float t = TIME / flow_cycle;
	vec3 na = flow_normal(normal_a, UV2, flow, t, wave_scale_a);
	vec3 nb = flow_normal(normal_b, UV2, flow * 1.25, t + 0.25, wave_scale_b);
	vec3 n = normalize(vec3(na.xy + nb.xy * 0.6, na.z * nb.z)); // whiteout blend
	float dist = length(VERTEX);
	float far = clamp(dist / 250.0, 0.0, 1.0);
	n = normalize(mix(n, vec3(0.0, 0.0, 1.0), far * 0.75)); // calmer far away: no shimmering
	vec3 nv = normalize(TANGENT * n.x + BINORMAL * n.y + NORMAL * n.z); // view space, for Fresnel

	// --- depth of the water under this pixel, measured at right angles to the water surface (not straight down): on a
	// river running down a slope, seen from below, the ground behind a pixel is higher than the pixel itself, so a
	// height difference reads 0 there and the water faded out. The distance to the surface's plane is right from any
	// side. The geometric normal (before the waves), turned to face up (back faces are drawn too).
	vec3 surf_n = normalize((INV_VIEW_MATRIX * vec4(NORMAL, 0.0)).xyz);
	if (surf_n.y < 0.0) surf_n = -surf_n;
	vec3 surf_v = VERTEX;
	vec3 surf_w = (INV_VIEW_MATRIX * vec4(surf_v, 1.0)).xyz;
	vec3 bed_v = scene_view(SCREEN_UV, INV_PROJECTION_MATRIX);
	vec3 bed_w = (INV_VIEW_MATRIX * vec4(bed_v, 1.0)).xyz;
	float depth_here = max(0.0, dot(surf_w - bed_w, surf_n));

	// --- refraction: the bed shifted by the waves, less in very shallow water and far away
	vec2 ruv = SCREEN_UV + n.xy * refraction * clamp(depth_here * 1.5, 0.0, 1.0) / (1.0 + dist * 0.04);
	vec3 rbed_v = scene_view(ruv, INV_PROJECTION_MATRIX);
	if (rbed_v.z > surf_v.z - 0.01) { // that pixel is in front of the water (a rock above it): don't refract it in
		ruv = SCREEN_UV;
		rbed_v = bed_v;
	}
	vec3 rbed_w = (INV_VIEW_MATRIX * vec4(rbed_v, 1.0)).xyz;
	float rdepth = max(0.0, dot(surf_w - rbed_w, surf_n));
	// light goes down to the bed and back up along the view ray
	float path = max(0.0, length(rbed_v) - length(surf_v)) + rdepth;
	vec3 bed = textureLod(screen_tex, ruv, 0.0).rgb;

	// --- caustics on the bed (two drifting noise layers; bright where they meet), shallow water only
	vec2 cuv = rbed_w.xz / caustics_scale;
	float c1 = texture(foam_noise, cuv + vec2(TIME * 0.045, TIME * 0.03)).r;
	float c2 = texture(foam_noise, cuv * 1.37 - vec2(TIME * 0.035, -TIME * 0.05)).r;
	float caus = pow(1.0 - abs(c1 - c2), 10.0);
	bed *= 1.0 + caustics * caus * exp(-rdepth * 0.9) * clamp(rdepth * 4.0, 0.0, 1.0);

	// --- absorption and scattering (per colour)
	vec3 sigma = absorption * (1.0 + turbidity);
	vec3 trans = exp(-sigma * path);
	vec3 inscatter = scatter_color * (1.0 + turbidity * 0.6) * (1.0 - trans);

	// --- foam: shallow spots and the banks, drifting with the current
	float shallow = 1.0 - smoothstep(0.0, foam_depth, depth_here);
	vec2 fuv = (UV2 - vec2(0.0, TIME * speed)) / foam_scale;
	float fn = texture(foam_noise, fuv).r * 0.65 + texture(foam_noise, fuv * 2.3 + 0.5).r * 0.35;
	float foam = smoothstep(1.0 - foam_amount, 1.0, fn * (0.35 + shallow)) * shallow;
	foam = clamp(foam, 0.0, 1.0);

	// --- Fresnel (F0 of water = 0.02): what isn't reflected is the light coming out of the water
	float ndv = clamp(dot(nv, VIEW), 0.0, 1.0);
	float fres = 0.02 + 0.98 * pow(1.0 - ndv, 5.0);

	EMISSION = bed * trans * (1.0 - fres) * (1.0 - foam); // already lit: the scene behind, seen through the water
	ALBEDO = mix(inscatter, foam_color, foam); // lit by the sun and sky like any surface
	METALLIC = 0.0;
	SPECULAR = 0.25; // F0 0.02
	ROUGHNESS = mix(roughness + far * 0.04, 0.75, foam);
	NORMAL_MAP = n * 0.5 + 0.5;
	NORMAL_MAP_DEPTH = normal_strength * (1.0 - foam * 0.6);
	ALPHA = clamp(depth_here / max(0.001, shore_fade), 0.0, 1.0); // soft where it meets the ground
}
