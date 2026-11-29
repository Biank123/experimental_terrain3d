// P4: river simulation. Engine-free, unit-tested in tests/core_test.cpp.
//
// A 2D shallow-water simulation on a grid around a river's centre line, using the "virtual pipes" scheme (O'Brien &
// Hodgins 1995; Mei, Decaudin & Hu 2007): each cell holds a water depth over its ground, and water flows to its four
// neighbours through pipes, driven by the difference in water surface height. It is stable with large time steps and
// cheap per cell, which is why fast terrain-erosion simulators use it.
//
// Only the cells near the river ("active") are simulated, so cost follows the river, not its bounding box.
//   - source cells (around the first point) get the discharge;
//   - outlet cells (around the last point) let everything above their outlet level drain away (a free outfall);
//   - water that flows from an active cell into an inactive one leaves the simulation: that is spill, water that
//     overflows the corridor, reported to you as "the river overflows its channel here".
// Bed friction damps the pipe flow, more in shallow water, so the river settles into a steady state. Run step() until
// steady() says so (outflow matches inflow and the depths stop changing), or until a time limit.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace sc {

struct RiverSim {
	enum Kind : uint8_t { INACTIVE = 0, WATER = 1, SOURCE = 2, OUTLET = 3 };

	int nx = 0, nz = 0;
	float cell = 1.f; // metres
	float ox = 0.f, oz = 0.f; // world position of the centre of cell (0, 0)
	std::vector<float> b; // ground height per cell (all cells, inactive included)
	std::vector<float> d; // water depth
	std::vector<float> fl, fr, ft, fb; // outflow through the pipe to x-1, x+1, z-1, z+1 (m3/s)
	std::vector<float> u, v; // velocity (m/s) along x and z
	std::vector<uint8_t> kind;
	std::vector<float> outlet_level; // per cell: water above this drains away (outlet cells only)
	std::vector<int> cells; // the active cells (index = z * nx + x)
	std::vector<float> spill_at; // per cell: m3 that left the corridor from here (overflow), summed

	float inflow = 1.f; // m3/s over all source cells (when source_rate is empty)
	std::vector<float> source_rate; // optional, per cell: m3/s added there (several rivers, each with its own discharge)
	float friction = 0.35f; // m/s: damping of the pipe flow is friction / depth per second
	float gravity = 9.81f;

	double time = 0.0; // simulated seconds
	double drained = 0.0, spilled = 0.0, added = 0.0; // m3 in total
	float outflow_rate = 0.f; // m3/s leaving (outlets + spill), smoothed
	float change_rate = 1.f; // largest |depth change| per second in the last step, smoothed
	float max_depth = 0.f;

	int idx(int x, int z) const { return z * nx + x; }
	void resize(int p_nx, int p_nz) {
		nx = p_nx;
		nz = p_nz;
		const size_t n = (size_t)nx * nz;
		b.assign(n, 0.f);
		d.assign(n, 0.f);
		fl.assign(n, 0.f);
		fr.assign(n, 0.f);
		ft.assign(n, 0.f);
		fb.assign(n, 0.f);
		u.assign(n, 0.f);
		v.assign(n, 0.f);
		kind.assign(n, INACTIVE);
		outlet_level.assign(n, 0.f);
		spill_at.assign(n, 0.f);
		cells.clear();
	}
	void finish_setup() {
		cells.clear();
		for (int i = 0; i < nx * nz; i++)
			if (kind[i] != INACTIVE) cells.push_back(i);
		max_depth = 0.f;
		for (int i : cells) max_depth = std::max(max_depth, d[i]);
	}
	int source_count() const {
		int n = 0;
		for (int i : cells) n += kind[i] == SOURCE;
		return n;
	}
	float water_volume() const {
		double s = 0.0;
		for (int i : cells) s += d[i];
		return (float)(s * cell * cell);
	}

	// A stable time step for the current depths (a quarter of the shallow-water wave crossing a cell), at most p_max.
	float stable_dt(float p_max = 0.25f) const {
		const float c = std::sqrt(gravity * std::max(0.01f, max_depth));
		return std::min(p_max, 0.25f * cell / c);
	}

