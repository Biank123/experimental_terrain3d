// Mild underwater tint + screen wobble when the camera is below the water surface.
shader_type canvas_item;

uniform vec4 tint_color : source_color = vec4(0.04, 0.22, 0.38, 0.45);
uniform float distort_strength : hint_range(0.0, 0.02) = 0.006;
uniform float distort_speed : hint_range(0.0, 4.0) = 1.1;

uniform sampler2D screen_texture : hint_screen_texture, filter_linear_mipmap;

void fragment() {
	vec2 uv = SCREEN_UV;
	float w1 = sin(uv.y * 28.0 + TIME * distort_speed * 6.2831853) * distort_strength;
	float w2 = cos(uv.x * 22.0 - TIME * distort_speed * 4.8) * distort_strength * 0.7;
	uv += vec2(w1, w2);
	uv = clamp(uv, vec2(0.001), vec2(0.999));
	vec3 scene = textureLod(screen_texture, uv, 0.0).rgb;
	float a = clamp(tint_color.a, 0.0, 1.0);
	COLOR = vec4(mix(scene, tint_color.rgb, a), 1.0);
}
