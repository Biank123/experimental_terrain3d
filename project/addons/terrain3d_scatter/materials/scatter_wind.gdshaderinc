// Terrain3D Scatter wind (W1).
//
// Moves the instances of scatter layers with `wind_enabled` by the wind of the TerrainArea they grow in. Each instance
// carries in its colour's alpha which rows of the wind table (the global shader parameter scatter_wind_table, kept by the
// plugin) hold its area's wind and its layer's amounts; changing those settings changes the table, so the wind updates
// at once without re-scattering. Meshes placed by hand, and layers without wind, stay still.
//
// "Make wind materials" (ScatterLayer, Wind group) adds it to copies of a layer's materials. To use it in your own
// spatial shader:
//
//     #include "res://addons/terrain3d_scatter/materials/scatter_wind.gdshaderinc"
//     void vertex() {
//         scatter_wind(VERTEX, NORMAL, COLOR, MODEL_MATRIX, TIME); // first, while VERTEX is still in model space
//         ...
//     }
//
// For a wind model of your own, read the settings with scatter_wind_read(COLOR) and move VERTEX yourself. Either way,
// COLOR afterwards has alpha 1 again (as for an instance without wind). The bend needs rows of vertices up the plant to
// curve along: Make wind materials cuts low-poly cards into bands; a mesh of your own should have a few.
//
// The model follows the usual layers of real-time vegetation wind (Sousa, "Vegetation Procedural Animation and Shading
// in Crysis", GPU Gems 3 ch. 16; Unreal's SimpleGrassWind; Ghost of Tsushima's scrolling wind noise):
//   - main bend: the plant leans downwind, more toward its top (height squared); each point keeps its height above the
//     ground under it, so the plant bends from its root and its top dips;
//   - gusts: a noise field drifting downwind at the area's speed, so neighbours bend together and waves cross a field;
//   - sway: each plant swings a little around its lean at its own natural rate (tall plants slower: about 1 / sqrt(height));
//   - flutter: fast small motion of leaves and blades, mostly across the wind, stronger in gusts.

group_uniforms scatter_wind;
// The mesh's height in its own units (set by Make wind materials from the mesh): the bend grows from its base to this height.
uniform float scatter_wind_height : hint_range(0.05, 60.0, 0.01) = 1.0;
// How much this surface bends (1 = as the layer and the area say).
uniform float scatter_wind_bend : hint_range(0.0, 3.0, 0.01) = 1.0;
// Fast flutter of leaves, needles and blades. Make wind materials sets 0 for bark and other solid parts of tall meshes.
uniform float scatter_wind_flutter : hint_range(0.0, 3.0, 0.01) = 1.0;
group_uniforms;

// Row 0: per area slot two texels (blow x, blow z, strength, speed), (gust strength, gust size m, -, -).
// Row 1: per layer slot (amount, flutter, -, -). Written by the plugin; read with texelFetch only.
global uniform sampler2D scatter_wind_table;

struct ScatterWind {
	bool on;
	vec3 dir; // world direction the wind blows toward (horizontal, unit length)
	float bend; // the area's strength x the layer's wind_amount
	float flutter; // the area's strength x the layer's wind_flutter
	float speed; // m/s the gusts travel
	float gust; // 0..1
	float gust_size; // m
};

// Decodes the instance colour (A = -(1 + area slot + 256 x layer slot); A >= 0 means no wind) and reads the table.
ScatterWind scatter_wind_read(vec4 c) {
	ScatterWind w;
	w.on = c.a < -0.5;
	w.dir = vec3(0.0, 0.0, 1.0);
	w.bend = 0.0;
	w.flutter = 0.0;
	w.speed = 0.0;
	w.gust = 0.0;
	w.gust_size = 20.0;
	if (!w.on) {
		return w;
	}
	uint p = uint(-c.a) - 1u;
	int area = int(p % 256u);
	int layer = int(p / 256u);
	vec4 a0 = texelFetch(scatter_wind_table, ivec2(area * 2, 0), 0);
	vec4 a1 = texelFetch(scatter_wind_table, ivec2(area * 2 + 1, 0), 0);
	vec4 l = texelFetch(scatter_wind_table, ivec2(layer, 1), 0);
	vec2 d = a0.xy;
	w.dir = dot(d, d) > 1e-6 ? vec3(normalize(d).x, 0.0, normalize(d).y) : vec3(0.0, 0.0, 1.0);
	w.bend = a0.z * l.x;
	w.flutter = a0.z * l.y;
	w.speed = a0.w;
	w.gust = a1.x;
	w.gust_size = max(a1.y, 1.0);
	return w;
}

float scatter_wind_hash(vec2 p) {
	return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
}

