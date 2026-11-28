#include "scatter_editor_plugin.h"

#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/v_separator.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "scatter_volume.h"
#include "terrain_scatter.h"

using namespace godot;

// 1234567 -> "1,234,567"
static String with_commas(int64_t p_value) {
	String digits = String::num_int64(p_value < 0 ? -p_value : p_value);
	String out;
	const int n = digits.length();
	for (int i = 0; i < n; i++) {
		if (i > 0 && (n - i) % 3 == 0) out += ",";
		out += digits.substr(i, 1);
	}
	return (p_value < 0 ? String("-") : String()) + out;
}

void ScatterEditorPlugin::_bind_methods() {}

TerrainScatter *ScatterEditorPlugin::get_target() const {
	if (target_id == 0) return nullptr;
	Object *o = UtilityFunctions::instance_from_id((int64_t)target_id); // null if the node was freed
	return Object::cast_to<TerrainScatter>(o);
}

void ScatterEditorPlugin::_enter_tree() {
	singleton = this;

	toolbar = memnew(HBoxContainer);
	Label *title = memnew(Label);
	title->set_text("Scatter");
	toolbar->add_child(title);

	pause_button = memnew(Button);
	pause_button->set_text("Pause updates");
	pause_button->set_toggle_mode(true);
	pause_button->set_tooltip_text("Hold all automatic re-scattering. Edits are remembered and applied once when you turn this off.");
	pause_button->connect("toggled", callable_mp(this, &ScatterEditorPlugin::on_pause_toggled));
	toolbar->add_child(pause_button);

	scatter_button = memnew(Button);
	scatter_button->set_text("Scatter all");
	scatter_button->set_tooltip_text("Scatter everything under the volumes now, at full density.");
	scatter_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_scatter_pressed));
	toolbar->add_child(scatter_button);

	toolbar->add_child(memnew(VSeparator));
	progress_bar = memnew(ProgressBar);
	progress_bar->set_min(0.0);
	progress_bar->set_max(1.0);
	progress_bar->set_show_percentage(false);
	progress_bar->set_custom_minimum_size(Vector2(120, 0));
	progress_bar->set_v_size_flags(Control::SIZE_SHRINK_CENTER);
	progress_bar->hide();
	toolbar->add_child(progress_bar);

	cancel_button = memnew(Button);
	cancel_button->set_text("Cancel");
	cancel_button->set_tooltip_text("Stop the running scatter. Cells already written stay as they are.");
	cancel_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_cancel_pressed));
	cancel_button->hide();
	toolbar->add_child(cancel_button);

	status_label = memnew(Label);
	toolbar->add_child(status_label);

	overwrite_dialog = memnew(ConfirmationDialog);
	overwrite_dialog->set_title("Overwrite hand-painted instances?");
	overwrite_dialog->set_ok_button_text("Overwrite");
	overwrite_dialog->connect("confirmed", callable_mp(this, &ScatterEditorPlugin::on_overwrite_confirmed));
	if (EditorInterface *ei = EditorInterface::get_singleton()) {
		if (Control *base = ei->get_base_control()) base->add_child(overwrite_dialog);
	}

	toolbar->hide(); // shown by _make_visible when a TerrainScatter or ScatterVolume is selected
	add_control_to_container(CONTAINER_SPATIAL_EDITOR_MENU, toolbar);
	set_process(true);
}

void ScatterEditorPlugin::_exit_tree() {
	set_process(false);
	if (toolbar) {
		remove_control_from_container(CONTAINER_SPATIAL_EDITOR_MENU, toolbar);
		toolbar->queue_free();
		toolbar = nullptr;
		pause_button = nullptr;
		scatter_button = nullptr;
		progress_bar = nullptr;
		cancel_button = nullptr;
		status_label = nullptr;
	}
	if (overwrite_dialog) {
		overwrite_dialog->queue_free();
		overwrite_dialog = nullptr;
	}
	overwrite_target_id = 0;
	target_id = 0;
	if (singleton == this) singleton = nullptr;
}

bool ScatterEditorPlugin::_handles(Object *p_object) const {
	return Object::cast_to<TerrainScatter>(p_object) || Object::cast_to<ScatterVolume>(p_object);
}

void ScatterEditorPlugin::_edit(Object *p_object) {
	target_id = 0;
	if (TerrainScatter *ts = Object::cast_to<TerrainScatter>(p_object)) {
		target_id = ts->get_instance_id();
	} else if (ScatterVolume *v = Object::cast_to<ScatterVolume>(p_object)) {
		// a volume is controlled by the TerrainScatter that uses it (may be null: the toolbar then says so)
		if (TerrainScatter *ts = v->get_scatter()) target_id = ts->get_instance_id();
	}
	refresh_toolbar(true);
}

