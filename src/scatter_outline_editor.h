#pragma once

#include <vector>

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/undo_redo.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>

using namespace godot;

class ScatterEditorPlugin;
class ScatterVolume;

// B2: mouse-only editor for a ScatterVolume's outline, drawn over the 3D viewport. Not a Godot class: it is owned by
// ScatterEditorPlugin, which forwards viewport input and drawing to it while a ScatterVolume is selected.
//
// Bindings (the volume is not a Path3D any more, D1, so this is the only editor acting on it):
//   drag a point          move it; it follows the terrain surface under the mouse
//   Shift+click           add a point on the nearest edge
//   Alt+click a point     delete it (refused below 3 points)
//   double-click a point  toggle smooth / sharp
//   drag a tangent knob   bend the curve at the selected (smooth) point; both sides stay mirrored
//   drag the centre       move the whole shape
//   drag the radius knob  resize; Ctrl+wheel over the shape does the same in steps
//   Esc / right-click     cancel the running drag
// Every edit is one undo step (EditorUndoRedoManager).
class ScatterOutlineEditor {
public:
	enum HitKind { HIT_NONE, HIT_POINT, HIT_CENTER, HIT_RADIUS, HIT_TANGENT_IN, HIT_TANGENT_OUT };

	explicit ScatterOutlineEditor(ScatterEditorPlugin *p_plugin) : plugin(p_plugin) {}

	void set_volume(ScatterVolume *p_volume);
	ScatterVolume *get_volume() const;
	void set_enabled(bool p_enabled);
	bool is_enabled() const { return enabled; }

	// Returns an EditorPlugin::AfterGUIInput value.
	int32_t gui_input(Camera3D *p_camera, const Ref<InputEvent> &p_event);
	void draw(Control *p_overlay, Camera3D *p_camera);
	void tick(double p_delta);

	int get_selected_point() const { return selected; }
	bool selected_is_smooth() const;
	// Toolbar actions. Each is one undo step.
	void toggle_smooth_selected();
	void delete_selected();
	void reset_to_circle(float p_radius);

private:
	ScatterEditorPlugin *plugin = nullptr;
	uint64_t volume_id = 0; // never a raw pointer: the node can be freed while selected
	bool enabled = true;

	HitKind hover_kind = HIT_NONE;
	int hover_index = -1;
	int selected = -1;

	bool dragging = false;
	HitKind drag_kind = HIT_NONE;
	int drag_index = -1;
	Array drag_before;
	Vector3 drag_start_hit;
	std::vector<Vector3> drag_start_world; // world positions of all points when the drag started
	std::vector<Vector3> drag_start_in, drag_start_out; // local handles
	Vector2 drag_centre; // world XZ
	float drag_start_radius = 1.f;

	String message; // shown in the viewport hint for a few seconds (e.g. "needs at least 3 points")
	float message_timer = 0.f;

	// geometry helpers
	float draped_y(float p_x, float p_z, float p_fallback) const;
	bool ray_hit(Camera3D *p_camera, const Vector2 &p_mouse, Vector3 &r_hit) const;
	void centre_and_radius(Vector2 &r_centre, float &r_radius) const;
	Vector3 centre_world() const;
	Vector3 radius_world() const;
	HitKind pick(Camera3D *p_camera, const Vector2 &p_mouse, int &r_index) const;
	bool mouse_inside_shape(Camera3D *p_camera, const Vector2 &p_mouse) const;
	bool point_is_smooth(int p_index) const;
	// D1: world position of the in / out tangent knob of point p_index, draped like the points. False for a sharp point.
	bool tangent_world(int p_index, bool p_out, Vector3 &r_world) const;

	// editing
	void begin_drag(HitKind p_kind, int p_index, const Vector3 &p_hit);
	void update_drag(const Vector3 &p_hit);
	void end_drag(bool p_commit);
	void insert_point(const Vector3 &p_hit);
	void delete_point(int p_index);
	void toggle_smooth(int p_index);
	void scale_about_centre(float p_factor);
	void commit(const String &p_name, const Array &p_before, const Array &p_after, UndoRedo::MergeMode p_merge = UndoRedo::MERGE_DISABLE);
	void set_message(const String &p_text);
	void redraw() const;
};