float scatter_wind_noise(vec2 p) {
	vec2 i = floor(p);
	vec2 f = fract(p);
	vec2 u = f * f * (3.0 - 2.0 * f);
	return mix(mix(scatter_wind_hash(i), scatter_wind_hash(i + vec2(1.0, 0.0)), u.x),
			mix(scatter_wind_hash(i + vec2(0.0, 1.0)), scatter_wind_hash(i + vec2(1.0, 1.0)), u.x), u.y);
}

// world metres into model units (the basis columns are orthogonal: rotation times scale)
vec3 scatter_wind_to_model(vec3 v, vec3 c0, vec3 c1, vec3 c2) {
	return vec3(dot(c0, v) / max(dot(c0, c0), 1e-8), dot(c1, v) / max(dot(c1, c1), 1e-8), dot(c2, v) / max(dot(c2, c2), 1e-8));
}

// vertex and normal in model space; color = COLOR; model = MODEL_MATRIX; time = TIME.
void scatter_wind(inout vec3 vertex, inout vec3 normal, inout vec4 color, mat4 model, float time) {
	ScatterWind w = scatter_wind_read(color);
	if (!w.on) {
		return;
	}
	color.a = 1.0; // as for an instance without wind (R, G, B are the brightness as always)

	vec3 o = model[3].xyz;
	vec3 c0 = model[0].xyz;
	vec3 c1 = model[1].xyz;
	vec3 c2 = model[2].xyz;
	float sy = max(length(c1), 1e-4);
	float h_world = max(scatter_wind_height * sy, 0.05);
	vec3 across = vec3(-w.dir.z, 0.0, w.dir.x);

	// gusts drifting downwind: 0..1, mostly mid, sometimes calm or strong
	vec2 gp = vec2(dot(o.xz, w.dir.xz) - time * w.speed, dot(o.xz, across.xz)) / w.gust_size;
	float g = scatter_wind_noise(gp) * 0.7 + scatter_wind_noise(gp * 2.7 + vec2(13.1, 7.7)) * 0.3;
	g = smoothstep(0.15, 0.85, g);
	float push = w.bend * (1.0 - w.gust + 2.0 * w.gust * g);

	// a small sway around the lean, each plant at its own phase; tall plants swing slower. The lean itself (with the
	// gusts) does most of the moving, as in a real field: plants stay bent downwind and do not flap back and forth.
	float phase = scatter_wind_hash(o.xz) * TAU;
	float rate = TAU * 1.1 / sqrt(h_world);
	float sway = sin(time * rate + phase) * 0.7 + sin(time * rate * 2.3 + phase * 1.7) * 0.3;
	float side = sin(time * rate * 1.3 + phase * 2.1);
	float stiff = 0.2 / (1.0 + 0.5 * h_world); // radians at the top per unit of push: grass leans more than trees
	float lean = scatter_wind_bend * push * (0.8 + 0.2 * sway) * stiff;
	float lean_side = scatter_wind_bend * push * 0.08 * side * stiff;

	// main bend: a horizontal push growing with height squared (still at the root, most at the top). Each point keeps
	// its height above the ground straight under it, as on a stem rooted there, so the plant curves and its top dips.
	float y = vertex.y;
	float hn = max(y, 0.0) / max(scatter_wind_height, 1e-4);
	vec3 push_model = scatter_wind_to_model((w.dir * lean + across * lean_side) * h_world * hn * hn, c0, c1, c2);
	if (y > 0.0) {
		vec3 r = vec3(0.0, y, 0.0) + push_model;
		vertex = vec3(vertex.x, 0.0, vertex.z) + r * (y / max(length(r), 1e-6));
		normal = normalize(normal - push_model * (normal.y / max(y, 0.05)));
	}

	// flutter of leaves and blades: small and fast, mostly across the wind (whatever way the mesh's normals point),
	// nothing at the root, stronger in gusts; neighbouring points move together so leaves keep their shape
	float fl = w.flutter * scatter_wind_flutter * (0.6 + 0.8 * g) * hn * min(1.0, hn * 2.0);
	if (fl > 0.0) {
		vec3 pw = o + c0 * vertex.x + c1 * vertex.y + c2 * vertex.z;
		float t = time * (8.0 + 3.0 * scatter_wind_hash(o.xz + vec2(7.0, 3.0)));
		float k1 = sin(t + dot(pw, vec3(5.3, 4.1, 6.7)));
		float k2 = sin(t * 1.37 + dot(pw, vec3(-3.7, 7.9, 2.3)));
		vec3 fw = (across * k1 + w.dir * 0.5 * k2 + vec3(0.0, 0.3 * k1 * k2, 0.0)) * (0.025 * fl);
		vertex += scatter_wind_to_model(fw, c0, c1, c2);
	}
}
