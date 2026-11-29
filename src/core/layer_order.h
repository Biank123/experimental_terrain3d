#pragma once

// B5c: engine-independent helpers for the layer list and the presets (tested by tests/core_test.cpp).

#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <vector>

namespace sc {

// Placement order of layers: indices sorted by priority, highest first; equal priority keeps list order. This is the
// order the scatter places layers in (stable sort, see TerrainScatter::build_layers).
inline std::vector<int> placement_order(const std::vector<int> &p_priorities) {
	std::vector<int> idx(p_priorities.size());
	for (size_t i = 0; i < idx.size(); i++) idx[i] = (int)i;
	std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) { return p_priorities[a] > p_priorities[b]; });
	return idx;
}

// Priorities for a list shown top to bottom in placement order: the top row is placed first. Steps of 10 leave room
// for someone who still wants to type a priority in between.
inline std::vector<int> priorities_for_rows(int p_count) {
	std::vector<int> out((size_t)std::max(0, p_count));
	for (int i = 0; i < p_count; i++) out[i] = (p_count - i) * 10;
	return out;
}

// Moves the element at p_from so that it ends up at index p_to (indices of the list before the move, p_to may be
// size() to move to the end). Returns false and leaves the list alone for out-of-range input.
template <typename T>
inline bool move_item(std::vector<T> &r_list, int p_from, int p_to) {
	const int n = (int)r_list.size();
	if (p_from < 0 || p_from >= n || p_to < 0 || p_to > n) return false;
	T item = r_list[p_from];
	r_list.erase(r_list.begin() + p_from);
	if (p_to > p_from) p_to--;
	r_list.insert(r_list.begin() + p_to, item);
	return true;
}

// "Grass" -> "Grass 2" -> "Grass 3": the first name not in p_taken.
inline std::string unique_name(const std::string &p_base, const std::set<std::string> &p_taken) {
	if (!p_taken.count(p_base)) return p_base;
	for (int i = 2;; i++) {
		const std::string n = p_base + " " + std::to_string(i);
		if (!p_taken.count(n)) return n;
	}
}

inline std::string to_lower(std::string p_s) {
	for (char &c : p_s) c = (char)std::tolower((unsigned char)c);
	return p_s;
}

// Presets guess which terrain meshes fit each layer from the mesh names: a mesh goes to the first layer (in the given
// order) that has a keyword contained in the mesh name, ignoring case. A mesh is given to one layer only, so two
// layers never own the same mesh. Returns the mesh ids per layer (in asset order).
inline std::vector<std::vector<int>> match_meshes(const std::vector<std::string> &p_mesh_names, const std::vector<std::vector<std::string>> &p_keywords) {
	std::vector<std::vector<int>> out(p_keywords.size());
	std::vector<bool> used(p_mesh_names.size(), false);
	for (size_t l = 0; l < p_keywords.size(); l++) {
		for (size_t m = 0; m < p_mesh_names.size(); m++) {
			if (used[m]) continue;
			const std::string name = to_lower(p_mesh_names[m]);
			for (const std::string &k : p_keywords[l]) {
				if (!k.empty() && name.find(to_lower(k)) != std::string::npos) {
					out[l].push_back((int)m);
					used[m] = true;
					break;
				}
			}
		}
	}
	return out;
}

// B1: the starter profile wants something visible right away. Layers that no mesh name matched get the next mesh not
// used by any layer yet, in asset order (one each). Layers that matched keep their meshes; with too few meshes the
// last layers stay empty. p_available[id] false = an empty asset slot (never given out).
inline void fill_unmatched(std::vector<std::vector<int>> &r_layers, const std::vector<bool> &p_available) {
	const int p_mesh_count = (int)p_available.size();
	std::vector<bool> used(p_available.size(), false);
	for (int i = 0; i < p_mesh_count; i++) used[(size_t)i] = !p_available[(size_t)i];
	for (const std::vector<int> &l : r_layers)
		for (int id : l)
			if (id >= 0 && id < p_mesh_count) used[(size_t)id] = true;
	int next = 0;
	for (std::vector<int> &l : r_layers) {
		if (!l.empty()) continue;
		while (next < p_mesh_count && used[(size_t)next]) next++;
		if (next >= p_mesh_count) break;
		l.push_back(next);
		used[(size_t)next] = true;
	}
}

} // namespace sc
