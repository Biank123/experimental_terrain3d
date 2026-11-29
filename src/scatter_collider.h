#pragma once

#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include "core/collision_stream.h"
#include "scatter_resources.h"

using namespace godot;

class TerrainScatter;

// C1: collision for Terrain3D instances (the ones painted by hand and the ones TerrainScatter places).
//
// Terrain3D draws its instances on the GPU, so the physics engine knows nothing about them. This node reads the instance
// transforms Terrain3D already stores in its region data and builds static physics bodies directly on the PhysicsServer (no scene
// nodes) for the 32 m cells around a follow target (the player or the camera). Cells that fall out of range are freed again.
// One shape is shared by all instances of a mesh with nearly the same scale, and one static body holds all shapes of a cell.
class ScatterCollider : public Node3D {
	GDCLASS(ScatterCollider, Node3D);

private:
	// One CollisionShape3D read from a scene ("From scene"). xf is relative to the instance origin (the mesh Terrain3D draws),
	// before the instance's own scale, and may contain the scene's own rotation and scale.
	struct SubShape {
		int kind = 0; // 0 box, 1 sphere, 2 capsule, 3 cylinder, 4 convex, 6 concave (trimesh)
		Transform3D xf;
		Vector3 size; // box: full size
		float radius = 0.5f, height = 2.f;
		PackedVector3Array points; // convex points, or concave faces (3 per triangle)
		bool backface = false;
	};
	// A physics shape made from a SubShape at one quantized instance scale.
	struct SceneShape {
		RID rid;
		Basis rot; // rotation of the shape relative to the instance's rotation
		int kind = 0; // sc::ShapeKind for the debug wireframe
		Vector3 dims; // debug wireframe size
		Vector3 dbg_center; // convex/concave: centre of the debug box relative to the shape origin
	};
	// Shape settings of one mesh id (copied from a ScatterCollisionShape so the physics code never touches resources).
	struct Cfg {
		int type = 4; // 0 box, 1 sphere, 2 capsule, 3 cylinder, 4 convex from mesh, 5 from scene
		Vector3 size = Vector3(1, 1, 1);
		float radius = 0.5f;
		float height = 2.f;
		Vector3 offset;
		bool simplify = true;
		// convex from mesh, fetched lazily from the Terrain3D mesh asset
		bool mesh_tried = false;
		PackedVector3Array hull; // convex hull points in mesh space (empty = could not be built)
		Vector3 hull_center, hull_half; // bounds of the hull (debug drawing)
		Vector3 aabb_center, aabb_half; // bounds of the mesh: used as a box when no hull could be built
		bool have_aabb = false;
		// from scene
		Ref<PackedScene> scene; // set on the resource; null = the Terrain3D mesh asset's scene_file
		bool scene_tried = false;
		std::vector<SubShape> subs;
	};
	struct ShapeKey {
		int mesh, qx, qy, qz;
		int sub = 0; // from scene: index of the sub-shape + 1
		bool operator<(const ShapeKey &o) const {
			if (mesh != o.mesh) return mesh < o.mesh;
			if (sub != o.sub) return sub < o.sub;
			if (qx != o.qx) return qx < o.qx;
			if (qy != o.qy) return qy < o.qy;
			return qz < o.qz;
		}
	};
	struct CellBody {
		RID body;
		int shapes = 0;
		std::vector<float> lines; // world-space debug wireframe, only filled while debug_draw is on
	};

	bool enabled = true;
	NodePath terrain_path;
	NodePath scatter_path;
	NodePath follow_target;
	Array shapes = Array(); // Array of ScatterCollisionEntry
	float stream_radius = 80.f;
	float stream_hysteresis = 16.f;
	float apply_budget_ms = 1.f;
	float update_interval = 0.25f;
	int collision_layer = 1;
	int collision_mask = 0;
	float scale_step = 0.05f;
	bool initial_burst = true;
	bool run_in_editor = false;
	bool debug_draw = false;
	bool debug_log = false;

	std::map<int, Cfg> cfgs; // mesh id -> shape
	std::string cfg_signature;
	bool cfg_dirty = true;
	bool cells_dirty = false; // instances changed (a scatter finished): rebuild the loaded cells
	std::map<ShapeKey, RID> shape_cache;
	std::map<ShapeKey, SceneShape> scene_shape_cache;
	std::map<std::pair<int, int>, CellBody> cells;
	std::deque<std::pair<int, int>> to_load;
	bool burst_next = true; // the next load is done without the time budget, so nobody falls through the ground at start
	float plan_timer = 0.f;
	int last_region_size = 0;
	float last_vertex_spacing = 0.f;
	std::set<uint64_t> watched_ids;
	std::vector<Ref<Resource>> watched;
	uint64_t connected_scatter_id = 0;
	std::set<std::string> warned;
	int64_t total_shapes = 0;

