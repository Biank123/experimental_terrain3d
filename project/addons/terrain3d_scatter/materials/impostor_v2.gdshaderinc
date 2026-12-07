// Octahedral impostor (since 0.9): the last LOD made by ScatterLayer "Generate LODs". A flat card that always faces
// the camera and shows the object as it was baked from the three nearest of views x views directions, blended.
// - Depth-corrected blending: normal_atlas.a holds each view's depth, so every view is sampled where it shows the
//   surface the camera really sees and the three views line up instead of ghosting (Brucks, "Octahedral Impostors").
// - Averaged normals keep their length: short where the leaves of a texel face many ways. Such a texel is lit with
//   what its leaves receive on average, not as one hard surface (Toksvig, "Mipmapping Normal Maps"), see light().
// - The leaves' specular, roughness and backlight come from their material.
// Impostors baked before 0.9 use impostor.gdshader, which is kept as it was. Used by impostor_v2.gdshader (cut-out
// leaves) and impostor_v2_hash.gdshader (leaves with alpha hash: partly see-through as the mesh's, with TAA or FSR 2).
// oct_encode, oct_decode, frame_basis and the parallax step must match src/core/auto_lod.h (the baker).
uniform sampler2D albedo_atlas : source_color, filter_linear_mipmap, repeat_disable;
uniform sampler2D normal_atlas : filter_linear_mipmap, repeat_disable;
uniform float views = 12.0; // views per side of the atlas
uniform bool hemisphere = true; // only views from above and the side were baked
uniform vec3 center = vec3(0.0); // object space
uniform float radius = 1.0; // half the width of one view (m, object space)
uniform float alpha_cut : hint_range(0.0, 1.0) = 0.5;
uniform bool use_depth = true; // normal_atlas.a holds each view's depth (0.5 + 0.5 z, z in radii toward that view)
uniform float roughness_value : hint_range(0.0, 1.0) = 0.85;
uniform float specular_value : hint_range(0.0, 1.0) = 0.5;
uniform vec3 backlight_color : source_color = vec3(0.0); // light through the leaves: this ...
uniform float backlight : hint_range(0.0, 1.0) = 0.0; // ... plus this times the albedo

varying vec2 uv_a;
varying vec2 uv_b;
varying vec2 uv_c;
varying flat vec2 frame_a;
varying flat vec2 frame_b;
varying flat vec2 frame_c;
varying vec3 weights;
varying vec2 step_a; // where a surface one radius nearer shows in each view (sc::parallax_step)
varying vec2 step_b;
varying vec2 step_c;
varying float agree; // fragment -> light: length of the averaged normal (1 = the texel's leaves all face one way)
varying vec3 leaf_normal; // fragment -> light: their average direction (view space)
varying vec3 leaf_backlight; // fragment -> light

vec2 oct_encode(vec3 n) {
	n /= abs(n.x) + abs(n.y) + abs(n.z);
	vec2 p = n.xz;
	if (hemisphere) return vec2(p.x + p.y, p.x - p.y);
	if (n.y < 0.0) p = (1.0 - abs(p.yx)) * vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
	return p;
}

vec3 oct_decode(vec2 e) {
	vec2 p = hemisphere ? vec2(0.5 * (e.x + e.y), 0.5 * (e.x - e.y)) : e;
	vec3 n = vec3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y);
	if (n.y < 0.0) {
		if (hemisphere) n.y = 0.0;
		else {
			float t = -n.y;
			n.x += n.x >= 0.0 ? -t : t;
			n.z += n.z >= 0.0 ? -t : t;
		}
	}
	return normalize(n);
}

void frame_basis(vec3 d, out vec3 x, out vec3 y) {
	vec3 up = abs(d.y) > 0.999 ? vec3(0.0, 0.0, -1.0) : vec3(0.0, 1.0, 0.0);
	x = normalize(cross(up, d));
	y = cross(d, x);
}

