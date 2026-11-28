#pragma once
// B6: engine-independent bookkeeping of what the scatter wrote into the terrain.
// A "cell" here is one Terrain3D instancer cell (32x32 px) of ONE mesh id inside ONE region.
// The record remembers how many instances the scatter put into each such cell. Comparing that with what the terrain
// holds now tells us whether a cell is still the scatter's own output (safe to rewrite) or has been changed or filled
// by hand (hand-painted instances: must not be overwritten without asking).
// Plain C++, no Godot types, so it is covered by tests/core_test.cpp.

#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace sc {

struct CellKey {
	int mid = 0; // Terrain3D mesh asset id
	int rx = 0, rz = 0; // region location
	int kx = 0, kz = 0; // cell inside the region (0 .. region_size/32 - 1)
	bool operator<(const CellKey &o) const {
		if (mid != o.mid) return mid < o.mid;
		if (rx != o.rx) return rx < o.rx;
		if (rz != o.rz) return rz < o.rz;
		if (kx != o.kx) return kx < o.kx;
		return kz < o.kz;
	}
	bool operator==(const CellKey &o) const { return mid == o.mid && rx == o.rx && rz == o.rz && kx == o.kx && kz == o.kz; }
};

enum class CellState {
	Empty, // nothing in the terrain: nothing to lose
	Ours, // instance count equals what the scatter wrote: safe to rewrite or clear
	Foreign, // instances exist that the record does not explain (hand-painted, edited, or no record yet)
};

class WriteRecord {
public:
	std::map<CellKey, int> cells; // key -> instances written (always > 0)

	void set(const CellKey &p_key, int p_count) {
		if (p_count <= 0) cells.erase(p_key);
		else cells[p_key] = p_count;
	}
	// -1 when the key is not recorded
	int get(const CellKey &p_key) const {
		auto it = cells.find(p_key);
		return it == cells.end() ? -1 : it->second;
	}
	void erase_mesh(int p_mid) {
		for (auto it = cells.begin(); it != cells.end();) {
			if (it->first.mid == p_mid) it = cells.erase(it);
			else ++it;
		}
	}
	CellState classify(const CellKey &p_key, int p_actual_count) const {
		if (p_actual_count <= 0) return CellState::Empty;
		auto it = cells.find(p_key);
		if (it != cells.end() && it->second == p_actual_count) return CellState::Ours;
		return CellState::Foreign;
	}

	// Recorded cells of the given mesh ids that are not covered any more (e.g. their volume was deleted).
	// Cell coordinates are global: cx = rx * cells_per_region + kx.
	std::vector<CellKey> orphans(const std::set<int> &p_owned, int p_cells_per_region, const std::function<bool(int, int)> &p_covered) const {
		std::vector<CellKey> out;
		for (const auto &kv : cells) {
			const CellKey &k = kv.first;
			if (!p_owned.count(k.mid)) continue;
			if (!p_covered(k.rx * p_cells_per_region + k.kx, k.rz * p_cells_per_region + k.kz)) out.push_back(k);
		}
		return out;
	}

	// Plain text, one line per cell: "mid rx rz kx kz count". Sorted, so it diffs well in version control.
	std::string serialize() const {
		std::ostringstream o;
		o << "TERRAIN3D_SCATTER_RECORD 1\n";
		for (const auto &kv : cells) {
			const CellKey &k = kv.first;
			o << k.mid << ' ' << k.rx << ' ' << k.rz << ' ' << k.kx << ' ' << k.kz << ' ' << kv.second << '\n';
		}
		return o.str();
	}
	// False (and an empty record) when the header is wrong or any line is malformed.
	static bool parse(const std::string &p_text, WriteRecord &r_out) {
		r_out.cells.clear();
		std::istringstream in(p_text);
		std::string header;
		if (!std::getline(in, header)) return false;
		while (!header.empty() && (header.back() == '\r' || header.back() == ' ')) header.pop_back();
		if (header != "TERRAIN3D_SCATTER_RECORD 1") return false;
		std::string line;
		while (std::getline(in, line)) {
			if (line.empty() || line == "\r") continue;
			std::istringstream ls(line);
			CellKey k;
			int count = 0;
			std::string extra;
			if (!(ls >> k.mid >> k.rx >> k.rz >> k.kx >> k.kz >> count) || (ls >> extra) || count <= 0) {
				r_out.cells.clear();
				return false;
			}
			r_out.cells[k] = count;
		}
		return true;
	}
};

} // namespace sc