	MeshInstance3D *debug_mi = nullptr;
	bool debug_dirty = false;
	float debug_timer = 0.f;

	Node *find_terrain() const;
	TerrainScatter *find_scatter() const;
	bool get_follow_position(Vector3 &r_pos) const;
	void watch(const Ref<Resource> &p_res);
	void clear_watchers();
	void gather_configs();
	void on_config_changed() { cfg_dirty = true; }
	void on_scatter_finished(int64_t, double) { cells_dirty = true; }
	void fetch_mesh_shape(int p_mesh_id, Cfg &r_cfg, Object *p_terrain);
	void fetch_scene_shapes(int p_mesh_id, Cfg &r_cfg, Object *p_terrain);
	const SceneShape *get_scene_shape(int p_mesh_id, const Cfg &p_cfg, int p_sub, int qx, int qy, int qz);
	RID get_shape(int p_mesh_id, Cfg &r_cfg, int qx, int qy, int qz, Object *p_terrain, int &r_kind, Vector3 &r_dims);
	void build_cell(int cx, int cz, Object *p_data, Object *p_terrain, int p_region_size, float p_vertex_spacing, const RID &p_space);
	void free_cell_body(CellBody &p_cell);
	void free_cells();
	void free_all();
	void update_debug_mesh();
	void warn_once(const std::string &p_key, const String &p_text);

protected:
	static void _bind_methods();
	void _notification(int p_what);

public:
	void _process(double p_delta) override;
	PackedStringArray _get_configuration_warnings() const override;

	void set_enabled(bool v) { enabled = v; if (!v) free_all(); update_configuration_warnings(); }
	bool get_enabled() const { return enabled; }
	void set_terrain_path(const NodePath &p) { terrain_path = p; free_all(); cfg_dirty = true; update_configuration_warnings(); }
	NodePath get_terrain_path() const { return terrain_path; }
	void set_scatter_path(const NodePath &p) { scatter_path = p; cfg_dirty = true; connected_scatter_id = 0; update_configuration_warnings(); }
	NodePath get_scatter_path() const { return scatter_path; }
	void set_follow_target(const NodePath &p) { follow_target = p; }
	NodePath get_follow_target() const { return follow_target; }
	void set_shapes(const Array &v) { shapes = v; cfg_dirty = true; update_configuration_warnings(); }
	Array get_shapes() const { return shapes; }
	void set_stream_radius(float v) { stream_radius = v < 8.f ? 8.f : v; }
	float get_stream_radius() const { return stream_radius; }
	void set_stream_hysteresis(float v) { stream_hysteresis = v < 0.f ? 0.f : v; }
	float get_stream_hysteresis() const { return stream_hysteresis; }
	void set_apply_budget_ms(float v) { apply_budget_ms = v < 0.1f ? 0.1f : v; }
	float get_apply_budget_ms() const { return apply_budget_ms; }
	void set_update_interval(float v) { update_interval = v < 0.02f ? 0.02f : v; }
	float get_update_interval() const { return update_interval; }
	void set_collision_layer(int v) { collision_layer = v; cells_dirty = true; }
	int get_collision_layer() const { return collision_layer; }
	void set_collision_mask(int v) { collision_mask = v; cells_dirty = true; }
	int get_collision_mask() const { return collision_mask; }
	void set_scale_step(float v) { scale_step = v < 0.01f ? 0.01f : v; free_all(); }
	float get_scale_step() const { return scale_step; }
	void set_initial_burst(bool v) { initial_burst = v; }
	bool get_initial_burst() const { return initial_burst; }
	void set_run_in_editor(bool v) { run_in_editor = v; if (!v) free_all(); }
	bool get_run_in_editor() const { return run_in_editor; }
	void set_debug_draw(bool v) { debug_draw = v; cells_dirty = true; debug_dirty = true; }
	bool get_debug_draw() const { return debug_draw; }
	void set_debug_log(bool v) { debug_log = v; }
	bool get_debug_log() const { return debug_log; }
	Callable get_btn_rebuild() const { return Callable(const_cast<ScatterCollider *>(this), "rebuild"); } // inspector button (tool-button property)

	// Throws away all bodies and shapes; they are rebuilt around the follow target on the next frames.
	void rebuild();
	int get_loaded_cell_count() const { return (int)cells.size(); }
	int get_body_count() const;
	int get_shape_count() const { return (int)total_shapes; }
	int get_cached_shape_count() const { return (int)(shape_cache.size() + scene_shape_cache.size()); }

	ScatterCollider() {}
	~ScatterCollider();
};
