// D8: engine-free rules for turning one source scene into mesh variants. Plain C++17, unit-tested in tests/core_test.cpp.
//   - every direct child of the source scene's root that contains a mesh is one variant;
//   - children whose name starts with '_' are helpers and skipped;
//   - inside a variant, MeshInstance3D nodes named "...LOD<digit>" are its LOD levels (Terrain3D's own "*LOD?" rule).
// The importer (scatter_variants.cpp) does the Godot work; it asks these functions what to do.
#pragma once

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace sc {

inline bool variant_is_helper(const std::string &p_name) {
	return !p_name.empty() && p_name[0] == '_';
}

// LOD index of a mesh node name ("Pine_LOD2" -> 2), or -1 when the name has no LOD suffix. Same pattern Terrain3D uses
// ("*LOD?"), but only a digit counts.
inline int variant_lod_index(const std::string &p_name) {
	const size_t n = p_name.size();
	if (n < 4) return -1;
	if (p_name.compare(n - 4, 3, "LOD") != 0) return -1;
	const char c = p_name[n - 1];
	return (c >= '0' && c <= '9') ? c - '0' : -1;
}

// A file name for a variant's scene: letters, digits, '-', '_' and '.' are kept, everything else becomes '_'.
inline std::string variant_file_name(const std::string &p_name) {
	std::string s;
	for (unsigned char c : p_name) {
		const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c >= 0x80;
		s.push_back(ok ? (char)c : '_');
	}
	while (!s.empty() && (s.back() == '.' || s.back() == ' ')) s.pop_back();
	if (s.empty() || s == "_") s = "variant";
	return s;
}

// File names for a list of child names, made unique ("a b" and "a_b" would both become "a_b": the second is "a_b_2").
inline std::vector<std::string> variant_file_names(const std::vector<std::string> &p_names) {
	std::vector<std::string> out;
	std::set<std::string> used;
	for (const std::string &n : p_names) {
		const std::string base = variant_file_name(n);
		std::string f = base;
		for (int k = 2; used.count(f); k++) f = base + "_" + std::to_string(k);
		used.insert(f);
		out.push_back(f);
	}
	return out;
}

struct VariantSyncPlan {
	std::vector<std::pair<std::string, int>> update; // file name -> existing mesh id (rebuilt in place, same id)
	std::vector<std::string> add; // file names that need a new mesh id
	std::vector<int> missing; // mesh ids of earlier variants whose child is gone (in id order)
	std::vector<std::string> order; // all current file names, in source order (the layer's new variant order)
};

// p_files: the variants found now (file names, source order). p_existing: file name -> mesh id of the Terrain3D mesh
// assets that already use a scene from this source's variant folder.
inline VariantSyncPlan plan_variant_sync(const std::vector<std::string> &p_files, const std::map<std::string, int> &p_existing) {
	VariantSyncPlan p;
	std::set<std::string> now(p_files.begin(), p_files.end());
	for (const std::string &f : p_files) {
		p.order.push_back(f);
		auto it = p_existing.find(f);
		if (it != p_existing.end()) p.update.push_back({ f, it->second });
		else p.add.push_back(f);
	}
	for (const auto &kv : p_existing)
		if (!now.count(kv.first)) p.missing.push_back(kv.second);
	std::sort(p.missing.begin(), p.missing.end());
	return p;
}

// D8 variant_weights: which of p_count variants a uniform p_u in [0,1) picks. Weights below 0 count as 0; missing
// weights (fewer than p_count) count as 1. Empty weights, or all zero, = uniform, identical to the old pick.
inline int pick_weighted(const std::vector<float> &p_weights, int p_count, float p_u) {
	if (p_count <= 0) return 0;
	float total = 0.f;
	if (!p_weights.empty()) {
		for (int i = 0; i < p_count; i++) total += i < (int)p_weights.size() ? std::max(0.f, p_weights[i]) : 1.f;
	}
	if (total <= 0.f) return (int)(p_u * p_count) % p_count;
	float x = p_u * total;
	for (int i = 0; i < p_count; i++) {
		x -= i < (int)p_weights.size() ? std::max(0.f, p_weights[i]) : 1.f;
		if (x < 0.f) return i;
	}
	for (int i = p_count - 1; i >= 0; i--) // rounding at the very end: last variant with a weight
		if (i >= (int)p_weights.size() || p_weights[i] > 0.f) return i;
	return 0;
}

} // namespace sc
