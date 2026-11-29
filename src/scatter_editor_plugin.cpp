#include "scatter_editor_plugin.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/line_edit.hpp>
#include <cmath>
#include <godot_cpp/classes/v_separator.hpp>
#include <godot_cpp/classes/h_separator.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "scatter_inspector.h"
#include "scatter_outline_editor.h"
#include "scatter_status.h"
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/style_box_flat.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include "scatter_path.h"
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

	toolbar = memnew(HFlowContainer);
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

	cancel_button = memnew(Button);
	cancel_button->set_text("Cancel");
	cancel_button->set_tooltip_text("Stop the running scatter. Cells already written stay as they are.");
	cancel_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_cancel_pressed));
	cancel_button->set_disabled(true);

	// Fixed sizes everywhere, and nothing is shown or hidden while scattering, so the bar never shifts or jitters.
	status_label = memnew(Label);
	status_label->set_custom_minimum_size(Vector2(380, 0));
	status_label->set_clip_text(true);
	status_label->set_text_overrun_behavior(TextServer::OVERRUN_TRIM_ELLIPSIS);
	status_label->set_mouse_filter(Control::MOUSE_FILTER_PASS); // tooltip = the full text
	status_label->set_v_size_flags(Control::SIZE_SHRINK_CENTER);
	toolbar->add_child(status_label);
	toolbar->add_child(progress_bar);
	toolbar->add_child(cancel_button);
	warnings_label = memnew(Label); // A2: warnings in the status line
	warnings_label->add_theme_color_override("font_color", Color(1.f, 0.68f, 0.3f));
	warnings_label->set_mouse_filter(Control::MOUSE_FILTER_PASS); // so the tooltip shows
	warnings_label->set_custom_minimum_size(Vector2(100, 0));
	warnings_label->set_v_size_flags(Control::SIZE_SHRINK_CENTER);
	toolbar->add_child(warnings_label);

	// B2: outline editing, only while a ScatterVolume is selected
	outline = new ScatterOutlineEditor(this);
	// Grouped rows, each with a dim heading on the left; a row's buttons wrap under its own heading
	outline_box = memnew(VBoxContainer);
	outline_box->add_theme_constant_override("separation", 4);
	HFlowContainer *shape_flow = add_outline_section("Shape", false);
	HFlowContainer *point_flow = add_outline_section("Point", true);
	HFlowContainer *river_flow = add_outline_section("River", true);
	HFlowContainer *status_flow = add_outline_section("", false);
	HBoxContainer *height_box = memnew(HBoxContainer); // label + field (+ button) stay together when the row wraps
	HBoxContainer *width_box = memnew(HBoxContainer);
	HBoxContainer *depth_box = memnew(HBoxContainer);
	outline_toggle = memnew(Button);
	outline_toggle->set_text("Edit outline");
	outline_toggle->set_toggle_mode(true);
	outline_toggle->set_pressed_no_signal(true);
	outline_toggle->set_tooltip_text("Edit the volume's outline in the viewport: drag points (they follow the terrain), Shift+click to add, Alt+click to delete, double-click for smooth/sharp, drag the yellow knobs of the selected point to bend the curve, drag the centre to move, drag the diamond or Ctrl+wheel to resize. Turn off to hide the editor (the thin outline stays)");
	outline_toggle->connect("toggled", callable_mp(this, &ScatterEditorPlugin::on_outline_toggled));
	shape_flow->add_child(outline_toggle);
	smooth_button = memnew(Button);
	smooth_button->set_text("Smooth");
	smooth_button->set_tooltip_text("Toggle the selected point between smooth (curved) and sharp (corner). Same as double-clicking it.");
	smooth_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_smooth_pressed));
	point_flow->add_child(smooth_button);
	delete_point_button = memnew(Button);
	delete_point_button->set_text("Delete point");
	delete_point_button->set_tooltip_text("Delete the selected point (a volume keeps at least 3). Same as Alt+clicking it.");
	delete_point_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_delete_point_pressed));
	point_flow->add_child(delete_point_button);
	// P2: handle type of the selected path point, and Smooth all
	handle_mode = memnew(OptionButton);
	handle_mode->add_item("Auto", 0);
	handle_mode->add_item("Aligned", 1);
	handle_mode->add_item("Free", 2);
	handle_mode->add_item("Sharp", 3);
	handle_mode->set_tooltip_text("Handles of the selected path point.\nAuto: smooth, follows the neighbouring points.\nAligned: you set them; both sides stay in line, each keeps its length.\nFree: each side on its own (a bend with a corner).\nSharp: no handles.\nDragging an Auto handle makes it Aligned. Double-click a point: Sharp / Auto.");
	handle_mode->connect("item_selected", callable_mp(this, &ScatterEditorPlugin::on_handle_mode_selected));
	point_flow->add_child(handle_mode);
	smooth_all_button = memnew(Button);
	smooth_all_button->set_text("Smooth all");
	smooth_all_button->set_tooltip_text("Give every point of the path Auto handles: a smooth curve through all points (undoable).");
	smooth_all_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_smooth_all_pressed));
	shape_flow->add_child(smooth_all_button);
	// D3: exact height of the selected path point
	point_height_label = memnew(Label);
	point_height_label->set_text("Height");
	height_box->add_child(point_height_label);
	point_height = memnew(SpinBox);
	point_height->set_min(-10000.0);
	point_height->set_max(10000.0);
	point_height->set_step(0.01);
	point_height->set_allow_greater(true);
	point_height->set_allow_lesser(true);
	point_height->set_suffix("m");
	point_height->set_custom_minimum_size(Vector2(110, 0));
	point_height->set_tooltip_text("Height of the selected path point (world Y of the path surface). Setting it switches the path's height_mode to Follow curve. In the viewport: drag the arrow knob above the point, or Alt+wheel over it (Shift: 1 m steps).");
	point_height->connect("value_changed", callable_mp(this, &ScatterEditorPlugin::on_point_height_changed));
	height_box->add_child(point_height);
	ground_button = memnew(Button);
	ground_button->set_text("To ground");
	ground_button->set_tooltip_text("Put the selected path point on the terrain under it (switches height_mode to Follow curve).");
	ground_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_ground_pressed));
	height_box->add_child(ground_button);
	point_width_label = memnew(Label);
	point_width_label->set_text("Width");
	width_box->add_child(point_width_label);
	point_width = memnew(SpinBox);
	point_width->set_min(-100.0);
	point_width->set_max(100.0);
	point_width->set_step(0.01);
	point_width->set_allow_greater(true);
	point_width->set_allow_lesser(true);
	point_width->set_prefix(String::utf8("±"));
	point_width->set_suffix("m");
	point_width->set_custom_minimum_size(Vector2(110, 0));
	point_width->set_tooltip_text("Width offset of the selected path point: + wider, - narrower than the path's width there. It blends smoothly to the next points. In the viewport: drag the round knob on the edge, or Ctrl+wheel over the point (Shift: 1 m steps).");
	point_width->connect("value_changed", callable_mp(this, &ScatterEditorPlugin::on_point_width_changed));
	width_box->add_child(point_width);
	// P8: depth offset and pin of the selected path point
	point_depth_label = memnew(Label);
	point_depth_label->set_text("Depth");
	depth_box->add_child(point_depth_label);
	point_depth = memnew(SpinBox);
	point_depth->set_min(-50.0);
	point_depth->set_max(50.0);
	point_depth->set_step(0.01);
	point_depth->set_allow_greater(true);
	point_depth->set_allow_lesser(true);
	point_depth->set_prefix(String::utf8("±"));
	point_depth->set_suffix("m");
	point_depth->set_custom_minimum_size(Vector2(110, 0));
	point_depth->set_tooltip_text("Extra depth at the selected point: + a deeper pool, - a shallow riffle. Added to the path's depth and blended to the next points; the water level stays the same, so a pool is deeper water.");
	point_depth->connect("value_changed", callable_mp(this, &ScatterEditorPlugin::on_point_depth_changed));
	depth_box->add_child(point_depth);
	// stepped bed: what the river does at the selected point
	step_mode = memnew(OptionButton);
	step_mode->add_item("Step: Auto", 0);
	step_mode->add_item("Step: Fall here", 1);
	step_mode->add_item("Step: No fall", 2);
	step_mode->set_tooltip_text("Stepped bed (rivers with bed_steps): what the bed does at the selected point.\nAuto: falls where the drop needs them (reaches no steeper than step_reach_slope, falls up to step_max_height).\nFall here: a waterfall at this point, exactly as tall as you set (Fall), with its own plunge pool (Pool deep, Pool long). Only the stretch just below it changes: the bed there is cut that much lower and runs gently until it meets the ground again, so a small fall stays small.\nNo fall: no fall near this point (half way to its neighbours); the bed follows the slope there, a rapid or chute.\nFalls show in the viewport as cyan marks with their height.");
	step_mode->connect("item_selected", callable_mp(this, &ScatterEditorPlugin::on_step_mode_selected));
	point_flow->add_child(step_mode);
	// a Fall point's own fall: height, pool depth, pool length
	{
		static const char *labels[] = { "Fall", "Pool deep", "Pool long" };
		static const char *tips[] = {
			"Height of this point's waterfall (m): the bed drops exactly this much here. Its lip stays on the ground; the stretch just below is cut this much lower and runs at step_reach_slope until it meets the ground again (on steep ground a few metres, on gentle ground much further: put falls where the ground drops). Starts at step_max_height.",
			"Extra depth of the plunge pool below this fall (m), deepest just below it and rising back over Pool long. 0 = no pool. Starts at step_pool_depth x the fall's height. The water level stays the same: a pool is deeper water.",
			"How far the plunge pool reaches downstream (m). Starts at three quarters of the river's width here.",
		};
		for (int k = 0; k < 3; k++) {
			step_value_box[k] = memnew(HBoxContainer);
			step_value_label[k] = memnew(Label);
			step_value_label[k]->set_text(labels[k]);
			step_value_label[k]->set_tooltip_text(tips[k]);
			step_value_label[k]->set_mouse_filter(Control::MOUSE_FILTER_PASS);
			step_value_box[k]->add_child(step_value_label[k]);
			step_value[k] = memnew(SpinBox);
			step_value[k]->set_min(0.0);
			step_value[k]->set_max(k == 2 ? 100.0 : 30.0);
			step_value[k]->set_step(k == 2 ? 0.5 : 0.05);
			step_value[k]->set_allow_greater(true);
			step_value[k]->set_suffix("m");
			step_value[k]->set_custom_minimum_size(Vector2(90, 0));
			step_value[k]->set_tooltip_text(tips[k]);
			step_value[k]->connect("value_changed", callable_mp(this, &ScatterEditorPlugin::on_step_value_changed).bind(k));
			step_value_box[k]->add_child(step_value[k]);
			point_flow->add_child(step_value_box[k]);
		}
	}
	point_flow->add_child(height_box);
	point_flow->add_child(width_box);
	point_flow->add_child(depth_box);
	// P6: bank check for rivers
	bank_label = memnew(Label);
	bank_label->set_tooltip_text("Freeboard: how far the water stays below the lower bank at the selected point (the numbers at the points in the viewport). Red = it spills over, yellow = within 15 cm.\nTo contain it: widen the river there (simulated water runs lower in a wider channel), deepen it (depth), lower that stretch (point height, Follow curve), or send less water (sim_discharge). Without a simulation the water sits water_level above the bed, so lower water_level or raise depth.");
	bank_label->set_mouse_filter(Control::MOUSE_FILTER_PASS);
	status_flow->add_child(bank_label);
	widen_button = memnew(Button);
	widen_button->set_tooltip_text("Add the suggested width to this point (its width offset), so the simulated water would sit about 15 cm under the banks. Simulate again afterwards to check.");
	widen_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_widen_pressed));
	status_flow->add_child(widen_button);
	fix_spills_button = memnew(Button);
	fix_spills_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_fix_spills_pressed));
	status_flow->add_child(fix_spills_button);
	reverse_button = memnew(Button);
	reverse_button->set_text("Reverse");
	reverse_button->set_tooltip_text("Flip the path's direction (the first point is the spring: water flows from it). Widths, depths, handles and step settings go with their points. Undoable.");
	reverse_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_reverse_pressed));
	shape_flow->add_child(reverse_button);
	branch_button = memnew(Button);
	branch_button->set_text("Add branch");
	branch_button->set_tooltip_text("Add a branch (a tributary) to this river: a new river under it in the Scene dock, ending on it at the selected point (or the middle). A river with its branches is one network: the channels merge where they meet, one simulation, and, simulated, one water mesh with this river's look. Any river you put under another in the Scene dock becomes a branch too.");
	branch_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_branch_pressed));
	river_flow->add_child(branch_button);
	// P4: river simulation
	simulate_button = memnew(Button);
	simulate_button->set_text("Simulate river");
	simulate_button->set_tooltip_text("Simulate how the water flows down this path's channel (a 2D flow simulation on the carved terrain) and build the water from it: pools, faster water on slopes, eddies, overflow. Runs in the background; press again to cancel. Sets mesh_type to Water surface.");
	simulate_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_simulate_pressed));
	river_flow->add_child(simulate_button);
	sim_label = memnew(Label);
	status_flow->add_child(sim_label);
	circle_radius = memnew(SpinBox);
	circle_radius->set_min(0.5);
	circle_radius->set_max(5000.0);
	circle_radius->set_step(0.5);
	circle_radius->set_allow_greater(true);
	circle_radius->set_suffix("m");
	circle_radius->set_value(10.0);
	circle_radius->set_tooltip_text("Radius for Reset to circle.");
	shape_flow->add_child(circle_radius);
	circle_button = memnew(Button);
	circle_button->set_text("Reset to circle");
	circle_button->set_tooltip_text("Replace the outline with a smooth circle of this radius around the volume's origin, draped on the terrain (undoable).");
	circle_button->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_circle_pressed));
	shape_flow->add_child(circle_button);
	// the panel that holds them, floating in the 3D viewport (attached once the viewport exists, see attach_outline_panel)
	outline_panel = memnew(PanelContainer);
	outline_panel->set_name("ScatterOutlinePanel");
	{
		Ref<StyleBoxFlat> sb;
		sb.instantiate();
		sb->set_bg_color(Color(0.11f, 0.12f, 0.14f, 0.88f));
		sb->set_corner_radius_all(6);
		sb->set_content_margin_all(6);
		sb->set_border_width_all(1);
		sb->set_border_color(Color(1, 1, 1, 0.12f));
		outline_panel->add_theme_stylebox_override("panel", sb);
	}
	VBoxContainer *panel_box = memnew(VBoxContainer);
	outline_panel->add_child(panel_box);
	outline_collapse = memnew(Button);
	outline_collapse->set_flat(true);
	outline_collapse->set_text(String::utf8("▾  Outline"));
	outline_collapse->set_text_alignment(HORIZONTAL_ALIGNMENT_LEFT);
	outline_collapse->set_tooltip_text("Hide or show the outline tools (the outline stays editable in the viewport).");
	outline_collapse->connect("pressed", callable_mp(this, &ScatterEditorPlugin::on_outline_collapse_pressed));
	panel_box->add_child(outline_collapse);
	outline_body = memnew(VBoxContainer);
	panel_box->add_child(outline_body);
	outline_body->add_child(outline_box);
	hover_tip = memnew(PanelContainer);
	hover_tip->set_name("ScatterHoverTip");
	{
		Ref<StyleBoxFlat> sb;
		sb.instantiate();
		sb->set_bg_color(Color(0.07f, 0.075f, 0.09f, 0.96f));
		sb->set_corner_radius_all(5);
		sb->set_content_margin_all(7);
		sb->set_border_width_all(1);
		sb->set_border_color(Color(1, 1, 1, 0.18f));
		hover_tip->add_theme_stylebox_override("panel", sb);
	}
	hover_tip->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
	hover_tip_label = memnew(Label);
	hover_tip_label->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
	hover_tip_label->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
	hover_tip->add_child(hover_tip_label);
	hover_tip->hide();
	outline_panel->set_mouse_filter(Control::MOUSE_FILTER_STOP);
	point_height_label->set_tooltip_text(point_height->get_tooltip_text()); // the labels explain their fields too
	point_width_label->set_tooltip_text(point_width->get_tooltip_text());
	point_depth_label->set_tooltip_text(point_depth->get_tooltip_text());
	sim_label->set_tooltip_text(simulate_button->get_tooltip_text());
	for (const OutlineSection &sec : outline_sections) { // the controls, two levels down for the label+field boxes
		for (int i = 0; i < sec.flow->get_child_count(); i++) {
			Control *c = Object::cast_to<Control>(sec.flow->get_child(i));
			if (Object::cast_to<HBoxContainer>(c)) {
				for (int j = 0; j < c->get_child_count(); j++) hook_hover_help(Object::cast_to<Control>(c->get_child(j)));
			} else {
				hook_hover_help(c);
			}
		}
	}
	hook_hover_help(outline_collapse);
	outline_panel->hide();

	overwrite_dialog = memnew(ConfirmationDialog);
	overwrite_dialog->set_title("Overwrite hand-painted instances?");
	overwrite_dialog->set_ok_button_text("Overwrite");
	overwrite_dialog->connect("confirmed", callable_mp(this, &ScatterEditorPlugin::on_overwrite_confirmed));
	if (EditorInterface *ei = EditorInterface::get_singleton()) {
		if (Control *base = ei->get_base_control()) base->add_child(overwrite_dialog);
	}

	inspector_plugin = Ref<EditorInspectorPlugin>(memnew(ScatterInspectorPlugin));
	add_inspector_plugin(inspector_plugin);
	gizmo_plugin = Ref<EditorNode3DGizmoPlugin>(memnew(ScatterGizmoPlugin));
	add_node_3d_gizmo_plugin(gizmo_plugin);

	toolbar->hide(); // shown by _make_visible when a TerrainScatter or ScatterVolume is selected
	add_control_to_container(CONTAINER_SPATIAL_EDITOR_BOTTOM, toolbar);
	set_process(true);
	set_force_draw_over_forwarding_enabled(); // P6: the paths' progress rings show in every 3D view
}

