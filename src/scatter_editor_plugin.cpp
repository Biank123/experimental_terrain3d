#include "scatter_editor_plugin.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/classes/v_separator.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "scatter_inspector.h"
#include "scatter_outline_editor.h"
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

ScatterEditorPlugin::~ScatterEditorPlugin() {
	delete outline;
	outline = nullptr;
}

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

	// B2: outline editing, only while a ScatterVolume is selected
	outline = new ScatterOutlineEditor(this);
	outline_box = memnew(HBoxContainer);
	outline_box->add_child(memnew(VSeparator));
	outline_toggle = memnew(Button);
	outline_toggle->set_text("Edit outline");
	outline_toggle->set_toggle_mode(true);
	outline_toggle->set_pressed_no_signal(true);
	outline_toggle->set_tooltip_text("Edit the volume's outline in the viewport: drag points (they follow the terrain), Shift+click to add, Alt+click to delete, double-click for smooth/sharp, drag the centre to move, drag the diamond or Ctrl+wheel to resize. Turn off to use only Godot's Path3D tools.");
	outline_toggle->connect("toggled", callable_mp(this, &ScatterEditorPlugin::on_outline_toggled));
	outline_box->add_child(outline_toggle);
	smooth_button = memnew(Button);
	smooth_button->set_text("Smooth");
	smooth_button->set_tooltip_text("Toggle the selected point between smooth (curved) and sharp (corner). Same as double-clicking it.");
	smooth_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_smooth_pressed));
	outline_box->add_child(smooth_button);
	delete_point_button = memnew(Button);
	delete_point_button->set_text("Delete point");
	delete_point_button->set_tooltip_text("Delete the selected point (a volume keeps at least 3). Same as Alt+clicking it.");
	delete_point_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_delete_point_pressed));
	outline_box->add_child(delete_point_button);
	circle_radius = memnew(SpinBox);
	circle_radius->set_min(0.5);
	circle_radius->set_max(5000.0);
	circle_radius->set_step(0.5);
	circle_radius->set_allow_greater(true);
	circle_radius->set_suffix("m");
	circle_radius->set_value(10.0);
	circle_radius->set_tooltip_text("Radius for Reset to circle.");
	outline_box->add_child(circle_radius);
	circle_button = memnew(Button);
	circle_button->set_text("Reset to circle");
	circle_button->set_tooltip_text("Replace the outline with a smooth circle of this radius around the volume's origin, draped on the terrain (undoable).");
	circle_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_circle_pressed));
	outline_box->add_child(circle_button);
	outline_box->hide();
	toolbar->add_child(outline_box);

	overwrite_dialog = memnew(ConfirmationDialog);
	overwrite_dialog->set_title("Overwrite hand-painted instances?");
	overwrite_dialog->set_ok_button_text("Overwrite");
	overwrite_dialog->connect("confirmed", callable_mp(this, &ScatterEditorPlugin::on_overwrite_confirmed));
	if (EditorInterface *ei = EditorInterface::get_singleton()) {
		if (Control *base = ei->get_base_control()) base->add_child(overwrite_dialog);
	}

	inspector_plugin = Ref<EditorInspectorPlugin>(memnew(ScatterInspectorPlugin));
	add_inspector_plugin(inspector_plugin);

	toolbar->hide(); // shown by _make_visible when a TerrainScatter or ScatterVolume is selected
	add_control_to_container(CONTAINER_SPATIAL_EDITOR_MENU, toolbar);
	set_process(true);
}

void ScatterEditorPlugin::_exit_tree() {
	set_process(false);
	if (inspector_plugin.is_valid()) {
		remove_inspector_plugin(inspector_plugin);
		inspector_plugin.unref();
	}
	if (toolbar) {
		remove_control_from_container(CONTAINER_SPATIAL_EDITOR_MENU, toolbar);
		toolbar->queue_free();
		toolbar = nullptr;
		pause_button = nullptr;
		scatter_button = nullptr;
		progress_bar = nullptr;
		cancel_button = nullptr;
		status_label = nullptr;
		outline_box = nullptr;
		outline_toggle = nullptr;
		smooth_button = nullptr;
		delete_point_button = nullptr;
		circle_radius = nullptr;
		circle_button = nullptr;
	}
	if (outline) outline->set_volume(nullptr);
	edited_volume_id = 0;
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
	ScatterVolume *vol = Object::cast_to<ScatterVolume>(p_object);
	edited_volume_id = vol ? vol->get_instance_id() : 0;
	if (outline) outline->set_volume(vol);
	if (vol && circle_radius) circle_radius->set_value(vol->get_shape_radius());
	refresh_outline_toolbar();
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
	if (!p_visible) {
		edited_volume_id = 0;
		if (outline) outline->set_volume(nullptr);
		refresh_outline_toolbar();
	}
	if (p_visible) refresh_toolbar(true);
}

