// Fullscreen tint when the camera is under lake/ocean water (Play only).
// Paired with a BackBufferCopy so screen_tex is a real frame, not an empty buffer.
shader_type canvas_item;
render_mode blend_mix, unshaded;

uniform vec4 tint_color : source_color = vec4(0.02, 0.18, 0.28, 1.0);
uniform float strength : hint_range(0.0, 1.0) = 0.55;
uniform float murk : hint_range(0.0, 1.0) = 0.35;
uniform float time_scale = 0.4;
uniform sampler2D screen_tex : hint_screen_texture, filter_linear_mipmap;

void fragment() {
	vec2 uv = SCREEN_UV;
	float wobble = (sin(uv.y * 40.0 + TIME * time_scale * 6.0) + sin(uv.x * 28.0 - TIME * time_scale * 4.5)) * 0.0015 * strength;
	vec3 scene = textureLod(screen_tex, uv + vec2(wobble, wobble * 0.7), 0.0).rgb;
	vec3 tinted = mix(scene, scene * tint_color.rgb, murk);
	tinted = mix(tinted, tint_color.rgb, strength * 0.45);
	COLOR = vec4(tinted, 1.0);
}
