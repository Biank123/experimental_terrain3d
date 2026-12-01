#pragma once

#include <vector>

#include "terrain_area.h"
#include "terrain_collider.h"
#include "terrain_path.h"

using namespace godot;

// The nodes' old names. Only here so scenes saved with them load and work as before; the inspector and the toolbar offer to
// convert them (undoable). Do not use them in new scenes.
namespace legacy_nodes {
inline constexpr const char *group = "terrain3d_scatter_old_names"; // every old node in the tree (not saved)
const char *new_name(const Object *p_node); // the class it is called now; null when it isn't one of these
// Replaces them by nodes of the new class with the same settings, children and name, as one undo step. Returns how many.
int convert(const std::vector<Node *> &p_nodes);
void convert_later(Node *p_node); // not from inside the node's own inspector
PackedStringArray with_warning(const Object *p_node, PackedStringArray p_warnings);
} // namespace legacy_nodes

#define LEGACY_NODE(OLD, NEW)                                                                                     \
	class OLD : public NEW {                                                                                      \
		GDCLASS(OLD, NEW);                                                                                        \
                                                                                                                  \
	protected:                                                                                                    \
		static void _bind_methods();                                                                              \
		void _notification(int p_what) {                                                                          \
			if (p_what == NOTIFICATION_ENTER_TREE) add_to_group(legacy_nodes::group);                             \
		}                                                                                                         \
                                                                                                                  \
	public:                                                                                                       \
		PackedStringArray _get_configuration_warnings() const override {                                          \
			return legacy_nodes::with_warning(this, NEW::_get_configuration_warnings());                          \
		}                                                                                                         \
		void convert_node() { legacy_nodes::convert_later(this); }                                                \
		Callable get_btn_convert() const { return Callable(const_cast<OLD *>(this), "convert_node"); }            \
	};

LEGACY_NODE(ScatterVolume, TerrainArea)
LEGACY_NODE(ScatterPath, TerrainPath)
LEGACY_NODE(ScatterCollider, TerrainCollider)
#undef LEGACY_NODE
