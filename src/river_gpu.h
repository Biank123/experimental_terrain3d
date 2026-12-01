#pragma once

#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/string.hpp>
#include <vector>

#include "core/river_swe.h"

using namespace godot;

// The full-momentum river simulation (core/river_swe.h) on the graphics card, on a rendering device of its own. Make, use
// and destroy it on one thread.
class RiverGpu {
	RenderingDevice *rd = nullptr;
	RID shader[3], pipeline[3], set[3], buf[8];
	float dx = 1.f, g = 9.81f;
	sc::SweParams p;

	void free_all();

public:
	sc::SweGrid G;
	double time = 0.0, drained = 0.0, spilled = 0.0, avg_time = 0.0;
	std::vector<float> h, hu, hv, hf, spill; // the last read()

	~RiverGpu() { free_all(); }
	// False (with why) when there is no compute, or not enough memory.
	bool setup(const sc::RiverSim &S, String &r_error);
	// Runs p_steps and waits for them.
	bool run(int p_steps, bool p_average);
	bool read(); // false: not finite
	double volume() const;
	bool finish(sc::RiverSim &S);
};
