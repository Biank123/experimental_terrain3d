#include "legacy_nodes.h"

#include <godot_cpp/classes/editor_undo_redo_manager.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "scatter_editor_plugin.h"

namespace legacy_nodes {
const char *new_name(const Object *p_node) {
	if (Object::cast_to<ScatterVolume>(p_node)) return "TerrainArea";
	if (Object::cast_to<ScatterPath>(p_node)) return "TerrainPath";
	if (Object::cast_to<ScatterCollider>(p_node)) return "TerrainCollider";
	return nullptr;
}

static Node *make_new(const Node *p_old) {
	if (Object::cast_to<ScatterVolume>(p_old)) return memnew(TerrainArea);
	if (Object::cast_to<ScatterPath>(p_old)) return memnew(TerrainPath);
	if (Object::cast_to<ScatterCollider>(p_old)) return memnew(TerrainCollider);
	return nullptr;
}

PackedStringArray with_warning(const Object *p_node, PackedStringArray p_warnings) {
	p_warnings.push_back(String(p_node->get_class()) + " is now called " + new_name(p_node) + ". This node keeps working; convert it with the button in its inspector, or all of them with Convert old nodes in the Scatter toolbar (undoable).");
	return p_warnings;
}

int convert(const std::vector<Node *> &p_nodes) {
	ScatterEditorPlugin *plugin = ScatterEditorPlugin::get_singleton();
	EditorUndoRedoManager *ur = plugin ? plugin->get_undo_redo_manager() : nullptr;
	if (!ur || p_nodes.empty()) return 0;
	int done = 0;
	ur->create_action(p_nodes.size() > 1 ? String("Convert old nodes") : String("Convert ") + p_nodes[0]->get_class(), UndoRedo::MERGE_DISABLE, p_nodes[0]);
	for (Node *old : p_nodes) {
		if (!old->is_inside_tree() || !old->get_parent()) continue;
		Node *now = make_new(old);
		if (!now) continue;
		const TypedArray<Dictionary> props = old->get_property_list();
		for (int i = 0; i < props.size(); i++) {
			const Dictionary d = props[i];
			const int64_t usage = d["usage"];
			const StringName name = d["name"];
			if (!(usage & PROPERTY_USAGE_STORAGE) || name == StringName("owner") || name == StringName("scene_file_path")) continue;
			now->set(name, old->get(name)); // script too, so a scripted node keeps its script
		}
		const TypedArray<StringName> groups = old->get_groups();
		for (int i = 0; i < groups.size(); i++)
			if (!String(groups[i]).begins_with("_") && String(groups[i]) != group) now->add_to_group(groups[i], true);
		const StringName name = old->get_name();
		ur->add_do_method(old, "replace_by", now, false);
		ur->add_do_method(now, "set_name", name);
		ur->add_do_reference(now);
		ur->add_undo_method(now, "replace_by", old, false);
		ur->add_undo_method(old, "set_name", name);
		ur->add_undo_reference(old);
		done++;
	}
	ur->commit_action();
	return done;
}

static void convert_id(int64_t p_id) {
	if (Node *n = Object::cast_to<Node>(UtilityFunctions::instance_from_id(p_id))) convert({ n });
}
void convert_later(Node *p_node) { callable_mp_static(&convert_id).call_deferred((int64_t)p_node->get_instance_id()); }
} // namespace legacy_nodes

#define LEGACY_BIND(OLD, NEW)                                                       \
	void OLD::_bind_methods() {                                                     \
		ClassDB::bind_method(D_METHOD("convert_node"), &OLD::convert_node);         \
		ClassDB::bind_method(D_METHOD("get_btn_convert"), &OLD::get_btn_convert);   \
		ADD_PROPERTY(PropertyInfo(Variant::CALLABLE, "convert_now", PROPERTY_HINT_TOOL_BUTTON, "Convert to " NEW ",Reload", PROPERTY_USAGE_EDITOR), "", "get_btn_convert"); \
	}
LEGACY_BIND(ScatterVolume, "TerrainArea")
LEGACY_BIND(ScatterPath, "TerrainPath")
LEGACY_BIND(ScatterCollider, "TerrainCollider")
