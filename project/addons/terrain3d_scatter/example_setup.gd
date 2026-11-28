@tool
extends Node
## Example: build a profile in code. You can also create the same resources in the inspector
## (New Resource -> ScatterProfile, then add ScatterLayer entries).
##
## Mesh IDs are the slot numbers of your Terrain3D mesh assets (Terrain3D > Assets > Meshes).

func make_profile() -> ScatterProfile:
	var rocks := ScatterLayer.new()
	rocks.layer_name = "rocks"
	rocks.priority = 30
	rocks.mesh_ids = PackedInt32Array([2, 3])        # two variants
	rocks.density = 0.004
	rocks.min_spacing = 5.0
	rocks.footprint_radius = 1.5             # or: rocks.footprint_from_mesh = true (reads the size from the mesh)
	rocks.scale_min = 0.7
	rocks.scale_max = 2.2
	rocks.sink_depth = 0.25
	rocks.align_to_normal = 0.8
	rocks.slope_max_degrees = 60.0

	var trees := ScatterLayer.new()
	trees.layer_name = "trees"
	trees.priority = 20
	trees.mesh_ids = PackedInt32Array([1])
	trees.density = 0.01
	trees.min_spacing = 4.0
	trees.footprint_radius = 1.2
	trees.slope_max_degrees = 30.0
	trees.noise_enabled = true               # forest patches
	trees.noise_frequency = 0.01
	trees.noise_threshold = 0.5
	var t_vs_rocks := ScatterAvoidRule.new()
	t_vs_rocks.layer_name = "rocks"
	t_vs_rocks.distance = 0.5
	trees.avoid = [t_vs_rocks]

	var grass := ScatterLayer.new()
	grass.layer_name = "grass"
	grass.priority = 0
	grass.mesh_ids = PackedInt32Array([0])
	grass.density = 3.0
	grass.footprint_radius = 0.05
	grass.use_exclusion_raster = true        # O(1) overlap lookups for dense layers
	grass.raster_resolution = 0.25
	grass.scale_min = 0.7
	grass.scale_max = 1.3
	grass.slope_max_degrees = 40.0
	grass.color_variation = 0.25
	var g_vs_rocks := ScatterAvoidRule.new()
	g_vs_rocks.layer_name = "rocks"
	g_vs_rocks.distance = 0.15               # overlap offset in metres: > 0 extra gap, 0 just no overlap, < 0 allows overlap
	var g_vs_trees := ScatterAvoidRule.new()
	g_vs_trees.layer_name = "trees"
	g_vs_trees.distance = 0.3
	grass.avoid = [g_vs_rocks, g_vs_trees]

	var profile := ScatterProfile.new()
	profile.global_seed = 1337
	profile.layers = [rocks, trees, grass]
	return profile


## Volumes: add a ScatterVolume as a child of the TerrainScatter node, then edit its curve in the viewport.
func add_forest_volume(scatter: Node, forest_profile: ScatterProfile) -> ScatterVolume:
	var vol := ScatterVolume.new()
	vol.name = "Forest"
	vol.profile = forest_profile      # or leave null to use the TerrainScatter's profile
	vol.edge_falloff = 8.0
	scatter.add_child(vol)
	vol.owner = scatter.owner
	return vol
