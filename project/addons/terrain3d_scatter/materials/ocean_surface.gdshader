// Ocean clipmap only. Same texture uniforms as river_water so duplicate()+set_shader keeps NoiseTexture2D binds.
// Do NOT use for lakes/rivers (they keep river_water.gdshader untouched).
shader_type spatial;
render_mode blend_mix, depth_draw_never, cull_disabled, diffuse_burley, specular_schlick_ggx;

group_uniforms colour;
uniform vec3 absorption = vec3(0.42, 0.11, 0.075);
uniform vec3 scatter_color : source_color = vec3(0.035, 0.11, 0.095);
uniform float turbidity : hint_range(0.0, 4.0) = 0.8;

group_uniforms waves;
uniform sampler2D normal_a : hint_normal, filter_linear_mipmap_anisotropic, repeat_enable;
uniform sampler2D normal_b : hint_normal, filter_linear_mipmap_anisotropic, repeat_enable;
uniform float wave_scale_a = 7.0;
uniform float wave_scale_b = 1.6;
uniform float normal_strength : hint_range(0.0, 2.0) = 0.65;
uniform float flow_speed = 0.15;
uniform float edge_speed : hint_range(0.0, 1.0) = 0.3;
uniform float flow_cycle = 1.6;
uniform float steep_speedup : hint_range(0.0, 4.0) = 1.5;
uniform float max_flow_speed : hint_range(0.5, 10.0) = 8.0;

group_uniforms surface;
uniform float roughness : hint_range(0.0, 1.0) = 0.025;
uniform float refraction : hint_range(0.0, 0.2) = 0.2;
uniform float shore_fade = 0.18;

group_uniforms foam;
uniform sampler2D foam_noise : filter_linear_mipmap, repeat_enable;
uniform vec3 foam_color : source_color = vec3(0.9, 0.93, 0.92);
uniform float foam_depth = 0.4;
uniform float foam_amount : hint_range(0.0, 1.0) = 0.55;
uniform float foam_scale = 2.5;
uniform float rapids_foam : hint_range(0.0, 1.0) = 0.6;
uniform sampler2D foam_lace : filter_linear_mipmap_anisotropic, repeat_enable, hint_default_black;
uniform float foam_streak : hint_range(0.0, 3.0) = 1.0;
uniform float fall_speed : hint_range(0.0, 3.0) = 1.0;
uniform float aeration : hint_range(0.0, 1.0) = 0.8;

group_uniforms caustics;
uniform float caustics : hint_range(0.0, 3.0) = 0.7;
uniform float caustics_scale = 2.2;
group_uniforms;

instance uniform float flow_speed_mult = 1.0;
instance uniform float flow_turn = 0.0;
instance uniform float wave_strength_mult = 1.0;
instance uniform float wave_size_mult = 1.0;
instance uniform float foam_mult = 1.0;
instance uniform float rapids_mult = 1.0;
instance uniform float refraction_mult = 1.0;
instance uniform float reflectivity_mult = 1.0;
instance uniform float caustics_mult = 1.0;
instance uniform float shore_mult = 1.0;
instance uniform vec3 river_absorption = vec3(-1.0);
instance uniform vec3 river_scatter = vec3(-1.0);
instance uniform float river_turbidity = -1.0;
instance uniform float debug_view = 0.0;
// Ocean-only params as regular uniforms (instance uniform limit is 16; river already uses that many).
uniform float ocean_swash = 0.0;
uniform float ocean_swash_hz = 0.11;
uniform float ocean_swash_depth = 2.8;
uniform float ocean_breath = 0.0;
uniform float ocean_breath_hz = 0.07;

uniform sampler2D live_tex : filter_linear, repeat_enable, hint_default_black;
uniform float live_size = 1.0;
uniform vec2 live_reach = vec2(25.0, 60.0);
uniform vec4 live_rect = vec4(0.0);

uniform sampler2D screen_tex : hint_screen_texture, filter_linear_mipmap, repeat_disable;
uniform sampler2D depth_tex : hint_depth_texture, filter_nearest, repeat_disable;