void ScatterEditorPlugin::_make_visible(bool p_visible) {
	if (toolbar) toolbar->set_visible(p_visible);
	if (p_visible) refresh_toolbar(true);
}

void ScatterEditorPlugin::on_pause_toggled(bool p_pressed) {
	if (TerrainScatter *t = get_target()) t->set_pause_updates(p_pressed);
	refresh_toolbar(true);
}

void ScatterEditorPlugin::on_scatter_pressed() {
	if (TerrainScatter *t = get_target()) t->scatter_all();
	refresh_toolbar(true);
}

void ScatterEditorPlugin::ask_overwrite(TerrainScatter *p_target, int64_t p_cells, int64_t p_instances) {
	if (!p_target || !overwrite_dialog || !overwrite_dialog->is_inside_tree()) {
		UtilityFunctions::push_warning("TerrainScatter: Scatter all found hand-painted instances in its mesh ids but the confirmation dialog is not available. Nothing was scattered. Use scatter_all_overwriting() to overwrite on purpose.");
		return;
	}
	overwrite_target_id = p_target->get_instance_id();
	overwrite_dialog->set_text(String("Scatter all would overwrite ") + with_commas(p_cells) + " cell(s) holding " + with_commas(p_instances) +
			" instance(s) that this scatter did not write.\n\n"
			"These are probably hand-painted, or the scatter record is missing (this also happens once after updating from an older build).\n"
			"The mesh ids used by the scatter layers are owned by the scatter.\n\n"
			"You can undo the overwrite with Ctrl+Z.");
	overwrite_dialog->popup_centered();
}

void ScatterEditorPlugin::on_overwrite_confirmed() {
	Object *o = overwrite_target_id ? UtilityFunctions::instance_from_id((int64_t)overwrite_target_id) : nullptr;
	overwrite_target_id = 0;
	if (TerrainScatter *t = Object::cast_to<TerrainScatter>(o)) t->scatter_all_overwriting();
	refresh_toolbar(true);
}

void ScatterEditorPlugin::on_cancel_pressed() {
	if (TerrainScatter *t = get_target()) t->cancel_run();
	refresh_toolbar(true);
}

String ScatterEditorPlugin::compute_status() const {
	TerrainScatter *t = get_target();
	if (!t) return "No TerrainScatter found";
	if (t->get_pause_updates()) return "Paused";
	if (t->is_busy()) {
		const int64_t total = t->get_progress_total_cells();
		String s = "Scattering";
		if (total > 0) s += String(" ") + with_commas(t->get_progress_done_cells()) + " / " + with_commas(total) + " cells";
		else s += "...";
		if (t->is_preview_active()) s += " (preview)";
		return s;
	}
	if (t->is_preview_active()) return "Preview shown, full density pending";
	if (t->get_last_skipped_foreign_cells() > 0) {
		return String("Done, ") + with_commas(t->get_last_skipped_foreign_cells()) + " cell(s) skipped: hand-painted instances (Scatter all to overwrite)";
	}
	if (t->get_last_instance_count() > 0) {
		return String("Done: ") + String::num_int64(t->get_last_instance_count()) + " instances in " + String::num(t->get_last_duration_ms(), 0) + " ms";
	}
	return "Idle";
}

void ScatterEditorPlugin::refresh_toolbar(bool p_force) {
	if (!toolbar || !status_label) return;
	TerrainScatter *t = get_target();
	pause_button->set_disabled(!t);
	scatter_button->set_disabled(!t);
	if (t) pause_button->set_pressed_no_signal(t->get_pause_updates()); // keeps the button right when the property is changed in the inspector
	const bool busy = t && t->is_busy();
	if (progress_bar && cancel_button) {
		progress_bar->set_visible(busy);
		cancel_button->set_visible(busy);
		if (busy) {
			const int64_t total = t->get_progress_total_cells();
			progress_bar->set_value(total > 0 ? (double)t->get_progress_done_cells() / (double)total : 0.0);
		}
	}
	String s = compute_status();
	if (p_force || s != last_status) {
		last_status = s;
		status_label->set_text(s);
	}
}

void ScatterEditorPlugin::_process(double p_delta) {
	if (!toolbar || !toolbar->is_visible()) return;
	status_timer -= (float)p_delta;
	if (status_timer > 0.f) return;
	status_timer = 0.1f; // fast enough for a smooth progress bar, slow enough to cost nothing
	refresh_toolbar(false);
}
