// P4: river simulation. Engine-free, unit-tested in tests/core_test.cpp.
//
// A 2D shallow-water simulation on a grid around a river's centre line. Each cell holds a water depth over its ground;
// water moves through the faces between cells. The face flux follows the "local inertial" form of the shallow-water
// equations (Bates, Horritt & Fewtrell 2010, the scheme of LISFLOOD-FP), with:
//   - Manning bed friction, applied semi-implicitly: q' = (q - g h dt dEta/dx) / (1 + g dt n^2 |q| / h^(7/3)). Its
//     steady state on a slope is Manning's normal flow, q = h^(5/3) sqrt(S) / n (n: TerrainPath.sim_roughness), at
//     any cell size;
//   - the flow depth at a face is max(surface) - max(ground), so water pours over a step's lip with the depth it has
//     there, not with the height of the drop;
//   - a Froude limit (|q| <= Fr h sqrt(g h), Fr = 1) on the whole flow, x and z together, so water that falls does not
//     also run sideways along the face: at a fall's lip the flow is critical, as at a real free overfall,
//     and on steep reaches the water can't race into a mm-thin sheet (the local inertial form is unstable there);
//   - water falling down a steep face (fast, and the bed drops along its way) presses sideways less: the pressure of a
//     sheet on a slope is that of its thickness at right angles to it, cos^2 of the angle, and it may run faster than
//     critical there. Without this it creeps down at about 2 m/s, pushed outward all the way, and fans out over the face.
//     Standing water over a steep bed (a pool against a wall) is left alone;
//   - a little diffusion of the old flux with its neighbours (theta, de Almeida et al. 2012) against checkerboarding;
//   - a volume limit: a cell never sends more water than it holds, so depths stay >= 0 and water is conserved.
// The time step follows the wave speed (alpha 0.7 of the CFL limit).
//
// Only the cells near the river ("active") are simulated, so cost follows the river, not its bounding box.
//   - source cells (around the first point) get the discharge;
//   - outlet cells (around the last point) let everything above their outlet level drain away (a free outfall);
//   - water that flows from an active cell into an inactive one leaves the simulation: that is spill, water that
//     overflows the corridor, reported to you as "the river overflows its channel here".
// Run step() until steady() says so (outflow matches inflow and the depths stop changing), or until a time limit.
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
	std::vector<float> qx, qz; // flux per metre of face (m2/s) from cell i to i + 1 (qx) and to i + nx (qz)
	std::vector<float> u, v; // velocity (m/s) along x and z
	std::vector<uint8_t> kind;
	std::vector<float> outlet_level; // per cell: water above this drains away (outlet cells only)
	std::vector<int> cells; // the active cells (index = z * nx + x)
	std::vector<float> foam; // per cell, 0..1: whitewater carried by the flow (full-momentum solvers; empty otherwise)
	int settled = -1; // the full-momentum solvers: 1 settled, 0 ran out of time (-1 = judged by the rates below)
	std::vector<float> falling; // per cell: 0 ordinary flow .. 1 falling straight down
	std::vector<float> spill_at; // per cell: m3 that left the corridor from here (overflow), summed

	float inflow = 1.f; // m3/s over all source cells (when source_rate is empty)
	std::vector<float> source_rate; // optional, per cell: m3/s added there (several rivers, each with its own discharge)
	float manning = 0.035f; // bed roughness (s/m^(1/3)): 0.03 clean channel, 0.035 natural, 0.05 rocky / weedy
	std::vector<float> manning_at; // optional, per cell (full-momentum solvers): the bed's roughness there
	// per cell, 1 where an obstacle (TerrainPath.sim_obstacle_group) raised the ground; empty = none. Only for drawing:
	// the water surface goes on through these cells (the obstacle hides it), the flow treats them as ground.
	std::vector<uint8_t> obstacle;
	float froude_max = 1.f; // the fastest flow, as a Froude number (1 = critical, as over a fall's lip)
	float fall_speed = 3.f; // a face may run up to 1 + this times the Froude limit (0 = the same limit as everywhere)
	bool fall_pressure = true; // less sideways pressure in falling water (see above)
	float theta = 0.9f; // 1 = no flux diffusion
	float gravity = 9.81f;

	double time = 0.0; // simulated seconds
	double drained = 0.0, spilled = 0.0, added = 0.0; // m3 in total
	float outflow_rate = 0.f; // m3/s leaving (outlets + spill), smoothed
	float change_rate = 1.f; // largest |depth change| per second in the last step, smoothed
	float max_depth = 0.f;
	float max_speed = 0.f; // m/s, from the last step

	int idx(int x, int z) const { return z * nx + x; }
	void resize(int p_nx, int p_nz) {
		nx = p_nx;
		nz = p_nz;
		const size_t n = (size_t)nx * nz;
		b.assign(n, 0.f);
		d.assign(n, 0.f);
		qx.assign(n, 0.f);
		qz.assign(n, 0.f);
		u.assign(n, 0.f);
		v.assign(n, 0.f);
		kind.assign(n, INACTIVE);
		outlet_level.assign(n, 0.f);
		spill_at.assign(n, 0.f);
		falling.assign(n, 0.f);
		cells.clear();
	}
	void finish_setup() {
		cells.clear();
		for (int i = 0; i < nx * nz; i++) {
			if (kind[i] != INACTIVE) cells.push_back(i);
			else d[i] = 0.f; // inactive cells are dry ground: water poured there is spill
		}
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

	// A stable time step for the current depths and speeds (alpha 0.7 of the wave crossing a cell), at most p_max.
	float stable_dt(float p_max = 0.25f) const {
		const float c = std::sqrt(gravity * std::max(0.01f, max_depth)) + max_speed;
		return std::min(p_max, 0.7f * cell / std::max(1e-3f, c));
	}

	// One step of p_dt seconds.
	void step(float p_dt) {
		const float area = cell * cell;
		const float g = gravity, n2 = manning * manning;
		auto active = [&](int i) { return kind[i] != INACTIVE; };
		// 1. face fluxes (local inertial, Manning friction, Froude limit). The friction and the limit act on the whole flow,
		// not on x and z apart: on a fall the water has all its speed downhill and almost none left to spread sideways.
		hx.assign(qx.size(), 0.f);
		hz.assign(qz.size(), 0.f);
		nqx.assign(qx.size(), 0.f);
		nqz.assign(qz.size(), 0.f);
		auto depth = [&](int a, int c) {
			const bool aa = active(a), ac = active(c);
			if (!aa && !ac) return 0.f;
			const float ea = b[a] + (aa ? d[a] : 0.f), ec = b[c] + (ac ? d[c] : 0.f);
			return std::max(0.f, std::max(ea, ec) - std::max(b[a], b[c]));
		};
		auto smoothed = [&](const std::vector<float> &f, int i, int step_, bool has_prev, bool has_next) {
			if (theta >= 1.f || !has_prev || !has_next) return f[i];
			return theta * f[i] + 0.5f * (1.f - theta) * (f[i - step_] + f[i + step_]);
		};
		// the flux after gravity, before friction and the limit
		auto pushed = [&](int a, int c, float hf, float q_old) {
			const float ea = b[a] + (active(a) ? d[a] : 0.f), ec = b[c] + (active(c) ? d[c] : 0.f);
			float grad = ec - ea;
			if (fall_pressure && active(a) && active(c)) {
				const float f = falling[ea >= ec ? a : c]; // the water it would come from
				if (f > 0.f) grad = (b[c] - b[a]) + (d[c] - d[a]) * (1.f - f); // the bed still steers it, the depth pushes less
			}
			float q = q_old - g * hf * p_dt * grad / cell;
			if (!active(a)) q = std::min(q, 0.f); // dry ground outside the corridor sends nothing back
			if (!active(c)) q = std::max(q, 0.f);
			return q;
		};
		for (int i : cells) {
			const int x = i % nx, z = i / nx;
			if (x + 1 < nx && (hx[i] = depth(i, i + 1)) >= 1e-4f) nqx[i] = pushed(i, i + 1, hx[i], smoothed(qx, i, 1, x > 0, x + 2 < nx));
			if (z + 1 < nz && (hz[i] = depth(i, i + nx)) >= 1e-4f) nqz[i] = pushed(i, i + nx, hz[i], smoothed(qz, i, nx, z > 0, z + 2 < nz));
			// the face to an inactive neighbour isn't visited from it
			if (x > 0 && !active(i - 1) && (hx[i - 1] = depth(i - 1, i)) >= 1e-4f) nqx[i - 1] = pushed(i - 1, i, hx[i - 1], 0.f);
			if (z > 0 && !active(i - nx) && (hz[i - nx] = depth(i - nx, i)) >= 1e-4f) nqz[i - nx] = pushed(i - nx, i, hz[i - nx], 0.f);
		}
		// speed across a face: the mean of the two faces, running the other way, of the cell the water comes from
		auto mean_speed = [&](const std::vector<float> &q, const std::vector<float> &h, int k0, int k1) {
			float sq = 0.f, sh = 0.f;
			for (int k : { k0, k1 })
				if (k >= 0 && h[k] >= 1e-4f) {
					sq += q[k];
					sh += h[k];
				}
			return sh > 0.f ? sq / sh : 0.f;
		};
		auto limited = [&](float q, float hf, float cross, float cross_old, float q_old, int from) {
			const float w_old = q_old / hf;
			const float mag_old = std::sqrt(w_old * w_old + cross_old * cross_old);
			q /= 1.f + g * p_dt * n2 * mag_old / std::pow(hf, 4.f / 3.f);
			const float w = q / hf, mag = std::sqrt(w * w + cross * cross), wmax = froude_max * (1.f + fall_speed * falling[from]) * std::sqrt(g * hf);
			return mag > wmax ? q * (wmax / mag) : q;
		};
		lx.assign(qx.size(), 0.f);
		lz.assign(qz.size(), 0.f);
		auto do_x = [&](int i) { // between i and i + 1
			const int z = i / nx;
			if (hx[i] < 1e-4f) return;
			const int from = nqx[i] >= 0.f ? i : i + 1, k0 = z > 0 ? from - nx : -1, k1 = z + 1 < nz ? from : -1;
			lx[i] = limited(nqx[i], hx[i], mean_speed(nqz, hz, k0, k1), mean_speed(qz, hz, k0, k1), qx[i], from);
		};
		auto do_z = [&](int i) { // between i and i + nx
			const int x = i % nx;
			if (hz[i] < 1e-4f) return;
			const int from = nqz[i] >= 0.f ? i : i + nx, k0 = x > 0 ? from - 1 : -1, k1 = x + 1 < nx ? from : -1;
			lz[i] = limited(nqz[i], hz[i], mean_speed(nqx, hx, k0, k1), mean_speed(qx, hx, k0, k1), qz[i], from);
		};
		for (int i : cells) {
			const int x = i % nx, z = i / nx;
			if (x + 1 < nx) do_x(i);
			if (z + 1 < nz) do_z(i);
			if (x > 0 && !active(i - 1)) do_x(i - 1);
			if (z > 0 && !active(i - nx)) do_z(i - nx);
		}
		qx.swap(lx);
		qz.swap(lz);
		// 2. a cell never sends more than it holds: scale its outgoing faces
		scale.assign(d.size(), 1.f);
		for (int i : cells) {
			const int x = i % nx, z = i / nx;
			float out = 0.f;
			if (x + 1 < nx) out += std::max(0.f, qx[i]);
			if (x > 0) out += std::max(0.f, -qx[i - 1]);
			if (z + 1 < nz) out += std::max(0.f, qz[i]);
			if (z > 0) out += std::max(0.f, -qz[i - nx]);
			out *= cell * p_dt;
			if (out > d[i] * area && out > 1e-12f) scale[i] = d[i] * area / out;
		}
		for (int i : cells) {
			const int x = i % nx, z = i / nx;
			auto lim = [&](std::vector<float> &f, int k, int donor_pos, int donor_neg) { f[k] *= f[k] > 0.f ? scale[donor_pos] : scale[donor_neg]; };
			if (x + 1 < nx) lim(qx, i, i, i + 1);
			if (z + 1 < nz) lim(qz, i, i, i + nx);
			if (x > 0 && !active(i - 1)) lim(qx, i - 1, i - 1, i);
			if (z > 0 && !active(i - nx)) lim(qz, i - nx, i - nx, i);
		}
		// 3. depths and velocities from what flows in and out
		const int nsrc = std::max(1, source_count());
		const bool per_cell = !source_rate.empty();
		const float src_add = inflow * p_dt / (nsrc * area);
		float worst = 0.f, deepest = 0.f, fastest = 0.f;
		double drained_now = 0.0, spilled_now = 0.0;
		for (int i : cells) {
			const int x = i % nx, z = i / nx;
			const float w = x > 0 ? qx[i - 1] : 0.f, e = x + 1 < nx ? qx[i] : 0.f; // + = flowing toward +x
			const float nn = z > 0 ? qz[i - nx] : 0.f, s = z + 1 < nz ? qz[i] : 0.f;
			// what goes into inactive neighbours leaves the simulation (overflow out of the corridor)
			float lost = 0.f;
			if (x + 1 < nx && !active(i + 1)) lost += std::max(0.f, e);
			if (x > 0 && !active(i - 1)) lost += std::max(0.f, -w);
			if (z + 1 < nz && !active(i + nx)) lost += std::max(0.f, s);
			if (z > 0 && !active(i - nx)) lost += std::max(0.f, -nn);
			if (lost > 0.f) {
				spill_at[i] += lost * cell * p_dt;
				spilled_now += lost * cell * p_dt;
			}
			const float d0 = d[i];
			float d1 = std::max(0.f, d0 + p_dt * (w - e + nn - s) / cell);
			if (kind[i] == SOURCE) d1 += per_cell ? source_rate[i] * p_dt / area : src_add;
			if (kind[i] == OUTLET) { // a free outfall: everything above the outlet level drains away
				const float keep = std::max(0.f, outlet_level[i] - b[i]);
				if (d1 > keep) {
					drained_now += (d1 - keep) * area;
					d1 = keep;
				}
			}
			d[i] = d1;
			// velocity at the cell centre: the mean of its two faces' flux in each direction over the depth
			if (d1 > 1e-3f) {
				u[i] = 0.5f * (w + e) / d1;
				v[i] = 0.5f * (nn + s) / d1;
				const float lim_u = 4.f * std::sqrt(g * d1) + 1.f; // a nearly dry cell fed by a full face: not a real speed
				const float sp = std::sqrt(u[i] * u[i] + v[i] * v[i]);
				if (sp > lim_u) {
					u[i] *= lim_u / sp;
					v[i] *= lim_u / sp;
				}
				fastest = std::max(fastest, std::min(sp, lim_u));
			} else {
				u[i] = v[i] = 0.f;
			}
			// falling: fast for its depth, with the bed dropping the way it runs (eased over a few steps, so it can't flicker)
			float fall_to = 0.f;
			if (d1 > 2e-3f) {
				const float sp = std::sqrt(u[i] * u[i] + v[i] * v[i]);
				const float fr = sp / std::sqrt(g * d1);
				if (fr > 0.5f) {
					const int xd = u[i] >= 0.f ? std::min(x + 1, nx - 1) : std::max(x - 1, 0), zd = v[i] >= 0.f ? std::min(z + 1, nz - 1) : std::max(z - 1, 0);
					auto drop = [&](int j) { return b[j] > -1.0e3f ? std::max(0.f, (b[i] - b[j]) / cell) : 0.f; };
					const float grade = (drop(idx(xd, z)) * std::fabs(u[i]) + drop(idx(x, zd)) * std::fabs(v[i])) / sp;
					const float t = std::min(1.f, (fr - 0.5f) / 0.4f);
					fall_to = t * grade * grade / (1.f + grade * grade); // 1 - cos^2
				}
			}
			falling[i] += (fall_to - falling[i]) * 0.2f;
			worst = std::max(worst, std::fabs(d1 - d0) / p_dt); // steady: every depth stays (sources included: what comes in flows on)
			deepest = std::max(deepest, d1);
		}
		max_depth = deepest;
		max_speed = fastest;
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
		if (settled >= 0) return settled == 1;
		const float q = total_inflow();
		return time > 10.0 && std::fabs(outflow_rate - q) <= p_tolerance * std::max(1e-3f, q) && change_rate <= p_rate;
	}
	// Spill as a share of the inflow, from the totals so far.
	float spill_share() const { return added > 0.0 ? (float)(spilled / added) : 0.f; }

	// How rough a natural stream's bed is at its slope (Jarrett 1984, steep streams: n = 0.32 S^0.38 R^-0.16): steep ones are
	// bouldery and rough, which is what keeps their water from racing into a thin sheet that climbs the banks.
	static float natural_roughness(float p_slope, float p_depth) {
		const float n = 0.32f * std::pow(std::max(1e-4f, p_slope), 0.38f) * std::pow(std::max(0.1f, p_depth), -0.16f);
		return std::min(0.13f, std::max(0.04f, n));
	}

private:
	std::vector<float> nqx, nqz, lx, lz, hx, hz, scale; // scratch, kept between steps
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