	// One step of p_dt seconds.
	void step(float p_dt) {
		const float area = cell * cell;
		const float k = p_dt * gravity * cell; // flux gain per metre of surface difference (pipe area = cell^2, length = cell)
		auto surf = [&](int i) { return b[i] + d[i]; };
		// 1. pipe fluxes, scaled so a cell never sends more water than it holds
		for (int i : cells) {
			const int x = i % nx, z = i / nx;
			const float h = surf(i);
			const float damp = 1.f / (1.f + p_dt * friction / std::max(0.03f, d[i]));
			auto pipe = [&](float f, int nx_, int nz_) {
				if (nx_ < 0 || nz_ < 0 || nx_ >= nx || nz_ >= nz) return 0.f; // the grid's edge: a wall
				const int j = idx(nx_, nz_);
				const float hj = kind[j] == INACTIVE ? b[j] : surf(j); // inactive: dry ground, water poured there is spill
				return std::max(0.f, f * damp + k * (h - hj));
			};
			float l = pipe(fl[i], x - 1, z), r = pipe(fr[i], x + 1, z), t = pipe(ft[i], x, z - 1), bo = pipe(fb[i], x, z + 1);
			const float out = (l + r + t + bo) * p_dt;
			if (out > 1e-12f) {
				const float s = std::min(1.f, d[i] * area / out);
				l *= s;
				r *= s;
				t *= s;
				bo *= s;
			}
			fl[i] = l;
			fr[i] = r;
			ft[i] = t;
			fb[i] = bo;
		}
		// 2. depths and velocities from what flows in and out
		const int nsrc = std::max(1, source_count());
		const bool per_cell = !source_rate.empty();
		const float src_add = inflow * p_dt / (nsrc * area);
		float worst = 0.f, deepest = 0.f;
		double drained_now = 0.0, spilled_now = 0.0;
		for (int i : cells) {
			const int x = i % nx, z = i / nx;
			auto in_from = [&](int nx_, int nz_, const std::vector<float> &f) {
				if (nx_ < 0 || nz_ < 0 || nx_ >= nx || nz_ >= nz) return 0.f;
				const int j = idx(nx_, nz_);
				return kind[j] == INACTIVE ? 0.f : f[j];
			};
			const float in_l = in_from(x - 1, z, fr), in_r = in_from(x + 1, z, fl), in_t = in_from(x, z - 1, fb), in_b = in_from(x, z + 1, ft);
			const float out = fl[i] + fr[i] + ft[i] + fb[i];
			// what goes into inactive neighbours leaves the simulation (overflow out of the corridor)
			float lost = 0.f;
			if (x > 0 && kind[idx(x - 1, z)] == INACTIVE) lost += fl[i];
			if (x < nx - 1 && kind[idx(x + 1, z)] == INACTIVE) lost += fr[i];
			if (z > 0 && kind[idx(x, z - 1)] == INACTIVE) lost += ft[i];
			if (z < nz - 1 && kind[idx(x, z + 1)] == INACTIVE) lost += fb[i];
			if (lost > 0.f) {
				spill_at[i] += lost * p_dt;
				spilled_now += lost * p_dt;
			}
			const float d0 = d[i];
			float d1 = std::max(0.f, d0 + p_dt * (in_l + in_r + in_t + in_b - out) / area);
			if (kind[i] == SOURCE) d1 += per_cell ? source_rate[i] * p_dt / area : src_add;
			if (kind[i] == OUTLET) { // a free outfall: everything above the outlet level drains away
				const float keep = std::max(0.f, outlet_level[i] - b[i]);
				if (d1 > keep) {
					drained_now += (d1 - keep) * area;
					d1 = keep;
				}
			}
			d[i] = d1;
			// velocity: mean flow through the cell in each direction over the mean depth
			const float dbar = 0.5f * (d0 + d1);
			if (dbar > 1e-3f) {
				u[i] = 0.5f * (in_l - fl[i] + fr[i] - in_r) / (cell * dbar);
				v[i] = 0.5f * (in_t - ft[i] + fb[i] - in_b) / (cell * dbar);
			} else {
				u[i] = v[i] = 0.f;
			}
			worst = std::max(worst, std::fabs(d1 - d0) / p_dt); // steady: every depth stays (sources included: what comes in flows on)
			deepest = std::max(deepest, d1);
		}
		max_depth = deepest;
		time += p_dt;
		added += (double)total_inflow() * p_dt;
		drained += drained_now;
		spilled += spilled_now;
		const float a = std::min(1.f, p_dt / 5.f); // about 5 s of smoothing
		outflow_rate += ((float)((drained_now + spilled_now) / p_dt) - outflow_rate) * a;
		change_rate += (worst - change_rate) * a;
	}