// where object-space point p, seen along v, lands in view `frame` (0..1, y down), and how far a surface z radii
// toward that view moves it (step * z)
vec2 frame_uv(vec3 p, vec3 v, vec2 frame, out vec2 step) {
	vec3 d = oct_decode((frame + 0.5) / views * 2.0 - 1.0);
	vec3 x, y;
	frame_basis(d, x, y);
	vec3 h = p - center;
	float dv = dot(v, d);
	dv = abs(dv) > 0.001 ? dv : 0.001;
	h -= v * dot(h, d) / dv; // slide along the line of sight onto the view's plane
	step = vec2(dot(v, x), -dot(v, y)) / (2.0 * dv);
	return vec2(dot(h, x), -dot(h, y)) / (2.0 * radius) + 0.5;
}

void vertex() {
	mat4 inv = inverse(MODEL_MATRIX);
	vec3 v;
	bool ortho = PROJECTION_MATRIX[3][3] != 0.0; // the sun's shadow pass (or an orthographic camera)
	if (ortho) v = (inv * vec4(INV_VIEW_MATRIX[2].xyz, 0.0)).xyz;
	else v = (inv * vec4(INV_VIEW_MATRIX[3].xyz, 1.0)).xyz - center;
	v = normalize(v);
	// the card faces the camera. For the sun's shadows it faces the sun and sits a radius further away from it: the
	// shadow on the ground stays where it is, but the card no longer cuts through the visible one (which would
	// shadow half of it along a straight line)
	vec3 bx, by;
	frame_basis(v, bx, by);
	VERTEX = center - (ortho ? v * radius : vec3(0.0)) + (bx * VERTEX.x + by * VERTEX.y) * radius;
	NORMAL = v;
	// the three views around this direction, and how much of each
	vec3 lv = v;
	if (hemisphere && lv.y < 0.0) lv = normalize(vec3(lv.x, 0.0, lv.z) + vec3(0.0, 1e-4, 0.0));
	vec2 g = (oct_encode(lv) * 0.5 + 0.5) * views - 0.5;
	vec2 base = floor(g);
	vec2 f = g - base;
	if (f.x + f.y < 1.0) {
		frame_a = base; frame_b = base + vec2(1.0, 0.0); frame_c = base + vec2(0.0, 1.0);
		weights = vec3(1.0 - f.x - f.y, f.x, f.y);
	} else {
		frame_a = base + vec2(1.0); frame_b = base + vec2(0.0, 1.0); frame_c = base + vec2(1.0, 0.0);
		weights = vec3(f.x + f.y - 1.0, 1.0 - f.x, 1.0 - f.y);
	}
	frame_a = clamp(frame_a, vec2(0.0), vec2(views - 1.0));
	frame_b = clamp(frame_b, vec2(0.0), vec2(views - 1.0));
	frame_c = clamp(frame_c, vec2(0.0), vec2(views - 1.0));
	vec3 p = VERTEX + (ortho ? v * radius : vec3(0.0)); // the point on the card through the centre
	vec2 sa, sb, sc; // (varyings can't be out arguments)
	uv_a = frame_uv(p, v, frame_a, sa);
	uv_b = frame_uv(p, v, frame_b, sb);
	uv_c = frame_uv(p, v, frame_c, sc);
	step_a = sa;
	step_b = sb;
	step_c = sc;
}

// outside the view: its colour at the border (so blending doesn't darken), but transparent. lod: the mipmap of the
// unmoved uv, so the depth-moved uv doesn't pick a wrong one where the depth jumps (textureLod: as cheap as texture,
// unlike textureGrad)
vec4 fetch(sampler2D tex, vec2 frame, vec2 uv, float lod) {
	vec4 t = textureLod(tex, (frame + clamp(uv, vec2(0.0), vec2(1.0))) / views, lod);
	if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0) t.a = 0.0;
	return t;
}

// the depth (radii) of the surface along this line of sight, from one view: two parallax steps
float surface_depth(vec2 frame, vec2 uv, vec2 step, float lod) {
	float z = textureLod(normal_atlas, (frame + clamp(uv, vec2(0.0), vec2(1.0))) / views, lod).a * 2.0 - 1.0;
	vec2 uv1 = uv + step * z;
	return textureLod(normal_atlas, (frame + clamp(uv1, vec2(0.0), vec2(1.0))) / views, lod).a * 2.0 - 1.0;
}

