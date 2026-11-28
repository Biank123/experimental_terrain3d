#include "scatter_status.h"

#include <set>

#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/h_box_container.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/theme.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "scatter_editor_plugin.h"
#include "scatter_inspector.h"
#include "scatter_resources.h"
#include "scatter_volume.h"
#include "terrain_scatter.h"

using namespace godot;

static const Color BUSY_COLOR(1.f, 0.55f, 0.1f);

// ------------------------------------------------------------------ warnings
PackedStringArray scatter_collect_warnings(TerrainScatter *p_scatter) {
	PackedStringArray out;
	if (!p_scatter || !p_scatter->is_inside_tree()) return out;
	auto add = [&](const String &p_text) {
		if (!out.has(p_text)) out.push_back(p_text);
	};
	const PackedStringArray own = p_scatter->_get_configuration_warnings();
	for (int i = 0; i < own.size(); i++) add(own[i]);

	Object *assets = scatter_find_terrain_assets();
	std::set<uint64_t> seen_layers;
	auto add_profile = [&](const Ref<ScatterProfile> &p_profile) {
		if (p_profile.is_null()) return;
		Array ls = p_profile->get_layers();
		for (int i = 0; i < ls.size(); i++) {
			Ref<ScatterLayer> l = ls[i];
			if (l.is_null() || !l->get_enabled() || !seen_layers.insert(l->get_instance_id()).second) continue;
			for (const ScatterWarning &w : scatter_layer_warnings(l.ptr(), assets)) {
				if (w.key.is_empty() && p_profile->has_isolated()) continue; // "hidden by Isolate": already said once by the node
				add(String("Layer '") + l->get_layer_name() + "': " + w.text);
			}
		}
	};
	add_profile(p_scatter->get_profile());
	TypedArray<Node> vols = p_scatter->find_children("*", "ScatterVolume", true, false);
	for (int i = 0; i < vols.size(); i++) {
		ScatterVolume *v = Object::cast_to<ScatterVolume>((Object *)vols[i]);
		if (!v) continue;
		const PackedStringArray vw = v->_get_configuration_warnings();
		for (int k = 0; k < vw.size(); k++) add(String("Volume '") + String(v->get_name()) + "': " + vw[k]);
		add_profile(v->get_profile());
	}
	return out;
}

// ------------------------------------------------------------------ gizmo
bool ScatterGizmoPlugin::_has_gizmo(Node3D *p_node) const {
	return Object::cast_to<TerrainScatter>(p_node) != nullptr;
}

void ScatterGizmoPlugin::_redraw(const Ref<EditorNode3DGizmo> &p_gizmo) {
	p_gizmo->clear();
	if (!material_ready) {
		EditorInterface *ei = EditorInterface::get_singleton();
		Ref<Theme> th = ei ? ei->get_editor_theme() : Ref<Theme>();
		Ref<Texture2D> icon;
		for (const char *name : { "MultiMeshInstance3D", "Node3D" }) {
			if (th.is_valid() && th->has_icon(name, "EditorIcons")) {
				icon = th->get_icon(name, "EditorIcons");
				break;
			}
		}
		if (icon.is_null()) return;
		create_icon_material("scatter_icon", icon);
		material_ready = true;
	}
	TerrainScatter *ts = Object::cast_to<TerrainScatter>(p_gizmo->get_node_3d());
	const bool busy = ts && ts->is_busy();
	p_gizmo->add_unscaled_billboard(get_material("scatter_icon", p_gizmo), 0.05f, busy ? BUSY_COLOR : Color(1, 1, 1));
}

// ------------------------------------------------------------------ inspector status panel
ScatterStatusPanel::ScatterStatusPanel() {
	HBoxContainer *row = memnew(HBoxContainer);
	Label *title = memnew(Label);
	title->set_text("Status:");
	row->add_child(title);
	status = memnew(Label);
	status->set_h_size_flags(Control::SIZE_EXPAND_FILL);
	status->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
	status->set_custom_minimum_size(Vector2(50, 0));
	row->add_child(status);
	cancel = memnew(Button);
	cancel->set_text("Cancel");
	cancel->set_tooltip_text("Stop the running scatter. Cells already written stay as they are.");
	cancel->connect("pressed", callable_mp(this, &ScatterStatusPanel::on_cancel));
	cancel->hide();
	row->add_child(cancel);
	add_child(row);
	progress = memnew(ProgressBar);
	progress->set_min(0.0);
	progress->set_max(1.0);
	progress->set_show_percentage(false);
	progress->set_custom_minimum_size(Vector2(0, 6));
	progress->hide();
	add_child(progress);
	warnings = memnew(Label);
	warnings->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
	warnings->set_custom_minimum_size(Vector2(50, 0));
	warnings->add_theme_color_override("font_color", Color(1.f, 0.68f, 0.3f));
	warnings->hide();
	add_child(warnings);
}

void ScatterStatusPanel::setup(TerrainScatter *p_scatter) {
	scatter_id = p_scatter ? p_scatter->get_instance_id() : 0;
	refresh(true);
}

void ScatterStatusPanel::refresh(bool p_warnings) {
	TerrainScatter *ts = scatter_id ? Object::cast_to<TerrainScatter>(UtilityFunctions::instance_from_id((int64_t)scatter_id)) : nullptr;
	ScatterEditorPlugin *pl = ScatterEditorPlugin::get_singleton();
	if (!ts) {
		status->set_text("-");
		return;
	}
	const String s = pl ? pl->status_for(ts) : String(ts->is_busy() ? "Scattering..." : "Idle");
	if (status->get_text() != s) status->set_text(s);
	const bool busy = ts->is_busy();
	status->add_theme_color_override("font_color", busy ? BUSY_COLOR : Color(0.85f, 0.85f, 0.85f));
	progress->set_visible(busy);
	cancel->set_visible(busy);
	if (busy) {
		const int64_t total = ts->get_progress_total_cells();
		progress->set_value(total > 0 ? (double)ts->get_progress_done_cells() / (double)total : 0.0);
	}
	if (p_warnings) {
		const PackedStringArray w = scatter_collect_warnings(ts);
		String text;
		for (int i = 0; i < w.size(); i++) text += (i ? "\n" : "") + String("Warning: ") + w[i];
		if (warnings->get_text() != text) warnings->set_text(text);
		warnings->set_visible(!text.is_empty());
	}
}

void ScatterStatusPanel::on_cancel() {
	TerrainScatter *ts = scatter_id ? Object::cast_to<TerrainScatter>(UtilityFunctions::instance_from_id((int64_t)scatter_id)) : nullptr;
	if (ts) ts->cancel_run();
	refresh(false);
}

void ScatterStatusPanel::_notification(int p_what) {
	if (p_what == NOTIFICATION_READY) set_process(true);
	if (p_what == NOTIFICATION_PROCESS) {
		const float dt = (float)get_process_delta_time();
		timer -= dt;
		warn_timer -= dt;
		if (timer > 0.f) return;
		timer = 0.1f; // smooth progress bar
		const bool w = warn_timer <= 0.f;
		if (w) warn_timer = 0.5f; // warnings walk all layers: a little slower
		refresh(w);
	}
}
