#include "../src/core/scatter_core.h"
#include "../src/core/scatter_record.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
using namespace sc;

static int fails = 0;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL: %s\n", msg); fails++; } else printf("ok:   %s\n", msg); } while (0)

int main() {
	// Synthetic terrain: 2x2 regions of 256^2, rolling hills, all texture id 1.
	const int RS = 256;
	std::vector<std::vector<float>> hs;
	std::vector<std::vector<uint32_t>> cs;
	Scene scene;
	TerrainView tv;
	scene.terrain = &tv;
	tv.region_size = RS;
	tv.vertex_spacing = 1.f;
	for (int ry = 0; ry < 2; ry++)
		for (int rx = 0; rx < 2; rx++) {
			hs.emplace_back(RS * RS);
			cs.emplace_back(RS * RS, (1u << 27)); // base=1
			auto &h = hs.back();
			for (int y = 0; y < RS; y++)
				for (int x = 0; x < RS; x++) {
					float wx = rx * RS + x, wz = ry * RS + y;
					h[y * RS + x] = 8.f * std::sin(wx * 0.05f) * std::cos(wz * 0.04f);
				}
			tv.add_region(rx, ry, h.data(), cs.back().data());
		}

	LayerParams rocks; rocks.name = "rocks"; rocks.seed = 11; rocks.density = 0.01f; rocks.min_spacing = 6.f;
	rocks.footprint = 1.5f; rocks.scale_min = 0.8f; rocks.scale_max = 2.f; rocks.mesh_ids = { 0 };
	LayerParams trees; trees.name = "trees"; trees.seed = 22; trees.density = 0.02f; trees.footprint = 2.f; trees.mesh_ids = { 1 };
	trees.avoid = { { 0, 1.0f } }; // trees avoid rocks
	trees.slope_max = 35.f;
	LayerParams grass; grass.name = "grass"; grass.seed = 33; grass.density = 4.f; grass.footprint = 0.1f; grass.mesh_ids = { 2 };
	grass.use_raster = true; grass.raster_res = 0.25f; grass.avoid = { { 0, 0.2f }, { 1, 0.3f } };
	// index 0 = highest priority
	scene.layers = { rocks, trees, grass };
	trees.avoid = { { 0, 1.0f } };
	scene.layers[1].avoid = { { 0, 1.0f } };
	scene.layers[2].avoid = { { 0, 0.2f }, { 1, 0.3f } };

	// 1) determinism
	{
		CellGenerator a(scene), b(scene);
		CellResult r1 = a.generate(3, 4), r2 = b.generate(3, 4);
		bool same = r1.per_layer.size() == r2.per_layer.size();
		for (size_t l = 0; same && l < r1.per_layer.size(); l++) {
			same = r1.per_layer[l].size() == r2.per_layer[l].size();
			for (size_t i = 0; same && i < r1.per_layer[l].size(); i++)
				same = r1.per_layer[l][i].ox == r2.per_layer[l][i].ox && r1.per_layer[l][i].oz == r2.per_layer[l][i].oz;
		}
		CHECK(same, "determinism: same cell twice gives identical output");
	}

	// 1b) handedness (flipped-normals fix): every basis must be right-handed (x cross y = z, det > 0),
	// orthogonal, and its Y axis must be the up vector. A mirrored basis flips normals and winding in Godot.
	{
		int checked = 0, mirrored = 0, nonortho = 0;
		const float aligns[] = { 0.f, 0.5f, 1.f };
		const float tilts[] = { 0.f, 0.5f };
		const float yaws[] = { 0.f, 0.37f, 1.f };
		for (float al : aligns) for (float ti : tilts) for (float yw : yaws) {
			Scene s2;
			s2.terrain = &tv;
			LayerParams L; L.name = "h"; L.seed = 5; L.density = 0.05f; L.footprint = 0.3f; L.mesh_ids = { 0 };
			L.align_to_normal = al; L.tilt_max = ti; L.yaw_random = yw; L.y_scale_variation = 0.3f;
			s2.layers = { L };
			for (int cz = 2; cz < 5; cz++) for (int cx = 2; cx < 5; cx++) {
				CellGenerator g(s2);
				CellResult r = g.generate(cx, cz);
				for (auto &lay : r.per_layer) for (auto &in : lay) {
					const float *b = in.b;
					// det of columns x,y,z
					float det = b[0] * (b[4] * b[8] - b[5] * b[7]) - b[3] * (b[1] * b[8] - b[2] * b[7]) + b[6] * (b[1] * b[5] - b[2] * b[4]);
					checked++;
					if (det <= 0.f) mirrored++;
					float dxy = b[0] * b[3] + b[1] * b[4] + b[2] * b[5];
					float dxz = b[0] * b[6] + b[1] * b[7] + b[2] * b[8];
					float dyz = b[3] * b[6] + b[4] * b[7] + b[5] * b[8];
					if (std::fabs(dxy) > 1e-3f || std::fabs(dxz) > 1e-3f || std::fabs(dyz) > 1e-3f) nonortho++;
				}
			}
		}
		printf("      %d bases checked, %d mirrored, %d non-orthogonal\n", checked, mirrored, nonortho);
		CHECK(checked > 0 && mirrored == 0, "transforms are right-handed (no mirrored basis, normals not flipped)");
		CHECK(nonortho == 0, "transform axes are mutually orthogonal");
	}

	// 2) overlap rules hold across ALL cells, including cell borders
	{
		std::vector<CellResult> all;
		for (int cz = 0; cz < 16; cz++)
			for (int cx = 0; cx < 16; cx++) { CellGenerator g(scene); all.push_back(g.generate(cx, cz)); }
		std::vector<Instance> R, T, G;
		for (auto &c : all) {
			R.insert(R.end(), c.per_layer[0].begin(), c.per_layer[0].end());
			T.insert(T.end(), c.per_layer[1].begin(), c.per_layer[1].end());
			G.insert(G.end(), c.per_layer[2].begin(), c.per_layer[2].end());
		}
		printf("      counts: rocks=%zu trees=%zu grass=%zu\n", R.size(), T.size(), G.size());
		int bad_tr = 0;
		for (auto &t : T) for (auto &r : R) {
			float dx = t.gx - r.gx, dz = t.gz - r.gz, rr = t.r + r.r + 1.0f - 0.01f;
			if (dx * dx + dz * dz < rr * rr) bad_tr++;
		}
		CHECK(bad_tr == 0, "trees never overlap rocks (incl. across cell borders)");
		int bad_gr = 0;
		for (auto &g : G) {
			for (auto &r : R) { float dx = g.gx - r.gx, dz = g.gz - r.gz, rr = r.r + 0.2f + 0.1f - 0.3f; if (rr > 0 && dx * dx + dz * dz < rr * rr) { bad_gr++; break; } }
		}
		CHECK(bad_gr == 0, "grass never inside rocks (raster path, conservative tolerance)");
		int bad_sp = 0;
		for (size_t i = 0; i < R.size(); i++) for (size_t j = i + 1; j < R.size(); j++) {
			float dx = R[i].gx - R[j].gx, dz = R[i].gz - R[j].gz;
			if (dx * dx + dz * dz < 6.f * 6.f - 0.01f) bad_sp++;
		}
		CHECK(bad_sp == 0, "rock min_spacing respected across borders");
		// no duplicates across cells
		std::vector<std::pair<float, float>> pts;
		for (auto &r : R) pts.push_back({ r.gx, r.gz });
		std::sort(pts.begin(), pts.end());
		CHECK(std::adjacent_find(pts.begin(), pts.end()) == pts.end(), "no duplicate instances across cells");
	}

	// 3) timing
	{
		auto t0 = std::chrono::high_resolution_clock::now();
		size_t n = 0;
		for (int cz = 0; cz < 16; cz++)
			for (int cx = 0; cx < 16; cx++) { CellGenerator g(scene); n += g.generate(cx, cz).per_layer[2].size(); }
		auto t1 = std::chrono::high_resolution_clock::now();
		double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
		printf("      256 cells (32x32 m each), %zu grass instances: %.1f ms total, %.2f ms/cell, single thread\n", n, ms, ms / 256);
	}
	// 4) volumes: polygon region with falloff, plus a hole
	{
		std::vector<std::pair<float, float>> circle, hole;
		for (int i = 0; i < 48; i++) {
			float a = i * 6.2831853f / 48;
			circle.push_back({ 200.f + 100.f * std::cos(a), 200.f + 100.f * std::sin(a) });
			hole.push_back({ 200.f + 20.f * std::cos(a), 200.f + 20.f * std::sin(a) });
		}
		Scene vs = scene;
		vs.region = build_mask(circle, 20.f);
		vs.holes.push_back(build_mask(hole, 0.f));
		int outside = 0, inhole = 0, total = 0, edge = 0, core = 0;
		size_t cells_with_work = 0;
		for (int cz = 0; cz < 16; cz++)
			for (int cx = 0; cx < 16; cx++) {
				CellGenerator g(vs);
				CellResult r = g.generate(cx, cz);
				size_t n = 0;
				for (auto &lay : r.per_layer) for (auto &in : lay) {
					n++; total++;
					float dx = in.gx - 200.f, dz = in.gz - 200.f, d = std::sqrt(dx * dx + dz * dz);
					if (d > 100.5f) outside++;
					if (d < 19.5f) inhole++;
					if (d > 85.f && d <= 100.f) edge++;
					if (d > 25.f && d < 70.f) core++;
				}
				if (n) cells_with_work++;
			}
		CHECK(total > 0 && outside == 0, "volume: nothing placed outside the polygon");
		CHECK(inhole == 0, "negative volume: nothing placed inside the hole");
		double dens_edge = edge / (3.14159 * (100.0 * 100.0 - 85.0 * 85.0));
		double dens_core = core / (3.14159 * (70.0 * 70.0 - 25.0 * 25.0));
		printf("      density near edge %.3f vs core %.3f per m2 (falloff thins the edge)\n", dens_edge, dens_core);
		CHECK(dens_edge < dens_core * 0.8, "edge falloff reduces density near the border");
		printf("      cells with work: %zu of 256 (rest skipped)\n", cells_with_work);
	}
	// B6: write record (what the scatter wrote, hand-painted detection, leftovers, sidecar text format)
	{
		WriteRecord r;
		CellKey a; a.mid = 3; a.rx = 0; a.rz = 1; a.kx = 2; a.kz = 5;
		CellKey b = a; b.kx = 3;
		CellKey c = a; c.mid = 4;
		r.set(a, 120); r.set(b, 40); r.set(c, 7);
		CHECK(r.classify(a, 0) == CellState::Empty, "record: empty cell is never at risk");
		CHECK(r.classify(a, 120) == CellState::Ours, "record: same count as written = ours");
		CHECK(r.classify(a, 121) == CellState::Foreign, "record: one hand-painted extra instance = foreign");
		CHECK(r.classify(a, 5) == CellState::Foreign, "record: fewer instances than written (erased by hand) = foreign");
		CellKey unknown = a; unknown.kz = 9;
		CHECK(r.classify(unknown, 10) == CellState::Foreign, "record: instances with no record entry (older build / hand-painted) = foreign");
		r.set(b, 0);
		CHECK(r.get(b) == -1 && r.cells.size() == 2, "record: count 0 removes the entry");
		r.set(b, 40);

		// round trip through the sidecar text
		std::string txt = r.serialize();
		WriteRecord r2;
		CHECK(WriteRecord::parse(txt, r2) && r2.cells == r.cells, "record: sidecar text round-trips");
		WriteRecord bad;
		CHECK(!WriteRecord::parse("garbage\n1 2 3\n", bad) && bad.cells.empty(), "record: wrong header is rejected");
		CHECK(!WriteRecord::parse("TERRAIN3D_SCATTER_RECORD 1\n1 2 3 4 5 6\n1 2 x\n", bad) && bad.cells.empty(), "record: a malformed line rejects the whole file");
		CHECK(!WriteRecord::parse("TERRAIN3D_SCATTER_RECORD 1\n1 2 3 4 5 0\n", bad), "record: zero count is rejected");
		CHECK(!WriteRecord::parse("TERRAIN3D_SCATTER_RECORD 2\n", bad), "record: unknown version is rejected");
		CHECK(WriteRecord::parse("TERRAIN3D_SCATTER_RECORD 1\r\n3 0 1 2 5 120\r\n", bad) && bad.get(a) == 120, "record: Windows line endings are accepted");

		// leftovers: recorded cells of owned mesh ids that no volume covers any more
		// region (0,1) with 8 cells per region: cell (kx=2,kz=5) -> global cx=2, cz=13; (kx=3,kz=5) -> (3,13)
		std::set<int> owned = { 3 };
		auto covered = [](int cx, int cz) { return cx == 3 && cz == 13; };
		std::vector<CellKey> o = r.orphans(owned, 8, covered);
		CHECK(o.size() == 1 && o[0] == a, "record: leftover = recorded, owned, not covered (and only that)");
		auto all = [](int, int) { return true; };
		CHECK(r.orphans(owned, 8, all).empty(), "record: nothing is a leftover when everything is covered");
		r.erase_mesh(3);
		CHECK(r.cells.size() == 1 && r.get(c) == 7, "record: erase_mesh removes one mesh id only");
	}

	// B5a: overlap offset (ScatterAvoidRule.distance): gap, zero, and negative (allowed overlap), exact and raster paths
	{
		auto run = [&](float offset, bool raster, float &min_ratio, size_t &n_small, size_t &n_big) {
			Scene s2;
			s2.terrain = &tv;
			LayerParams big; big.name = "big"; big.seed = 77; big.density = 0.01f; big.footprint = 2.f; big.scale_min = 1.f; big.scale_max = 1.f; big.mesh_ids = { 0 };
			LayerParams small; small.name = "small"; small.seed = 78; small.density = 2.f; small.footprint = 0.1f; small.scale_min = 1.f; small.scale_max = 1.f; small.mesh_ids = { 1 };
			small.use_raster = raster; small.raster_res = 0.1f;
			small.avoid = { { 0, offset } };
			s2.layers = { big, small };
			std::vector<Instance> B, S;
			for (int cz = 0; cz < 8; cz++) for (int cx = 0; cx < 8; cx++) {
				CellGenerator g(s2);
				CellResult r = g.generate(cx, cz);
				B.insert(B.end(), r.per_layer[0].begin(), r.per_layer[0].end());
				S.insert(S.end(), r.per_layer[1].begin(), r.per_layer[1].end());
			}
			n_big = B.size(); n_small = S.size();
			min_ratio = 1e9f; // smallest (distance to rock centre) / (rock radius)
			for (auto &sm : S) for (auto &bg : B) {
				float d = std::sqrt((sm.gx - bg.gx) * (sm.gx - bg.gx) + (sm.gz - bg.gz) * (sm.gz - bg.gz));
				min_ratio = std::min(min_ratio, d / bg.r);
			}
		};
		float r0, rpos, rneg, rhuge; size_t s0, spos, sneg, shuge, nb;
		run(0.f, false, r0, s0, nb);
		run(1.0f, false, rpos, spos, nb);
		run(-1.0f, false, rneg, sneg, nb);
		run(-50.f, false, rhuge, shuge, nb);
		printf("      small instances: offset 0 -> %zu, +1 m -> %zu, -1 m -> %zu, -50 m -> %zu (rocks: %zu)\n", s0, spos, sneg, shuge, nb);
		CHECK(nb > 3, "offset test: the scene has rocks");
		CHECK(r0 >= (2.f + 0.1f) / 2.f - 0.01f, "offset 0: nothing inside the rock footprint");
		CHECK(rpos >= (2.f + 1.0f + 0.1f) / 2.f - 0.01f && spos < s0, "offset +1 m: a wider gap is kept (fewer instances)");
		CHECK(rneg < r0 && rneg >= (2.f - 1.0f + 0.1f) / 2.f - 0.01f && sneg > s0, "offset -1 m: instances may overlap the rock edge by up to 1 m, not further");
		CHECK(shuge >= sneg && rhuge < rneg, "offset far below zero: rule effectively off, no crash, no negative radius");
		float rr0, rrp, rrn; size_t t0n, t1n, t2n;
		run(0.f, true, rr0, t0n, nb);
		run(1.0f, true, rrp, t1n, nb);
		run(-1.0f, true, rrn, t2n, nb);
		CHECK(rr0 >= 1.0f && rrp > rr0 && rrn < rr0 && t1n < t0n && t2n > t0n, "offset also works in raster mode (gap, none, overlap)");
		float rrh; size_t t3n;
		run(-50.f, true, rrh, t3n, nb);
		CHECK(t3n >= t2n, "raster mode: offset far below zero is safe");
	}

	printf(fails ? "\n%d FAILED\n" : "\nALL PASSED\n", fails);
	return fails;
}