varying vec4 flow_data;
varying vec4 sim_data;

void vertex() {
	flow_data = CUSTOM0;
	sim_data = CUSTOM1;
	if (ocean_breath > 0.001) {
		vec3 w = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
		float ph = TIME * ocean_breath_hz * 6.2831853;
		float slow = TIME * ocean_breath_hz * 0.37 * 6.2831853;
		// Soft, long-wavelength heave (avoids a local "dome" that eats the seabed at the shore).
		float breath_y = sin(ph) * ocean_breath * 0.55 + sin(slow + w.x * 0.004 + w.z * 0.003) * ocean_breath * 0.45;
		breath_y *= 0.9 + 0.1 * sin(w.x * 0.012 + w.z * 0.01 + ph * 0.2);
		VERTEX.y += breath_y;
	}
}

vec3 scene_view(vec2 p_uv, mat4 p_inv_proj) {
	float d = texture(depth_tex, p_uv).r;
	vec4 v = p_inv_proj * vec4(p_uv * 2.0 - 1.0, d, 1.0);
	return v.xyz / v.w;
}

vec3 foam_pattern(vec2 p_pos, vec2 p_dir, float p_stretch) {
	const mat2 R1 = mat2(vec2(0.799, 0.602), vec2(-0.602, 0.799));
	const mat2 R2 = mat2(vec2(0.391, -0.921), vec2(0.921, 0.391));
	const mat2 R3 = mat2(vec2(-0.669, 0.743), vec2(-0.743, -0.669));
	p_pos += (vec2(textureLod(foam_noise, p_pos / 37.0, 2.0).r, textureLod(foam_noise, p_pos.yx / 43.0 + 0.3, 2.0).r) - 0.5) * 3.0;
	float s1 = 0.0;
	float s2 = 0.0;
	float s3 = 0.0;
	for (int k = 0; k < 6; k++) {
		vec2 q = p_pos + p_dir * (float(k) - 2.5) * p_stretch * 0.42;
		s1 += texture(foam_noise, R1 * q / (foam_scale * 4.1)).r;
		s2 += texture(foam_noise, R2 * q / (foam_scale * 1.9)).r;
		s3 += texture(foam_noise, R3 * (p_pos + p_dir * (float(k) - 2.5) * p_stretch * 0.12) / (foam_scale * 0.47)).r;
	}
	float s = clamp((s1 * 0.4 + s2 * 0.35 + s3 * 0.25) / 6.0 * 3.2 - 1.1, 0.0, 1.0);
	float rolls = clamp((s2 * 0.45 + s3 * 0.55) / 6.0 * 3.0 - 1.0, 0.0, 1.0);
	vec2 bend = (vec2(s, texture(foam_noise, p_pos.yx / (foam_scale * 0.9)).r) - 0.5) * 0.3;
	float fine;
	float coarse;
	if (textureSize(foam_lace, 0).x < 8) {
		coarse = texture(foam_noise, p_pos / foam_scale + bend).r;
		fine = texture(foam_noise, p_pos / (foam_scale * 0.37) + bend).r;
	} else {
		coarse = 1.0 - texture(foam_lace, p_pos / foam_scale + bend).r;
		fine = 1.0 - texture(foam_lace, p_pos / (foam_scale * 0.37) + bend * 1.7).r;
	}
	float grain = texture(foam_noise, p_pos / (foam_scale * 0.17) + bend).r;
	return vec3(s, clamp(coarse * 0.5 + fine * 0.35 + grain * 0.3 - 0.05, 0.0, 1.0), rolls * 0.6 + grain * 0.4);
}