void ScatterEditorPlugin::_exit_tree() {
	set_process(false);
	if (inspector_plugin.is_valid()) {
		remove_inspector_plugin(inspector_plugin);
		inspector_plugin.unref();
	}
	if (gizmo_plugin.is_valid()) {
		remove_node_3d_gizmo_plugin(gizmo_plugin);
		gizmo_plugin.unref();
	}
	warnings_label = nullptr;
	overlay_cancel_rects.clear();
	if (toolbar) {
		remove_control_from_container(CONTAINER_SPATIAL_EDITOR_BOTTOM, toolbar);
		toolbar->queue_free();
		toolbar = nullptr;
		pause_button = nullptr;
		scatter_button = nullptr;
		progress_bar = nullptr;
		cancel_button = nullptr;
		status_label = nullptr;
		outline_toggle = nullptr;
		smooth_button = nullptr;
		delete_point_button = nullptr;
		circle_radius = nullptr;
		circle_button = nullptr;
	}
	if (outline_panel) { // it lives in the editor's 3D viewport, not in the toolbar
		if (outline_panel->get_parent()) outline_panel->get_parent()->remove_child(outline_panel);
		outline_panel->queue_free();
		outline_panel = nullptr;
		outline_box = nullptr;
		outline_sections.clear();
	}
	if (hover_tip) {
		if (hover_tip->get_parent()) hover_tip->get_parent()->remove_child(hover_tip);
		hover_tip->queue_free();
		hover_tip = nullptr;
		hover_tip_label = nullptr;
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
	// A2: Cancel on the viewport progress overlay
	Ref<InputEventMouseButton> mb = p_event;
	if (mb.is_valid() && mb->is_pressed() && mb->get_button_index() == MOUSE_BUTTON_LEFT && p_viewport_camera) {
		auto it = overlay_cancel_rects.find(p_viewport_camera->get_instance_id());
		TerrainScatter *t = get_target();
		if (t && t->is_busy() && it != overlay_cancel_rects.end() && it->second.has_point(mb->get_position())) {
			t->cancel_run();
			refresh_toolbar(true);
			update_overlays();
			return AFTER_GUI_INPUT_STOP;
		}
	}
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

bool ScatterEditorPlugin::any_path_working() const {
	EditorInterface *ei = EditorInterface::get_singleton();
	Node *root = ei ? ei->get_edited_scene_root() : nullptr;
	if (!root || !root->get_tree()) return false;
	TypedArray<Node> nodes = root->get_tree()->get_nodes_in_group(sc_groups::volumes);
	for (int i = 0; i < nodes.size(); i++) {
		const ScatterPath *p = Object::cast_to<ScatterPath>((Object *)nodes[i]);
		if (p && p->is_simulating()) return true;
	}
	return false;
}

// P6: like ProtonScatter's busy icon: a ring at the path's origin fills while it simulates (spins while it waits for the
// carve), with a few words under it. The details are in the Path tools panel.
void ScatterEditorPlugin::_forward_3d_force_draw_over_viewport(Control *p_overlay) {
	if (!paths_working || !p_overlay) return;
	Camera3D *cam = camera_for_overlay(p_overlay);
	EditorInterface *ei = EditorInterface::get_singleton();
	Node *root = ei ? ei->get_edited_scene_root() : nullptr;
	if (!cam || !root || !root->get_tree()) return;
	Ref<Font> font = p_overlay->get_theme_default_font();
	const int fsize = p_overlay->get_theme_default_font_size();
	const double t = (double)Time::get_singleton()->get_ticks_msec() / 1000.0;
	TypedArray<Node> nodes = root->get_tree()->get_nodes_in_group(sc_groups::volumes);
	for (int i = 0; i < nodes.size(); i++) {
		ScatterPath *p = Object::cast_to<ScatterPath>((Object *)nodes[i]);
		if (!p || !p->is_inside_tree() || !p->is_simulating()) continue;
		const Vector3 w = p->get_global_position();
		if (cam->is_position_behind(w)) continue;
		const Vector2 s = cam->unproject_position(w);
		const float r = 16.f;
		const float prog = p->get_work_progress();
		const Color accent(0.3f, 0.8f, 0.95f);
		p_overlay->draw_circle(s, r + 6.f, Color(0.05f, 0.06f, 0.08f, 0.8f), true, -1.f, true);
		p_overlay->draw_arc(s, r, 0.f, 6.2831853f, 48, Color(1, 1, 1, 0.18f), 4.f, true);
		if (prog >= 0.f) {
			if (prog > 0.001f) p_overlay->draw_arc(s, r, -1.5707963f, -1.5707963f + 6.2831853f * prog, 48, accent, 4.f, true);
		} else { // waiting: a spinning quarter
			const float a0 = (float)std::fmod(t * 4.0, 6.2831853);
			p_overlay->draw_arc(s, r, a0, a0 + 1.6f, 16, accent, 4.f, true);
		}
		const String label = p->get_work_label();
		if (font.is_valid() && !label.is_empty()) {
			const Vector2 pos = s + Vector2(-150.f, r + 8.f + (float)fsize);
			p_overlay->draw_string_outline(font, pos, label, HORIZONTAL_ALIGNMENT_CENTER, 300.f, fsize, 4, Color(0, 0, 0, 0.85f));
			p_overlay->draw_string(font, pos, label, HORIZONTAL_ALIGNMENT_CENTER, 300.f, fsize, Color(1, 1, 1));
		}
	}
}

void ScatterEditorPlugin::_forward_3d_draw_over_viewport(Control *p_viewport_control) {
	Camera3D *cam = camera_for_overlay(p_viewport_control);
	if (outline && edited_volume_id != 0) outline->draw(p_viewport_control, cam);
	draw_progress_overlay(p_viewport_control, cam);
}

// A2: a small panel at the top of each 3D view while a scatter runs: status, progress bar and a Cancel button.
void ScatterEditorPlugin::draw_progress_overlay(Control *p_overlay, Camera3D *p_camera) {
	const uint64_t cam_id = p_camera ? p_camera->get_instance_id() : 0;
	TerrainScatter *t = get_target();
	if (!t || !t->is_busy() || !p_overlay) {
		overlay_cancel_rects.erase(cam_id);
		return;
	}
	Ref<Font> font = p_overlay->get_theme_default_font();
	const int fsize = p_overlay->get_theme_default_font_size();
	const float w = Math::min(420.f, p_overlay->get_size().x - 24.f);
	const float line = (float)fsize + 8.f;
	const Rect2 panel(Vector2((p_overlay->get_size().x - w) * 0.5f, 44.f), Vector2(w, line + 18.f));
	Ref<StyleBoxFlat> bg;
	bg.instantiate();
	bg->set_bg_color(Color(0.08f, 0.08f, 0.1f, 0.82f));
	bg->set_border_color(Color(1.f, 0.55f, 0.1f));
	bg->set_border_width_all(1);
	bg->set_corner_radius_all(5);
	p_overlay->draw_style_box(bg, panel);

	const float cancel_w = 70.f;
	const Rect2 cancel(Vector2(panel.position.x + panel.size.x - cancel_w - 6.f, panel.position.y + 5.f), Vector2(cancel_w, line));
	p_overlay->draw_rect(cancel, Color(0.3f, 0.3f, 0.34f));
	p_overlay->draw_rect(cancel, Color(1, 1, 1, 0.35f), false, 1.f);
	if (font.is_valid()) {
		p_overlay->draw_string(font, Vector2(cancel.position.x, cancel.position.y + line - 6.f), "Cancel", HORIZONTAL_ALIGNMENT_CENTER, cancel_w, fsize, Color(1, 1, 1));
		p_overlay->draw_string(font, Vector2(panel.position.x + 10.f, panel.position.y + line - 1.f), status_for(t), HORIZONTAL_ALIGNMENT_LEFT, panel.size.x - cancel_w - 26.f, fsize, Color(1, 1, 1));
	}
	const int64_t total = t->get_progress_total_cells();
	const float f = total > 0 ? Math::clamp((float)t->get_progress_done_cells() / (float)total, 0.f, 1.f) : 0.f;
	const Rect2 bar(Vector2(panel.position.x + 10.f, panel.position.y + panel.size.y - 9.f), Vector2(panel.size.x - cancel_w - 26.f, 4.f));
	p_overlay->draw_rect(bar, Color(1, 1, 1, 0.15f));
	p_overlay->draw_rect(Rect2(bar.position, Vector2(bar.size.x * f, bar.size.y)), Color(1.f, 0.55f, 0.1f));
	overlay_cancel_rects[cam_id] = cancel;
}

void ScatterEditorPlugin::refresh_warnings_label() {
	if (!warnings_label) return;
	TerrainScatter *t = get_target();
	const PackedStringArray w = t ? scatter_collect_warnings(t) : PackedStringArray();
	if (w.is_empty()) { // keep its slot so nothing to the right moves
		warnings_label->set_text(String());
		warnings_label->set_tooltip_text(String());
		return;
	}
	warnings_label->set_text(String("| ") + String::num_int64(w.size()) + (w.size() == 1 ? " warning" : " warnings"));
	warnings_label->set_tooltip_text(String("\n").join(w) + "\n\nThe TerrainScatter inspector lists them too.");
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

void ScatterEditorPlugin::on_point_height_changed(double p_value) {
	if (outline) outline->set_selected_height((float)p_value);
	update_overlays();
}

void ScatterEditorPlugin::on_handle_mode_selected(int p_index) {
	if (outline) outline->set_selected_handle_mode(handle_mode->get_item_id(p_index));
	update_overlays();
}

void ScatterEditorPlugin::on_point_depth_changed(double p_value) {
	if (outline) outline->set_selected_depth_offset((float)p_value);
	update_overlays();
}

void ScatterEditorPlugin::on_step_mode_selected(int p_index) {
	if (outline) outline->set_selected_step(step_mode->get_item_id(p_index));
	update_overlays();
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::on_step_value_changed(double p_value, int p_which) {
	if (outline) outline->set_selected_step_value(p_which, (float)p_value);
	update_overlays();
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::on_widen_pressed() {
	if (outline) outline->widen_selected();
	update_overlays();
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::on_fix_spills_pressed() {
	if (outline) fix_message = outline->fix_all_spills();
	update_overlays();
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::on_branch_pressed() {
	if (outline) outline->add_branch_here();
	update_overlays();
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::on_reverse_pressed() {
	ScatterPath *p = outline ? Object::cast_to<ScatterPath>(outline->get_volume()) : nullptr;
	if (p) p->reverse_path();
	update_overlays();
	refresh_outline_toolbar();
}


void ScatterEditorPlugin::on_simulate_pressed() {
	ScatterPath *p = outline ? Object::cast_to<ScatterPath>(outline->get_volume()) : nullptr;
	if (!p) return;
	if (p->is_simulating()) p->cancel_simulation();
	else p->start_simulation();
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::on_smooth_all_pressed() {
	if (outline) outline->smooth_all();
	update_overlays();
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::on_point_width_changed(double p_value) {
	if (outline) outline->set_selected_width_offset((float)p_value);
	update_overlays();
}

void ScatterEditorPlugin::on_ground_pressed() {
	if (outline) outline->selected_to_ground();
	refresh_outline_toolbar();
}

// The first 3D view's control (Node3DEditorViewport: the parent of its SubViewportContainer) hosts the panel.
HFlowContainer *ScatterEditorPlugin::add_outline_section(const char *p_title, bool p_separator) {
	OutlineSection sec;
	if (p_separator) {
		HSeparator *sep = memnew(HSeparator);
		sep->set_modulate(Color(1, 1, 1, 0.5f));
		outline_box->add_child(sep);
		sec.separator = sep;
	}
	HBoxContainer *row = memnew(HBoxContainer);
	row->add_theme_constant_override("separation", 6);
	sec.heading = memnew(Label);
	sec.heading->set_text(p_title);
	sec.heading->set_custom_minimum_size(Vector2(44, 0)); // the same for all, so the rows line up
	sec.heading->set_vertical_alignment(VERTICAL_ALIGNMENT_CENTER);
	sec.heading->set_v_size_flags(Control::SIZE_SHRINK_BEGIN); // beside the first line of a wrapped row
	sec.heading->add_theme_color_override("font_color", Color(1, 1, 1, 0.45f));
	row->add_child(sec.heading);
	sec.flow = memnew(HFlowContainer);
	sec.flow->set_h_size_flags(Control::SIZE_EXPAND_FILL);
	row->add_child(sec.flow);
	outline_box->add_child(row);
	sec.row = row;
	outline_sections.push_back(sec);
	return sec.flow;
}

void ScatterEditorPlugin::refresh_outline_sections() {
	const float line_h = outline_toggle ? outline_toggle->get_combined_minimum_size().y : 0.f;
	bool first = true;
	for (const OutlineSection &sec : outline_sections) {
		bool any = false;
		for (int i = 0; i < sec.flow->get_child_count(); i++) {
			Control *c = Object::cast_to<Control>(sec.flow->get_child(i));
			if (!c) continue;
			if (Object::cast_to<HBoxContainer>(c)) { // a label+field box: shown while its field is
				bool inner = false;
				for (int j = 0; j < c->get_child_count(); j++) {
					Control *cc = Object::cast_to<Control>(c->get_child(j));
					inner = inner || (cc && cc->is_visible());
				}
				c->set_visible(inner);
			}
			any = any || c->is_visible();
		}
		sec.row->set_visible(any);
		if (sec.separator) sec.separator->set_visible(any && !first);
		if (sec.heading->get_custom_minimum_size().y != line_h) sec.heading->set_custom_minimum_size(Vector2(44, line_h));
		first = first && !any;
	}
}

void ScatterEditorPlugin::attach_outline_panel() {
	if (!outline_panel) return;
	EditorInterface *ei = EditorInterface::get_singleton();
	SubViewport *sv = ei ? ei->get_editor_viewport_3d(0) : nullptr;
	Node *container = sv ? sv->get_parent() : nullptr;
	Control *host = container ? Object::cast_to<Control>(container->get_parent()) : nullptr;
	if (!host) return;
	if (outline_panel->get_parent() != host) {
		if (outline_panel->get_parent()) outline_panel->get_parent()->remove_child(outline_panel);
		host->add_child(outline_panel);
		// bottom left, growing upward as rows wrap
		outline_panel->set_anchors_preset(Control::PRESET_BOTTOM_LEFT);
		outline_panel->set_v_grow_direction(Control::GROW_DIRECTION_BEGIN);
		outline_panel->set_offset(SIDE_LEFT, 8.f);
		outline_panel->set_offset(SIDE_BOTTOM, -8.f);
		outline_panel->set_offset(SIDE_TOP, -8.f);
	}
	if (hover_tip && hover_tip->get_parent() != host) {
		if (hover_tip->get_parent()) hover_tip->get_parent()->remove_child(hover_tip);
		host->add_child(hover_tip);
		hover_tip->set_anchors_preset(Control::PRESET_BOTTOM_LEFT);
		hover_tip->set_v_grow_direction(Control::GROW_DIRECTION_BEGIN);
	}
	// as wide as fits: rows wrap inside it
	const float w = std::max(260.f, std::min(620.f, host->get_size().x - 16.f));
	if (std::fabs(outline_panel->get_offset(SIDE_RIGHT) - (8.f + w)) > 0.5f) outline_panel->set_offset(SIDE_RIGHT, 8.f + w);
}

void ScatterEditorPlugin::hook_hover_help(Control *p_control) {
	if (!p_control) return;
	const int64_t id = (int64_t)p_control->get_instance_id();
	p_control->connect("mouse_entered", callable_mp(this, &ScatterEditorPlugin::on_hover_help).bind(id));
	p_control->connect("mouse_exited", callable_mp(this, &ScatterEditorPlugin::on_hover_help).bind((int64_t)0));
	if (Label *l = Object::cast_to<Label>(p_control)) { // labels ignore the mouse unless told otherwise
		if (!l->get_tooltip_text().is_empty()) l->set_mouse_filter(Control::MOUSE_FILTER_PASS);
	}
	if (SpinBox *sb = Object::cast_to<SpinBox>(p_control)) { // the mouse is over its text field, not the spin box itself
		LineEdit *le = sb->get_line_edit();
		le->connect("mouse_entered", callable_mp(this, &ScatterEditorPlugin::on_hover_help).bind(id));
		le->connect("mouse_exited", callable_mp(this, &ScatterEditorPlugin::on_hover_help).bind((int64_t)0));
	}
}

void ScatterEditorPlugin::on_hover_help(int64_t p_id) {
	if (p_id != hover_help_id) hover_since_usec = Time::get_singleton()->get_ticks_usec();
	hover_help_id = p_id;
	if (p_id == 0 && hover_tip) hover_tip->hide(); // leaving: gone at once; entering: shown after a short pause
}

void ScatterEditorPlugin::on_outline_collapse_pressed() {
	outline_collapsed = !outline_collapsed;
	refresh_outline_toolbar();
}

void ScatterEditorPlugin::refresh_outline_toolbar() {
	if (!outline_box || !outline_panel) return;
	const bool has_volume = edited_volume_id != 0 && outline && outline->get_volume();
	if (has_volume) attach_outline_panel();
	outline_panel->set_visible(has_volume && outline_panel->get_parent() != nullptr);
	if (!has_volume) return;
	outline_body->set_visible(!outline_collapsed);
	outline_collapse->set_text(String::utf8(outline_collapsed ? "▸  " : "▾  ") + (outline->is_path() ? "Path tools" : "Outline tools"));
	{ // a Control grows with its contents on its own but never shrinks back (collapsed, or fewer rows): fit it
		const float want = outline_panel->get_combined_minimum_size().y;
		const float bottom = outline_panel->get_offset(SIDE_BOTTOM);
		if (std::fabs((bottom - outline_panel->get_offset(SIDE_TOP)) - want) > 0.5f) outline_panel->set_offset(SIDE_TOP, bottom - want);
	}
	// the mouse help is the header's tip (hover "Path tools" to read it)
	outline_collapse->set_tooltip_text(String("Click to hide or show these tools. In the viewport: ") + (outline->is_path() ?
			String("drag a point, the centre or a handle (Shift: up/down, Ctrl: onto the ground). Arrow knob or Alt+wheel: height. Edge knob or Ctrl+wheel: width. Shift+click: add a point. Alt+click: delete. Double-click: smooth/sharp.") :
			String("drag a point, the centre, the radius knob or a handle. Shift+click: add a point. Alt+click: delete. Double-click: smooth/sharp. Ctrl+wheel: resize.")));
	// hover tip, after a short pause, in the bubble above the panel
	if (hover_tip && hover_tip_label) {
		String tip;
		if (hover_help_id != 0 && Time::get_singleton()->get_ticks_usec() - hover_since_usec > 400000) {
			Control *hc = Object::cast_to<Control>(UtilityFunctions::instance_from_id(hover_help_id));
			if (hc && hc->is_visible_in_tree()) tip = hc->get_tooltip_text();
		}
		if (tip.is_empty() || !hover_tip->get_parent()) {
			hover_tip->hide();
		} else {
			if (hover_tip_label->get_text() != tip) hover_tip_label->set_text(tip);
			const float left = outline_panel->get_offset(SIDE_LEFT), w = outline_panel->get_offset(SIDE_RIGHT) - left;
			const float bottom = outline_panel->get_offset(SIDE_TOP) - 6.f;
			hover_tip->set_offset(SIDE_LEFT, left);
			hover_tip->set_offset(SIDE_RIGHT, left + w);
			hover_tip->set_offset(SIDE_BOTTOM, bottom);
			hover_tip->set_offset(SIDE_TOP, bottom - hover_tip->get_combined_minimum_size().y);
			hover_tip->show();
		}
	}
	const bool on = outline->is_enabled();
	const bool has_point = on && outline->get_selected_point() >= 0;
	smooth_button->set_disabled(!has_point);
	smooth_button->set_text(has_point && outline->selected_is_smooth() ? "Make sharp" : "Make smooth");
	delete_point_button->set_disabled(!has_point);
	const bool path = outline->is_path();
	smooth_button->set_visible(!path); // paths: the handle type below does this and more
	{ // P4
		ScatterPath *sp = path ? Object::cast_to<ScatterPath>(outline->get_volume()) : nullptr;
		simulate_button->set_visible(sp != nullptr);
		sim_label->set_visible(sp != nullptr);
		reverse_button->set_visible(sp != nullptr);
		branch_button->set_visible(sp && sp->get_path_mode() == 1);
		// P6: bank check
		const bool check = sp && sp->has_bank_report();
		bank_label->set_visible(check);
		widen_button->set_visible(false);
		fix_spills_button->set_visible(false);
		if (check) {
			int spilling = 0;
			for (int i = 0; i < sp->get_curve()->get_point_count(); i++) {
				float f;
				int sd;
				if (sp->get_point_freeboard(i, f, sd) && f < 0.f) spilling++;
			}
			float f = 0.f, widen = 0.f;
			int side = 0;
			String t;
			Color col(0.6f, 0.95f, 0.6f);
			static const char *sides[] = { "left", "right" };
			if (outline->get_selected_bank(f, side, widen)) {
				if (f < 0.f) {
					t = String("Spills ") + String::num(-f, 2) + " m over the " + sides[side] + " bank here";
					col = Color(1.f, 0.4f, 0.35f);
				} else if (f < 0.15f) {
					t = String("Only ") + String::num(f, 2) + " m under the " + sides[side] + " bank";
					col = Color(1.f, 0.82f, 0.35f);
				} else {
					t = String("Banks hold: +") + String::num(f, 2) + " m";
				}
				if (widen > 0.f) {
					widen_button->set_text(String("Widen +") + String::num(widen, 1) + " m");
					widen_button->set_visible(true);
				}
			} else {
				t = spilling > 0 ? String::num_int64(spilling) + (spilling == 1 ? " point spills" : " points spill") + " (red numbers)" : String("Banks hold everywhere");
				col = spilling > 0 ? Color(1.f, 0.4f, 0.35f) : col;
			}
			if (!fix_message.is_empty()) t += String::utf8("  ·  ") + fix_message;
			if (bank_label->get_text() != t) bank_label->set_text(t);
			bank_label->add_theme_color_override("font_color", col);
			if (spilling > 0) {
				fix_spills_button->set_text(sp->uses_simulated_levels() ? "Fix all spills (widen)" : "Lower water level to fit");
				fix_spills_button->set_tooltip_text(sp->uses_simulated_levels() ?
								"Widen every point that spills by its suggested amount (one undo step). Simulate again afterwards to check." :
								"Without a simulation the water sits water_level above the bed: lower water_level so it stays 10 cm under the lowest bank (undoable). Or raise depth instead.");
				fix_spills_button->set_visible(true);
			} else {
				fix_message = String();
			}
		}
		if (sp) {
			simulate_button->set_text(sp->is_simulating() ? "Cancel simulation" : (sp->has_simulation() ? "Simulate again" : "Simulate river"));
			const String st = sp->get_sim_status();
			if (sim_label->get_text() != st) sim_label->set_text(st);
			sim_label->add_theme_color_override("font_color", sp->is_simulation_stale() ? Color(1.f, 0.7f, 0.35f) : Color(0.8f, 0.8f, 0.8f));
		}
	}
	handle_mode->set_visible(path);
	smooth_all_button->set_visible(path);
	const int hm = path && has_point ? outline->get_selected_handle_mode() : -1;
	handle_mode->set_disabled(hm < 0);
	if (hm >= 0 && handle_mode->get_selected_id() != hm) handle_mode->select(handle_mode->get_item_index(hm));
	point_height_label->set_visible(path);
	point_height->set_visible(path);
	ground_button->set_visible(path);
	float h = 0.f, g = 0.f;
	const bool has_height = path && has_point && outline->get_selected_height(h, g);
	point_height->set_editable(has_height);
	ground_button->set_disabled(!has_height);
	{ // P8
		float dof = 0.f;
		const bool has_depth = path && has_point && outline->get_selected_depth_offset(dof);
		point_depth_label->set_visible(path);
		point_depth->set_visible(path);
		point_depth->set_editable(has_depth);
		if (has_depth && !point_depth->get_line_edit()->has_focus()) point_depth->set_value_no_signal(std::round(dof * 100.0) / 100.0);
		const ScatterPath *spp = path ? Object::cast_to<ScatterPath>(outline->get_volume()) : nullptr;
		const bool steps = spp && spp->uses_bed_steps();
		step_mode->set_visible(steps);
		const int sm = steps && has_point ? outline->get_selected_step() : -1;
		step_mode->set_disabled(sm < 0);
		if (sm >= 0 && step_mode->get_selected_id() != sm) step_mode->select(step_mode->get_item_index(sm));
		for (int k = 0; k < 3; k++) { // a Fall point: its height and pool
			step_value_box[k]->set_visible(sm == ScatterPath::STEP_MODE_FALL);
			if (sm != ScatterPath::STEP_MODE_FALL || step_value[k]->get_line_edit()->has_focus()) continue;
			step_value[k]->set_value_no_signal(std::round(outline->get_selected_step_value(k) * 100.0) / 100.0);
		}
	}
	point_width_label->set_visible(path);
	point_width->set_visible(path);
	float wo = 0.f, wf = 0.f;
	const bool has_width = path && has_point && outline->get_selected_width(wo, wf);
	point_width->set_editable(has_width);
	if (has_width && !point_width->get_line_edit()->has_focus()) point_width->set_value_no_signal(std::round(wo * 100.0) / 100.0);
	if (has_height && !point_height->get_line_edit()->has_focus()) point_height->set_value_no_signal(std::round(h * 100.0) / 100.0);
	circle_button->set_disabled(!on);
	circle_radius->set_editable(on);
	refresh_outline_sections();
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
	return status_for(t);
}

String ScatterEditorPlugin::status_for(TerrainScatter *t) const {
	if (!t) return String();
	const PackedStringArray isolated = t->get_isolated_layer_names();
	String prefix = isolated.is_empty() ? String() : String("Isolated: ") + String(", ").join(isolated) + "  |  ";
	const std::vector<TerrainScatter *> stack = t->get_stack(); // D7: where this node sits in the stack
	if (stack.size() > 1) prefix = String::num_int64(t->get_stack_index() + 1) + "/" + String::num_int64((int64_t)stack.size()) + " '" + String(t->get_name()) + "'  |  " + prefix;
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
		cancel_button->set_disabled(!busy);
		const int64_t total = busy ? t->get_progress_total_cells() : 0;
		progress_bar->set_value(total > 0 ? (double)t->get_progress_done_cells() / (double)total : 0.0);
		progress_bar->set_modulate(busy ? Color(1, 1, 1) : Color(1, 1, 1, 0.35f));
	}
	String s = compute_status();
	if (p_force || s != last_status) {
		last_status = s;
		status_label->set_text(s);
		status_label->set_tooltip_text(s);
	}
}

void ScatterEditorPlugin::_process(double p_delta) {
	{ // P6: the progress ring of paths that simulate or shape, whatever is selected (removed once when they stop)
		const bool working = any_path_working();
		if (working || working != paths_working) update_overlays();
		paths_working = working;
	}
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
	warnings_timer -= 0.1f;
	if (warnings_timer <= 0.f) {
		warnings_timer = 0.5f;
		refresh_warnings_label();
	}
	TerrainScatter *t = get_target();
	const bool busy = t && t->is_busy();
	if (edited_volume_id != 0) {
		refresh_outline_toolbar();
		update_overlays(); // picks up inspector edits (falloff, negative, profile density) and undo/redo
	} else if (busy || busy != overlay_busy) {
		update_overlays(); // A2: progress overlay (and remove it once when the run ends)
	}
	overlay_busy = busy;
}
