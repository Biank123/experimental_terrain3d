#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include <godot_cpp/classes/object.hpp>
#include <godot_cpp/variant/string.hpp>

using namespace godot;

// How far Terrain3D's displacement moves the drawn ground (tessellation + texture heights), worked out on the CPU the way
// its displacement buffer shader does. The terrain's height data doesn't contain it, so water built from that data alone
// is cut by the displaced river bed. Built for one mesh or simulation, main thread only.
class GroundDisplacement {
	struct Tex {
		bool used = false, detiled = false;
		float offset = 0.f, scale = 0.f, uv = 0.1f, mean = 0.5f;
		int w = 0, h = 0;
		std::vector<uint8_t> a; // height (albedo alpha)
		float sample(float u, float v) const;
	};
	struct Corner {
		int id[2] = { 0, 0 };
		float w[2] = { 1.f, 0.f };
		float scale = 1.f, c = 1.f, s = 0.f;
	};
	std::vector<Tex> tex;
	std::unordered_map<int64_t, Corner> cache;
	Object *data = nullptr;
	float vs = 1.f, amount = 0.f, sharpness = 4.f;
	bool on = false;

	const Corner &corner(int x, int z);

public:
	// p_amount: 0 off .. 1 as drawn. Off too when the terrain has no tessellation or no texture is displaced.
	GroundDisplacement(Object *p_terrain, Object *p_data, float p_amount);
	bool active() const { return on; }
	// What it depends on, cheaply (no textures read); empty when it is off.
	static String signature(Object *p_terrain, float p_amount);
	// Metres at world (x, z), up along the ground's normal (on flat ground: the height).
	float at(float x, float z);
};