vec2 foam_bubbles(vec2 p_pos) {
	const mat2 R1 = mat2(vec2(0.799, 0.602), vec2(-0.602, 0.799));
	const mat2 R2 = mat2(vec2(0.391, -0.921), vec2(0.921, 0.391));
	float a = texture(foam_noise, R1 * p_pos / (foam_scale * 1.7)).r;
	float b = texture(foam_noise, R2 * p_pos / (foam_scale * 0.55) + 0.3).r;
	float c = texture(foam_noise, R1 * p_pos / (foam_scale * 0.19) + 0.7).r;
	float raft = clamp((a * 0.42 + b * 0.38 + c * 0.2 - 0.5) * 2.0 + 0.5, 0.0, 1.0);
	float walls;
	float px = length(fwidth(p_pos));
	if (textureSize(foam_lace, 0).x < 8) {
		walls = smoothstep(0.45, 0.75, texture(foam_noise, p_pos / (foam_scale * 0.11)).r);
	} else {
		vec2 q = p_pos + (vec2(b, c) - 0.5) * 0.15;
		vec3 cell = vec3(texture(foam_lace, R2 * q / (foam_scale * 0.72)).r, texture(foam_lace, R1 * q / (foam_scale * 0.31)).r, texture(foam_lace, R2 * q / (foam_scale * 0.14) + 0.4).r);
		vec3 wall = 1.0 - smoothstep(vec3(0.02), vec3(0.22, 0.28, 0.34), cell);
		vec3 seen = 1.0 - smoothstep(vec3(0.02, 0.01, 0.005), vec3(0.06, 0.03, 0.015), vec3(px));
		wall = mix(vec3(0.4), wall, seen);
		walls = clamp(wall.x * 0.55 + wall.y * 0.6 * smoothstep(0.3, 0.6, raft) + wall.z * 0.6 * smoothstep(0.45, 0.8, raft), 0.0, 1.0);
	}
	return vec2(raft, walls);
}

float fall_strands(float p_h, float p_y, float p_t) {
	float bend = (texture(foam_noise, vec2(p_h / 11.0, (p_y + p_t * 2.5) / 34.0)).r - 0.5) * 0.5;
	float h = p_h + bend;
	float sheets = texture(foam_noise, vec2(h / 4.0, (p_y + p_t * 4.2) / 31.0)).r;
	float strands = texture(foam_noise, vec2(h / 1.1 + 0.37, (p_y + p_t * 5.6) / 21.0)).r;
	float threads = texture(foam_noise, vec2(h / 0.42 + 0.11, (p_y + p_t * 7.0) / 9.0)).r;
	float spray = texture(foam_noise, vec2(h / 0.9, (p_y + p_t * 6.3) / 2.1)).r;
	return clamp((sheets * 0.28 + strands * 0.32 + threads * 0.26 + spray * 0.14 - 0.5) * 2.7 + 0.5, 0.0, 1.0);
}

vec3 streak_moved(vec2 p_uv, vec2 p_flow, float p_t, vec2 p_dir, float p_stretch) {
	float p0 = fract(p_t), p1 = fract(p_t + 0.5);
	float w0 = 1.0 - abs(1.0 - 2.0 * p0);
	vec3 pat = mix(foam_pattern(p_uv - p_flow * p1 + vec2(3.7, 6.1), p_dir, p_stretch), foam_pattern(p_uv - p_flow * p0, p_dir, p_stretch), w0);
	return clamp((pat - 0.5) / max(0.5, sqrt(w0 * w0 + (1.0 - w0) * (1.0 - w0))) + 0.5, 0.0, 1.0);
}

vec4 bubbles_moved(vec2 p_uv, vec2 p_flow, float p_t) {
	return vec4(foam_bubbles(p_uv - p_flow * fract(p_t)), foam_bubbles(p_uv - p_flow * fract(p_t + 0.5) + vec2(3.7, 6.1)));
}

vec3 flow_normal(sampler2D p_tex, vec2 p_uv, vec2 p_flow, float p_t, float p_scale) {
	float p0 = fract(p_t);
	float p1 = fract(p_t + 0.5);
	float w0 = 1.0 - abs(1.0 - 2.0 * p0);
	vec3 n0 = texture(p_tex, (p_uv - p_flow * p0) / p_scale).rgb;
	vec3 n1 = texture(p_tex, (p_uv - p_flow * p1) / p_scale + vec2(0.37, 0.61)).rgb;
	return mix(n1, n0, w0) * 2.0 - 1.0;
}