void fragment() {
	vec2 texels = vec2(textureSize(albedo_atlas, 0)) / views; // of one view
	float lod = max(0.0, log2(max(length(dFdx(uv_a) * texels), length(dFdy(uv_a) * texels))));
	// it is the same surface point in all three views, nearly at the same depth (they are a few degrees apart): found
	// in the view that weighs most, then each view is sampled where it shows it
	float z = 0.0;
	if (use_depth) {
		if (weights.x >= weights.y && weights.x >= weights.z) z = surface_depth(frame_a, uv_a, step_a, lod);
		else if (weights.y >= weights.z) z = surface_depth(frame_b, uv_b, step_b, lod);
		else z = surface_depth(frame_c, uv_c, step_c, lod);
	}
	vec2 ua = uv_a + step_a * z;
	vec2 ub = uv_b + step_b * z;
	vec2 uc = uv_c + step_c * z;
	vec4 col = fetch(albedo_atlas, frame_a, ua, lod) * weights.x + fetch(albedo_atlas, frame_b, ub, lod) * weights.y + fetch(albedo_atlas, frame_c, uc, lod) * weights.z;
	vec3 n = fetch(normal_atlas, frame_a, ua, lod).rgb * weights.x + fetch(normal_atlas, frame_b, ub, lod).rgb * weights.y + fetch(normal_atlas, frame_c, uc, lod).rgb * weights.z;
	n = n * 2.0 - 1.0; // weights add up to 1; the length is kept (also shortened further down the mipmaps)
	agree = clamp(length(n), 0.0, 1.0);
	leaf_normal = normalize((VIEW_MATRIX * MODEL_MATRIX * vec4(n + vec3(0.0, 1e-5, 0.0), 0.0)).xyz);
	ALBEDO = col.rgb;
	ALPHA = col.a;
#ifdef IMPOSTOR_ALPHA_HASH
	ALPHA_HASH_SCALE = 1.0;
#else
	ALPHA_SCISSOR_THRESHOLD = alpha_cut;
#endif
	// sky light and reflections: leaves facing many ways take it about as a surface facing the viewer would
	NORMAL = normalize(leaf_normal * agree + VIEW * (1.0 - agree));
	ROUGHNESS = roughness_value;
	SPECULAR = specular_value;
	leaf_backlight = backlight_color + col.rgb * backlight;
}

// Direct light. Two-sided leaves face the viewer (their back faces turn around), so a texel whose leaves face every
// way in that half of the sphere receives on average (1 + dot(VIEW, LIGHT)) / 4 of the light; one whose leaves all
// face one way receives Lambert's max(0, dot(n, LIGHT)). The averaged normal's length says how much they agree.
// Highlights fade with the spread as well (Toksvig). Backlight as Godot's: (1 - N.L) of the light passes through.
void light() {
	float spread_d = (1.0 + dot(VIEW, LIGHT)) * 0.25;
	float d = mix(spread_d, max(dot(leaf_normal, LIGHT), 0.0), agree);
	vec3 lc = ATTENUATION * LIGHT_COLOR / PI;
	DIFFUSE_LIGHT += lc * (d + (1.0 - d) * leaf_backlight);
	// GGX highlight (Schlick Fresnel, Smith visibility), weakened by the spread
	vec3 h = normalize(VIEW + LIGHT);
	float ndl = max(dot(leaf_normal, LIGHT), 0.0), ndv = max(dot(leaf_normal, VIEW), 1e-3), ndh = max(dot(leaf_normal, h), 0.0);
	float a = max(ROUGHNESS * ROUGHNESS, 0.002), a2 = a * a;
	float dd = ndh * ndh * (a2 - 1.0) + 1.0;
	float D = a2 / (PI * dd * dd);
	float k = a * 0.5;
	float V = 0.25 / ((ndl * (1.0 - k) + k) * (ndv * (1.0 - k) + k));
	float f0 = 0.16 * specular_value * specular_value;
	float f90 = clamp(50.0 * 0.33 * f0, 0.0, 1.0); // as Godot: no grazing highlight on a surface without specular
	float F = f0 + (f90 - f0) * pow(1.0 - max(dot(LIGHT, h), 0.0), 5.0);
	SPECULAR_LIGHT += ATTENUATION * LIGHT_COLOR * D * V * F * ndl * agree * agree;
}