	float total_inflow() const {
		if (source_rate.empty()) return inflow;
		double s = 0.0;
		for (int i : cells)
			if (kind[i] == SOURCE) s += source_rate[i];
		return (float)s;
	}
	// Steady: outflow within p_tolerance of the inflow and depths changing less than p_rate m/s.
	bool steady(float p_tolerance = 0.03f, float p_rate = 0.002f) const {
		const float q = total_inflow();
		return time > 10.0 && std::fabs(outflow_rate - q) <= p_tolerance * std::max(1e-3f, q) && change_rate <= p_rate;
	}
	// Spill as a share of the inflow, from the totals so far.
	float spill_share() const { return added > 0.0 ? (float)(spilled / added) : 0.f; }
};

// Marks the cells within p_radius[i] of the polyline (p_x, p_z per sample) as WATER and stores, per cell, the nearest
// sample and its distance. Cells already marked keep the nearer sample.
inline void mark_corridor(RiverSim &r_sim, const std::vector<float> &p_x, const std::vector<float> &p_z, const std::vector<float> &p_radius,
		std::vector<int> &r_nearest, std::vector<float> &r_dist) {
	const int n = (int)p_x.size();
	r_nearest.assign((size_t)r_sim.nx * r_sim.nz, -1);
	r_dist.assign((size_t)r_sim.nx * r_sim.nz, 1e30f);
	for (int s = 0; s + 1 < n; s++) {
		const float r = std::max(p_radius[s], p_radius[s + 1]);
		const float x0 = std::min(p_x[s], p_x[s + 1]) - r, x1 = std::max(p_x[s], p_x[s + 1]) + r;
		const float z0 = std::min(p_z[s], p_z[s + 1]) - r, z1 = std::max(p_z[s], p_z[s + 1]) + r;
		const int cx0 = std::max(0, (int)std::floor((x0 - r_sim.ox) / r_sim.cell)), cx1 = std::min(r_sim.nx - 1, (int)std::ceil((x1 - r_sim.ox) / r_sim.cell));
		const int cz0 = std::max(0, (int)std::floor((z0 - r_sim.oz) / r_sim.cell)), cz1 = std::min(r_sim.nz - 1, (int)std::ceil((z1 - r_sim.oz) / r_sim.cell));
		const float vx = p_x[s + 1] - p_x[s], vz = p_z[s + 1] - p_z[s];
		const float len2 = vx * vx + vz * vz;
		for (int cz = cz0; cz <= cz1; cz++)
			for (int cx = cx0; cx <= cx1; cx++) {
				const float wx = r_sim.ox + cx * r_sim.cell, wz = r_sim.oz + cz * r_sim.cell;
				float t = len2 > 1e-12f ? ((wx - p_x[s]) * vx + (wz - p_z[s]) * vz) / len2 : 0.f;
				t = std::min(1.f, std::max(0.f, t));
				const float px = p_x[s] + vx * t, pz = p_z[s] + vz * t;
				const float dist = std::sqrt((wx - px) * (wx - px) + (wz - pz) * (wz - pz));
				const float rad = p_radius[s] + (p_radius[s + 1] - p_radius[s]) * t;
				const int i = r_sim.idx(cx, cz);
				if (dist <= rad && dist < r_dist[i]) {
					r_dist[i] = dist;
					r_nearest[i] = t < 0.5f ? s : s + 1;
					if (r_sim.kind[i] == RiverSim::INACTIVE) r_sim.kind[i] = RiverSim::WATER;
				}
			}
	}
}

} // namespace sc