void fragment() {
	vec2 fdir = flow_data.xy;
	float fspeed = flow_data.z;
	float steep = clamp(flow_data.w, 0.0, 1.0);
	bool simulated = fspeed < 0.0;
	if (dot(fdir, fdir) < 1e-4) {
		fdir = vec2(0.0, 1.0);
		fspeed = 1.0;
		steep = 0.0;
		simulated = false;
	}
	fdir = normalize(fdir);
	float turn = radians(flow_turn);
	fdir = vec2(fdir.x * cos(turn) - fdir.y * sin(turn), fdir.x * sin(turn) + fdir.y * cos(turn));

	// Calm continuous scroll (no river speed bands — those jump from still to torrent).
	float scroll = clamp(flow_speed_mult, 0.0, 1.0);
	float speed = scroll;
	vec2 flow = fdir * mix(0.0, 0.65, scroll);
	vec2 flow_b = flow;
	float band_w = 0.0;
	float t = TIME * mix(0.0, 0.38, scroll);

	vec3 geo_n = NORMAL;
	vec3 surf_n0 = normalize((INV_VIEW_MATRIX * vec4(geo_n, 0.0)).xyz);
	if (surf_n0.y < 0.0) surf_n0 = -surf_n0;
	vec3 surf_w0 = (INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xyz;
	vec3 bed_v0 = scene_view(SCREEN_UV, INV_PROJECTION_MATRIX);
	vec3 bed_w0 = (INV_VIEW_MATRIX * vec4(bed_v0, 1.0)).xyz;
	float depth0 = max(0.0, dot(surf_w0 - bed_w0, surf_n0));
	float near_land = 1.0 - smoothstep(1.5, 18.0, depth0);
	// Milder size change near shore (was too aggressive → stretched "lupa" normals at the waterline).
	float wsize = max(0.05, wave_size_mult) * mix(1.25, 0.7, near_land);

	vec3 na = flow_normal(normal_a, UV2, flow, t, wave_scale_a * wsize);
	vec3 nb = flow_normal(normal_b, UV2, flow * 1.25, t + 0.25, wave_scale_b * wsize);
	vec3 n = normalize(vec3(na.xy + nb.xy * (0.6 + steep * 0.8), na.z * nb.z));
	float dist = length(VERTEX);
	float far = clamp(dist / 250.0, 0.0, 1.0);
	n = normalize(mix(n, vec3(0.0, 0.0, 1.0), far * 0.75));

	vec4 live = vec4(0.0);
	vec2 live_tilt = vec2(0.0);
	if (live_rect.w > 0.0) {
		vec2 lp = (INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xz;
		vec2 le = (lp - live_rect.xy) / live_rect.z;
		le = min(le, 1.0 - le);
		float lw = smoothstep(0.0, 0.06, min(le.x, le.y));
		vec2 to = lp - CAMERA_POSITION_WORLD.xz;
		vec2 look = -INV_VIEW_MATRIX[2].xz;
		float ld = length(to);
		float front = smoothstep(-0.34, 0.34, dot(to / max(ld, 0.001), look / max(length(look), 0.001))) * length(look);
		float reach = mix(live_reach.x, max(live_reach.x, live_reach.y), front);
		lw *= 1.0 - smoothstep(reach * 0.85, reach, ld);
		if (lw > 0.0) {
			vec2 luv = lp / live_size;
			float lt = 1.0 / float(textureSize(live_tex, 0).x);
			vec2 lh = textureLod(live_tex, luv, 0.0).rg;
			vec2 slope = vec2(textureLod(live_tex, luv + vec2(lt, 0.0), 0.0).r - textureLod(live_tex, luv - vec2(lt, 0.0), 0.0).r, textureLod(live_tex, luv + vec2(0.0, lt), 0.0).r - textureLod(live_tex, luv - vec2(0.0, lt), 0.0).r) / (2.0 * lt * live_size);
			live = vec4(lh, slope) * lw;
			vec3 lg = (VIEW_MATRIX * vec4(live.b, 0.0, live.a, 0.0)).xyz * 1.5;
			live_tilt = vec2(dot(lg, TANGENT), dot(lg, BINORMAL));
			NORMAL = normalize(NORMAL - lg * (FRONT_FACING ? 1.0 : -1.0));
		}
	}
	vec3 nv = normalize(TANGENT * n.x + BINORMAL * n.y + NORMAL * n.z);

	vec3 surf_n = surf_n0;
	vec3 surf_v = VERTEX;
	vec3 surf_w = surf_w0;
	vec3 bed_v = bed_v0;
	float depth_here = depth0;

	// Seabed refraction: visible wave wobble, hard-capped so screen UV never "lupa"-zooms the floor.
	float depth_k = smoothstep(0.03, 1.2, depth_here);
	float refr_scale = clamp(refraction * refraction_mult, 0.0, 0.1);
	vec2 offset = (n.xy * 1.35 - live_tilt) * refr_scale * depth_k / (1.0 + dist * 0.05);
	// Extra ripple from the large wave layer so calm oceans still bend the bed a little.
	offset += na.xy * 0.022 * depth_k;
	offset = clamp(offset, vec2(-0.045), vec2(0.045));
	vec2 ruv = SCREEN_UV + offset;
	vec3 rbed_v = scene_view(ruv, INV_PROJECTION_MATRIX);
	if (rbed_v.z > surf_v.z - 0.01) {
		ruv = SCREEN_UV;
		rbed_v = bed_v;
	}
	vec3 rbed_w = (INV_VIEW_MATRIX * vec4(rbed_v, 1.0)).xyz;
	float rdepth = max(0.0, dot(surf_w - rbed_w, surf_n));
	float path = max(0.0, length(rbed_v) - length(surf_v)) + rdepth;
	vec3 bed = textureLod(screen_tex, ruv, 0.0).rgb;

	float caus_w = caustics_mult / (1.0 + max(0.0, shore_mult));
	vec2 cuv = rbed_w.xz / caustics_scale;
	float c1 = texture(foam_noise, cuv + vec2(TIME * 0.045, TIME * 0.03)).r;
	float c2 = texture(foam_noise, cuv * 1.37 - vec2(TIME * 0.035, -TIME * 0.05)).r;
	float caus = pow(1.0 - abs(c1 - c2), 10.0);
	bed *= 1.0 + caustics * caus_w * caus * exp(-rdepth * 0.9) * clamp(rdepth * 4.0, 0.0, 1.0);

	vec3 absorb = river_absorption.x >= 0.0 ? river_absorption : absorption;
	vec3 scat = river_scatter.x >= 0.0 ? river_scatter : scatter_color;
	float turb = river_turbidity >= 0.0 ? river_turbidity : turbidity;
	vec3 sigma = absorb * (1.0 + turb);
	vec3 trans = exp(-sigma * path);
	vec3 inscatter = scat * (1.0 + turb * 0.6) * (1.0 - trans);

	inscatter *= clamp(1.0 + live.r * 3.0, 0.6, 1.6);
	bed *= clamp(1.0 + live.r * 1.5, 0.75, 1.3);

	float shallow = 1.0 - smoothstep(0.0, foam_depth, depth_here);
	float amount = rapids_mult * rapids_foam / 0.6;
	float agitated = simulated ? sim_data.z : smoothstep(0.05, 0.3, steep) * 0.65;
	float carried = simulated ? sim_data.x : max(sim_data.x, agitated * 0.6);
	agitated = clamp(agitated * amount, 0.0, 1.0);
	carried = clamp((1.0 - pow(1.0 - clamp(carried, 0.0, 1.0), 2.0)) * amount, 0.0, 1.0);
	float crest = smoothstep(0.1, 0.42, length(na.xy + nb.xy * (0.6 + steep * 0.8)));
	float cover = max(carried * mix(0.7, 1.0, 1.0 - crest), agitated * mix(0.3, 1.0, crest));
	float lap = shallow * clamp(foam_amount * foam_mult, 0.0, 1.0) * mix(0.25, 0.8, smoothstep(0.05, 1.0, speed)) * mix(0.55, 1.15, crest);
	cover = max(cover, clamp(live.g, 0.0, 1.0) * 0.8 * min(foam_mult, 1.5));
	float total = 1.0 - (1.0 - cover) * (1.0 - lap);
	float face = smoothstep(0.88, 0.66, surf_n.y);
	float foam = 0.0;
	float foam_body = 0.0;
	float slope = smoothstep(0.985, 0.94, surf_n.y);
	if (total > 0.02 && face < 0.99 && slope > 0.01) {
		float stretch = foam_streak * clamp(0.5 + speed * 0.5, 0.5, 2.4);
		vec3 pat = streak_moved(UV2, flow, t, fdir, stretch);
		float h = mix(pat.x * 0.45 + pat.y * 0.55, pat.x * 0.62 + pat.z * 0.38, smoothstep(0.12, 0.45, total));
		h += 0.22 * agitated * (crest - 0.5);
		float edge = mix(0.2, 0.3, total);
		float limit = mix(0.84, 0.28, total);
		foam = smoothstep(limit, limit + edge, h);
		foam *= foam * mix(0.65, 0.95, total);
		foam = max(foam, smoothstep(limit - 0.28, limit + 0.15, h) * 0.28 * smoothstep(0.1, 0.6, total));
		foam_body = foam * (0.35 + 0.65 * h);
	}
	if (total > 0.02 && face < 0.99 && slope < 0.99) {
		float w0 = 1.0 - abs(1.0 - 2.0 * fract(t));
		vec4 bub = bubbles_moved(UV2, flow, t);
		vec2 pa = bub.xy, pb = bub.zw;
		float limit = mix(0.88, 0.04, pow(total, 0.75));
		vec2 raft = smoothstep(limit - 0.14, limit + 0.5, vec2(pa.x, pb.x));
		vec2 wall = vec2(pa.y, pb.y);
		vec2 fa = raft * mix(wall, vec2(0.55) + 0.45 * wall, raft * raft * smoothstep(0.3, 0.95, total));
		float flat_foam = mix(fa.y, fa.x, w0) * mix(0.75, 0.9, total);
		flat_foam = max(flat_foam, mix(raft.y, raft.x, w0) * 0.1);
		float flat_body = flat_foam * (0.45 + 0.55 * mix(wall.y, wall.x, w0));
		foam = mix(flat_foam, foam, slope);
		foam_body = mix(flat_body, foam_body, slope);
	}
	if (face > 0.01) {
		float amount_f = clamp(rapids_mult * rapids_foam / 0.6, 0.0, 1.5);
		vec2 side = pow(abs(surf_n.xz), vec2(3.0)) + 1e-5;
		side /= side.x + side.y;
		float ft = TIME * fall_speed * clamp(scroll, 0.05, 1.0);
		float f = fall_strands(surf_w.z, surf_w.y, ft) * side.x + fall_strands(surf_w.x + 13.7, surf_w.y, ft) * side.y;
		float white = smoothstep(0.62 - 0.5 * min(1.0, amount_f), 1.0 - 0.28 * min(1.0, amount_f), f + 0.12 * cover);
		float ff = clamp(amount_f, 0.0, 1.0) * (0.42 + 0.58 * white);
		foam = mix(foam, ff, face);
		foam_body = mix(foam_body, ff * (0.25 + 0.75 * f), face);
		cover = max(cover, face * min(1.0, amount_f));
	}
	foam = clamp(foam, 0.0, 1.0) * (1.0 - far * 0.4 * (1.0 - face));

	// Thin white rim at land contact — keep it soft so it does not read as a vertical "lupa" wall.
	float shore_w = max(0.15, shore_mult);
	float rim_outer = max(0.35, foam_depth * (0.7 + shore_w * 0.9));
	float rim_inner = rim_outer * 0.15;
	float near_shore = 1.0 - smoothstep(rim_inner, rim_outer, depth_here);
	near_shore *= near_shore;
	float wash_hz = mix(0.08, 0.2, clamp(shore_w / 3.0, 0.0, 1.0));
	float advance = 0.5 + 0.5 * sin(TIME * wash_hz * 6.2831853 + surf_w.x * 0.03 + surf_w.z * 0.02);
	float lace = texture(foam_noise, surf_w.xz * 0.11 + vec2(TIME * 0.04, -TIME * 0.03)).r;
	float soft_rim = near_shore * clamp(foam_mult * 0.4, 0.0, 1.0) * mix(0.35, 0.85, advance) * mix(0.75, 1.0, lace);
	float sw = max(ocean_swash, clamp(shore_w - 0.35, 0.0, 2.0) * 0.4);
	if (sw > 0.001 && depth_here < rim_outer * (1.3 + shore_w * 0.35)) {
		float wash_band = rim_outer * mix(0.5, 1.05, advance);
		float wash = 1.0 - smoothstep(0.0, wash_band, depth_here);
		float leading = wash * wash * smoothstep(0.15, 0.85, advance);
		float beach = sw * 0.5 * (wash * 0.3 + leading) * mix(0.65, 1.0, lace) * near_shore;
		soft_rim = max(soft_rim, clamp(beach, 0.0, 0.85));
	}
	soft_rim = clamp(soft_rim, 0.0, 0.75) * (1.0 - far * 0.4);
	foam = max(foam, soft_rim);
	foam_body = max(foam_body, soft_rim * 0.7);
	cover = max(cover, soft_rim * 0.35);

	n = normalize(mix(n, vec3(0.0, 0.0, 1.0), face * 0.8));
	float air = smoothstep(0.1, 0.9, cover) * aeration;
	inscatter = mix(inscatter, mix(scat * 2.5 + vec3(0.05), foam_color, 0.22), air * 0.45);
	trans *= 1.0 - air * 0.6;

	float ndv = clamp(dot(nv, VIEW), 0.0, 1.0);
	float fres = clamp((0.02 + 0.98 * pow(1.0 - ndv, 5.0)) * reflectivity_mult, 0.0, 1.0);

	EMISSION = bed * trans * (1.0 - fres) * (1.0 - foam);
	ALBEDO = mix(inscatter, foam_color * mix(0.7, 1.0, foam_body), foam);
	METALLIC = 0.0;
	SPECULAR = clamp(0.25 * reflectivity_mult, 0.0, 1.0);
	ROUGHNESS = mix(roughness + far * 0.04 + steep * 0.08 + air * 0.15, 0.9, foam);
	NORMAL_MAP = n * 0.5 + 0.5;
	NORMAL_MAP_DEPTH = normal_strength * wave_strength_mult * (1.0 - foam * 0.6) * (1.0 + steep * 0.5);
	// Smooth shore fade (hard depth/fade looked like a magnifying rim at the waterline).
	float fade = max(0.2, shore_fade * shore_w * 1.6);
	ALPHA = smoothstep(0.0, fade, depth_here);
	ALPHA = max(ALPHA, max(foam, air * 0.85) * smoothstep(0.0, 0.12, depth_here));

	int dbg = int(debug_view + 0.5);
	if (dbg > 0) {
		vec3 c = vec3(0.0);
		if (dbg == 1) c = vec3(fdir * 0.5 + 0.5, 0.15);
		else if (dbg == 2) { float k = clamp(speed, 0.0, 1.0); c = mix(vec3(0.0, 0.1, 0.6), mix(vec3(0.1, 0.8, 0.2), vec3(1.0, 0.2, 0.0), clamp(k * 2.0 - 1.0, 0.0, 1.0)), clamp(k * 2.0, 0.0, 1.0)); }
		else if (dbg == 3) c = mix(vec3(0.7, 0.95, 1.0), vec3(0.0, 0.05, 0.45), clamp((simulated ? sim_data.y : depth_here) / 2.0, 0.0, 1.0));
		else if (dbg == 4) c = vec3(foam);
		else c = vec3(steep, 0.2 * (1.0 - steep), 0.0);
		ALBEDO = vec3(0.0);
		SPECULAR = 0.0;
		ROUGHNESS = 1.0;
		EMISSION = c;
		ALPHA = 1.0;
	}
}