// ------------------------------------------------------------------ B2 outline editor
int32_t ScatterEditorPlugin::_forward_3d_gui_input(Camera3D *p_viewport_camera, const Ref<InputEvent> &p_event) {
	if (!outline || edited_volume_id == 0) return AFTER_GUI_INPUT_PASS;
	const int32_t r = outline->gui_input(p_viewport_camera, p_event);
	if (r == AFTER_GUI_INPUT_STOP) refresh_outline_toolbar();
	return r;
}

// The overlay control of an editor viewport and its SubViewport share a parent (Node3DEditorViewport), which tells
// which camera to project with when the 3D view is split.
Camera3D *ScatterEditorPlugin::camera_for_overlay(Control *p_overlay) const {
	EditorInterface *ei = EditorInterface::get_singleton();
	if (!ei || !p_overlay) return nullptr;
	Camera3D *first = nullptr;
	for (int i = 0; i < 4; i++) {
		SubViewport *sv = ei->get_editor_viewport_3d(i);
		if (!sv) continue;
		Camera3D *cam = sv->get_camera_3d();
		if (!first) first = cam;
		Node *container = sv->get_parent();
		Node *owner_view = container ? container->get_parent() : nullptr;
		if (owner_view && owner_view->is_ancestor_of(p_overlay)) return cam;
	}
	return first;
}

void ScatterEditorPlugin::_forward_3d_draw_over_viewport(Control *p_viewport_control) {
	if (!outline || edited_volume_id == 0) return;
	outline->draw(p_viewport_control, camera_for_overlay(p_viewport_control));
}

void ScatterEditorPlugin::on_outline_toggled(bool p_pressed) {
	if (outline) outline->set_enabled(p_pressed);
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::on_smooth_pressed() {
	if (outline) outline->toggle_smooth_selected();
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::on_delete_point_pressed() {
	if (outline) outline->delete_selected();
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::on_circle_pressed() {
	if (outline && circle_radius) outline->reset_to_circle((float)circle_radius->get_value());
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::refresh_outline_toolbar() {
	if (!outline_box) return;
	const bool has_volume = edited_volume_id != 0 && outline && outline->get_volume();
	outline_box->set_visible(has_volume);
	if (!has_volume) return;
	const bool on = outline->is_enabled();
	const bool has_point = on && outline->get_selected_point() >= 0;
	smooth_button->set_disabled(!has_point);
	smooth_button->set_text(has_point && outline->selected_is_smooth() ? "Make sharp" : "Make smooth");
	delete_point_button->set_disabled(!has_point);
	circle_button->set_disabled(!on);
	circle_radius->set_editable(on);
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
	const PackedStringArray solo = t->get_solo_layer_names();
	const String prefix = solo.is_empty() ? String() : String("Solo: ") + String(", ").join(solo) + "  |  ";
	return prefix + compute_status_body(t);
}

String ScatterEditorPlugin::compute_status_body(TerrainScatter *t) const {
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
		String s = String("Done: ") + String::num_int64(t->get_last_instance_count()) + " instances in " + String::num(t->get_last_duration_ms(), 0) + " ms";
		if (t->get_last_restarted_cells() > 0) s += String(" (") + with_commas(t->get_last_restarted_cells()) + " cells restarted after a change)";
		return s;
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
	if (outline && edited_volume_id != 0) {
		outline->tick(p_delta);
		// keep the overlay glued to the terrain while the camera moves
		if (EditorInterface *ei = EditorInterface::get_singleton()) {
			bool moved = false;
			for (int i = 0; i < 4; i++) {
				SubViewport *sv = ei->get_editor_viewport_3d(i);
				Camera3D *cam = sv ? sv->get_camera_3d() : nullptr;
				if (!cam) continue;
				const Transform3D xf = cam->get_global_transform();
				if (xf != last_cam_xf[i]) {
					last_cam_xf[i] = xf;
					moved = true;
				}
			}
			if (moved) update_overlays();
		}
	}
	status_timer -= (float)p_delta;
	if (status_timer > 0.f) return;
	status_timer = 0.1f; // fast enough for a smooth progress bar, slow enough to cost nothing
	refresh_toolbar(false);
	if (edited_volume_id != 0) {
		refresh_outline_toolbar();
		update_overlays(); // picks up inspector edits (falloff, negative, profile density) and undo/redo
	}
}
