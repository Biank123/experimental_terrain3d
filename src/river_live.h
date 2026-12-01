#pragma once

#include <cstdint>

namespace godot {
class Node;
}
class TerrainPath;

// Live interaction in a running game: the water meshes of all rivers in the tree react to the nodes in their live_group.
// One small wave grid near the player (core/river_live.h), stepped on a worker thread; the water shader reads it.
namespace river_live {
void add(TerrainPath *p_path); // entered the tree (game only)
void remove(TerrainPath *p_path); // leaves it
void changed(TerrainPath *p_path); // its water mesh or settings changed
void tick(TerrainPath *p_path, double p_delta); // every frame, from every river; only the first one in a frame does something
} // namespace river_live
