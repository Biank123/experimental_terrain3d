# Terrain3D Scatter

Fast procedural scattering for Terrain3D (built and checked against Godot 4.7.2 and Terrain3D v1.1.0), written in C++ (GDExtension).
Reads Terrain3D's height/control maps directly (no raycasts), generates per 32 m cell on worker threads,
and writes into Terrain3D's own instancer storage, so results are culled, LOD'd and saved with the terrain.

## Build
```
git clone --depth 1 https://github.com/godotengine/godot-cpp.git
# pick ONE platform: linux, windows or macos
scons platform=linux target=template_debug   api_version=4.7
scons platform=linux target=template_release api_version=4.7
```
Copy `project/addons/terrain3d_scatter` into your project's `addons/` (next to `terrain_3d`).

## Use
0. **Quick start (B1):** add a `TerrainScatter` node to a scene that contains a Terrain3D. It sets itself up: `terrain_path` points at the first Terrain3D, and a starter profile is assigned with three layers: **Trees** (min spacing 4 m), **Rocks** (sparse, sunk 0.2 m, aligned to the ground, avoid the trees) and **Grass** (dense, exclusion raster on, avoids both). Meshes are guessed from the terrain's mesh names (tree/pine/oak…, rock/stone…, grass…); a layer no name matches takes the next unused mesh, so something shows at once. A 10 m circle `ScatterVolume` is added where the editor camera looks at the terrain (otherwise at the node's origin if that is over the terrain, otherwise in the middle of the first region), and it is selected so its handles show right away. It happens once, as one undoable action (Ctrl+Z). Only freshly added nodes are set up; scenes you open are never changed. Layers left without a mesh (too few mesh assets) are named in a warning and in the toolbar; pick their meshes in `mesh_ids`. **Reset to defaults:** press `reset_to_defaults_now` to re-detect the terrain, replace the profile with the starter profile and reset the node's settings (volumes are kept; undoable).
1. Add a `TerrainScatter` node, set `terrain_path` to your Terrain3D node (done for you when the node is new).
2. Create a `ScatterProfile` with `ScatterLayer`s (see `example_setup.gd`).
   `mesh_ids` are Terrain3D mesh asset slots. **Mesh IDs used by a layer are owned by the scatter**: their cells
   are rewritten on every scatter, so don't hand-paint those IDs.
3. Press `scatter_all_now`. With `auto_update` on, the scatter now updates live: editing any profile, layer or avoid-rule
   value (on the node's profile or on a volume's own profile) re-scatters everything under the volumes within about
   150 ms, and sculpting/painting terrain re-scatters only nearby cells.
4. Save the terrain (Terrain3D data). Scatter results are stored in region data; the game needs no scatter node
   unless you want runtime generation (`scatter_on_ready`).

## Volumes (limit where it scatters)
Add `ScatterVolume` nodes as **children of the TerrainScatter node** (recommended). A volume placed anywhere else in the scene also works: it is used by the first TerrainScatter in the scene, and shows a warning icon telling you so. A volume with no TerrainScatter in the scene shows a warning icon and does nothing. You edit the closed outline in the viewport (see B2 below)
with Godot's normal curve gizmo (shape is always treated as closed, in world XZ).
- No volumes: **nothing is scattered** (a warning is printed). To scatter the whole terrain on purpose, tick `whole_terrain_without_volumes` on the TerrainScatter node.
- Positive volumes: scatter only inside the shape. Each can carry its own `profile`; empty = the node's profile.
  `edge_falloff` (metres) thins density toward the border so patches don't end in a hard line.
- `negative` volumes cut holes (only used together with a positive volume, or with `whole_terrain_without_volumes`) (clearings, paths, buildings). Hard edge.
- Cells outside every volume are skipped entirely, so cost follows the volume's area, not the terrain's.
- Moving, reshaping or toggling a volume re-scatters its old and new footprint only (debounced).
- Several volumes overlapping the same cell are merged before writing, so they can share mesh IDs.
- Limits: overlap `avoid` rules work within one volume's profile, not across different volumes. Deleting a volume
  node in the editor clears its footprint (see below); at runtime, or after reloading the editor, use `clear_area()` / `clear_all()`.

## Rules
- Higher `priority` is placed first. A layer may `avoid` or be attracted to (`attract`) only higher-priority layers (ScatterAvoidRule, ScatterAttractRule).
- Dense layers (grass): enable `use_exclusion_raster`.

## Keeping objects apart (avoid rules, B5a)
Example: no grass inside big rocks.
1. Give the rock layer a **higher `priority`** than the grass layer (big things first).
2. Make the rock layer's footprint match the rock: set `footprint_radius` (about half the rock's width) or tick **`footprint_from_mesh`** to read it from the mesh's bounding box (the widest of its `mesh_ids`; `footprint_radius` is then ignored).
3. On the grass layer, add an entry to `avoid`. In the new rule, pick the rock layer from the **`layer_name` dropdown** (it lists only layers the grass may avoid, and follows renames and priority changes; you can still type a name).
4. Set the rule's **`distance`**, the overlap offset in metres: `0` = footprints just don't overlap, above 0 keeps an extra gap, **below 0 lets the grass overlap the rock's edge by that much** (a far negative value switches the rule off). Footprints scale with each instance, so a 2x rock keeps 2x the clearance.
5. For dense layers like grass, turn on `use_exclusion_raster` (fast lookups; slightly less exact at edges, `raster_resolution` trades speed for precision).
The rules only see what the scatter places in the same profile; objects you painted by hand with the Terrain3D tool are not avoided.

Without the dropdown (a rule inside a layer that is not in any profile yet) `layer_name` is a plain text box.

## Terrain changes: mounds, dips and protect areas (F1, D5)
Example: rocks sit on small mounds, grass grows on the mounds' slopes.
1. On the rock layer, open **Terrain** and set **`terrain_influence`** to a new ScatterTerrainInfluence: `type` Mound, `height` 0.3 m, `offset` 0.15 m, `falloff` 1 m (all scaled with each rock).
   - `shape` **Object outline** (default): the mound follows the rock's own shape at ground level (read once per mesh from its lowest `outline_height`), turned and scaled with each instance. `offset` is how far beyond that outline it stays at full height. **Circle** uses the layer's footprint instead.
   - **Randomness** group: `height_random` and `size_random` vary each mound, `noise_amount` / `noise_scale` make the edge irregular, `bumpiness` roughens the top. All fixed per instance, so nothing flickers.
2. The terrain rises around every rock as soon as the layer re-scatters. Layers placed after the rocks (lower priority) stand on the mounds; the rock itself is placed on the ground without its own mound, so it looks bedded in.
3. **Protect hand-made terrain:** add a ScatterVolume, set **`mode`** to **Protect terrain** (blue outline). No TerrainScatter on this terrain changes the ground inside it, wherever the volume sits in the scene; `feather` fades the protection in over a few metres inside the edge. It still scatters inside unless `also_block_scatter` is on.

4. **More shapes (D6):** `type` **Flatten** levels the ground to where the object stands (huts, boulders on slopes; `height` is the strength 0..1), **Sink** lowers only inside the outline (no rim). `profile_curve` shapes the slope (empty = smooth). `instance_position` **On top** stands the object on its own mound instead of bedding it in. Layers placed after it now also lean with the mounds (`align_to_normal` and the slope filters see them).
5. **Ground paint (D2):** set the layer's **`ground_paint`** to a new ScatterGroundPaint and pick up to 4 `textures` (leaf, dirt, moss) with `texture_weights`. They are painted as Terrain3D's overlay around every instance in noisy patches (`mix_scale`), following the object outline plus `offset`, fading over `falloff`, at `strength`. Your base texture stays underneath. `clear_other_paint` keeps other layers' paint off the ground under this object (no leaves under a boulder). A later layer with **`see_ground_paint`** on can use the paint in its texture filters (mushrooms only on leaf litter).

How it stays non-destructive: each node remembers only what it **added** (a height delta per 32 px cell, saved as `scatter_terrain_delta_<id>.dat` next to the terrain data). Terrain3D's heights = your terrain + every node's delta. So:
- moving a volume, removing the layer or emptying `terrain_influence` takes the old mound back out exactly;
- deleting (or cutting) a volume or path takes back everything it caused at once: carve, mounds, paint and instances. As a safety net the node also checks every second that each stored change still belongs to a volume or path, and takes back any that doesn't;
- what you sculpt by hand afterwards stays: it becomes part of your terrain, and the mounds are re-applied on top of it;
- **Scatter all** and **Clear all** include the terrain changes in their Ctrl+Z step; deleting the node takes its changes out;
- with several TerrainScatter nodes, each starts from your terrain plus the changes of the nodes **above** it in the Scene dock, and a change cascades to the nodes below.

Autoshaded ground: painted pixels leave Terrain3D's autoshader automatically, taking the texture the autoshader showed there as their base, so the paint shows without unpainting by hand; when the paint goes, the autoshader comes back.

Paint works the same way: the node remembers what each pixel held before it painted (`scatter_terrain_paint_<id>.dat`) and puts it back when the paint moves or goes away; a pixel you paint over by hand afterwards is yours and stays.

On the TerrainScatter node (**Terrain changes** group): `terrain_changes` off takes all of this node's changes out; **bake_terrain_changes_now** keeps the terrain as it is and forgets the record (the mounds become part of your terrain, `terrain_changes` turns off; Ctrl+Z undoes it).

Terrain changes are made in the editor only; a running game uses the terrain as saved. Old scenes: a volume with `negative = true` loads as `mode` Hole.

## Roads and rivers (D3)
1. Add a **ScatterPath** as a child of the TerrainScatter (Add Child Node → ScatterPath). It starts as a 20 m straight line.
2. Draw it like a volume: drag points, **Shift+click** near the line to add a point, **Shift+click past an end** to extend it, Alt+click to delete, drag the centre to move it all. The viewport shows the centre line and both edges (orange road, blue river). **Handles (P2):** a path is a smooth curve: select a point to see its two yellow handles (the neighbours' handles show faintly). Handles are free in 3D: drag one to bend the path (it moves on its own height, so it doesn't jump on slopes), **Shift+drag** to tilt it up or down (the slope of the curve there), **Ctrl+drag** to put it on the ground. The **Path tools** panel's **Handles** list sets the selected point's type: *Auto* (smooth, follows the neighbouring points; the default for new points), *Aligned* (your handles, kept in line), *Free* (each side on its own), *Sharp* (a corner). Dragging an Auto handle makes it Aligned; double-click a point for Sharp/Auto; **Smooth all** makes every point Auto (use it on paths made before this, which start sharp). With `height_mode` *Follow curve* a dragged point slides at its own height; hold Ctrl to drop it onto the ground.
3. Pick **`path_mode`**: Road (flat, follows the terrain smoothed) or River (`depth` 1.5 m, `downhill` on: draw it from the spring to the mouth). Then `width`, `shoulder_width`, optional `bank_curve` (channel profile) and `width_curve` (wider downstream).
4. **Banks (P5):** on steep ground a path no longer cuts a deep trench with vertical walls. `max_cut` (3 m) keeps the smoothed centre within that of the ground below it (with *Follow terrain smoothed*), so a river on a hillside becomes rapids that follow the slope. `bank_angle` (40°, the angle loose ground rests at; 0 = off) widens the shoulder wherever the height difference is large, so cuts are laid back and embankments spread out, never steeper than that. `steep_narrowing` (0.5 for rivers) makes the path narrower on steep stretches. These are on by default, so existing paths change on their next update (Ctrl+Z on that update, or set `max_cut` high and `bank_angle` 0, for the old look).
   **Height:** `height_mode` *Follow terrain smoothed* averages your terrain over `smoothing_length`; *Follow curve* uses the points' own height (ramps, embankments, cuttings). Set a point's height in the viewport: select it, then drag the **arrow knob** above it up or down (hold Shift for fine steps), or **Alt+wheel** over the point (0.1 m a step, Shift+Alt+wheel 1 m). To type an exact value, use the **Height** field in the Path tools panel (the path surface's world Y); **To ground** puts the point back on the terrain. Changing a height switches the path to *Follow curve* (in the same undo step). In *Follow curve*, moving points, the whole path or adding a point keeps the heights (a new point takes the curve's height where it is added). The viewport then draws the path at its own height, with a thin line from each point to the ground and the selected point's height over ground.
   **Width per point:** the selected point also has a round **width knob** on the path's edge. Drag it in or out, or **Ctrl+wheel** over the point (0.1 m a step, Shift 1 m), or type into the **Width ±** field in the Path tools panel. It is an offset in metres on top of `width` x `width_curve`, blended smoothly to the next points (stored in `point_width_offsets`). **Width variation** group: `width_random_min` / `width_random_max` (metres, may be negative) let the width drift along the path, changing about every `width_random_scale` metres; `width_random_seed` picks another pattern. The viewport edges show the result.
5. **Paint:** `center_textures` on the flat part, `shoulder_textures` beside it (thumbnail pickers). Blending: `center_falloff` (how soft the edge is), `edge_noise` + `edge_noise_scale` (how far and how long the edge wobbles), `blend_noise` (strength varies so the ground shows through), `paint_strength` / `shoulder_strength`, `mix_scale` (patch size with several textures).
6. **Scatter:** layers avoid the path by default (nothing on it, thinner and smaller toward it: the path's `clearance`, `edge_density`, `edge_scale`). Per layer **`path_rule`** (Filters): Ignore paths, Only on paths (pebbles on a river bed), Near paths within `path_distance` (reeds along a river).

7. **Road and water meshes (E1):** set **`mesh_type`** (Mesh group) to *Road surface* or *Water surface*. The mesh is built from the carved terrain after every scatter run, so it fits the trench and follows your sculpting: a road ribbon over the flat width (`mesh_extra_width` beyond it, `mesh_offset` above the ground), or a flat water surface `water_level` above the river bed that reaches out under the banks. Assign `mesh_material`, or leave it empty: roads get a plain grey material, water gets the addon's **river shader** (`addons/terrain3d_scatter/materials/river_water.tres`). It absorbs light with depth (clear in the shallows, green-blue and dark in deep water), refracts the bed, reflects the sky at grazing angles (Fresnel), and has two wave layers flowing downstream (faster in the middle), foam in shallow water and caustics on the bed. Draw rivers from the spring to the mouth so they flow the right way, or set `water_flow_direction` to Upstream. **Per river (P3, "Water" group, shown for Water surface):** `preset` (Material = the material's colour; Clear stream, Turquoise (glacial), Green river, Dark forest creek, Muddy; Custom unlocks `absorption`, `scatter_color`, `turbidity`), `flow_direction`, and multipliers where 1 = the material's value: `flow_speed`, `wave_strength`, `wave_size`, `foam`, `rapids`, `refraction`, `reflectivity`, `caustics`, `shore_softness`, plus `flow_turn` (degrees, a cross-current). They go to the shader as instance uniforms, so every river can look different with one shared material. Steep stretches turn into rapids (faster, choppier, whitewater) and very steep ones into waterfalls (white streaks along the flow); the material's `rapids_foam`, `steep_speedup` and `waterfall_steepness` tune that. Tune it in the material (`absorption`, `scatter_color`, `turbidity` for muddy water, `flow_speed`, foam and caustics); duplicate it for different rivers. It needs the Forward+ or Mobile renderer. UV x runs across, y along in `uv_scale` metre repeats, UV2 is in metres and vertex alpha fades to the edges, for your own shaders. `mesh_spacing` and `mesh_cross_segments` set the resolution; `rebuild_mesh_now` rebuilds by hand. The mesh is saved with the scene, so the game shows it without rebuilding. One path = one mesh (a road over a river needs two paths, as for the ford).

8. **Simulate river (P4):** select a river path and press **Simulate river** in the Path tools panel (or press `sim_simulate_now` in the Simulation group). It sets `mesh_type` to Water surface if needed, then simulates how water flows down the carved channel: a 2D shallow-water simulation on a grid around the river, in the background (the panel shows progress; press again to cancel). When it settles, the water mesh is built from the result: pools where the channel is wide or flat, shallow fast water on slopes, slower water at the banks and in bends, foam where the water is fast or swirling, and the waves follow the simulated current. `sim_discharge` is how much water flows in at the first point (m³/s; 0 = from the channel's size), `sim_resolution` the cell size (0 = the terrain's), `sim_corridor` how far beside the banks is simulated, `sim_max_time` the most simulated seconds. Water that leaves the corridor is overflow: red marks in the viewport and a warning say where and how much (deepen or widen the river, or lower the discharge). **Containing it (bank check, P6):** while a river with a water mesh is selected, every point shows its *freeboard*, how far the water stays below the lower of its two banks: green `+0.40 m`, yellow (under 15 cm), red `spills 0.30 m`; small red / yellow ticks along the banks mark exactly where. It uses the simulated water when there is a current simulation, otherwise the fixed level, so you can check the shape before simulating. Select a red point: the Path tools panel says which bank it spills over and offers **Widen +x m** (adds to that point's width; a wider channel carries the same water lower, estimated with Manning's rule, so it lands about 15 cm under the banks). **Fix all spills** does that for every red point in one undo step; simulate again to check. Other ways to contain it: more `depth`, lowering that stretch (point height with Follow curve), or less `sim_discharge`. Without a simulation the water always sits `water_level` above the bed, so there the fix is **Lower water level to fit** (or more depth). The result is saved with the scene. When you change the path or the terrain under it, the old water stays and the path warns that the simulation is out of date (or re-runs by itself with `sim_resimulate_on_change`). `sim_clear_now` goes back to the fixed-level water. The simulation never changes the terrain. **Confluences:** rivers whose corridors touch (same TerrainScatter) are simulated together on one grid, whichever one you press Simulate on: each spring adds its own `sim_discharge`, a river whose mouth lies in another river has no outlet of its own and flows into it, so below the confluence the bigger river carries both. Each river keeps its own water mesh (the part of the surface nearest to it) and its own Water look; where they meet both meshes use the same heights and normals, so the join is seamless. One undo step for all of them.

9. **Shape river (P7):** draw a rough river with a few points from the spring to the mouth, set `path_mode` River and press **Shape river** in the Path tools panel. It replaces the points with a natural course (one undo step):
   - **your line, through your points**: points you add or move are pinned automatically (`shape_pin_edited_points`, purple ring) and stay exactly where they are; the course between them follows your line (`shape_follow_valley` 0). Turn `shape_follow_valley` up (0..1) to let it slide toward the valley floor within `shape_search_width` instead (it reads the terrain without this river's own trench);
   - **downhill**: water flows from the first point. If you drew it from the low end, Shape flips it (or press **Reverse**). Where your course has to climb, it raises `max_cut` just enough for a gorge through the rise (at most 25 m; `bank_angle` lays its walls back) and says how deep; beyond that it warns you to move the pins, because the water would pond behind the rise and spill;
   - **sized for the water**: from `sim_discharge` (0 = from the current width and water_level), the width follows Lacey's rule (4.8 x the square root of the discharge: 3 m³/s is about 8 m) and the water depth Manning's equation for the local slope, so steep stretches come out shallow and fast, flat ones deep and slow. It sets `width`, `water_level`, `depth` (= water + `shape_freeboard`) and `sim_discharge`;
   - **meanders** where the slope is under about 2 %, about 11 channel widths per bend, only as far as the ground beside it stays low (`shape_meander`, `shape_seed` for another pattern), with deeper pools on the outside of bends and shallow riffles between (point depths);
   - **points** a quarter bend apart (fewer on straights), Auto handles. **Pinned** points stay exactly where they are and the river goes through them;
   - then, with `shape_fit_iterations` (3), it **simulates and widens** what spills, round after round, until the water stays in the channel (each widening is its own undo step). **Stop shaping** cancels.
   - **gentle rivers** (`shape_max_slope`, off by default; try 3 %): real rivers fall gently, and the simulation needs gentle water. Between your pins, the course takes the way of least resistance (a search over the terrain that avoids slopes steeper than this, avoids climbing, stays near your line within `shape_search_width` (0 = at least 60 m) and turns in broad sweeps), so a line drawn straight down a hillside becomes a river that swings across it. The drop that is left becomes **pool and drop**: reaches no steeper than `shape_max_slope`, with short falls of up to `shape_max_fall` (2 m) between them, at sharp points; the river is set to `height_mode` Follow curve with that profile in its points. 0 turns this off.
   One discharge for the whole river (no tributaries), one channel (no braids), and it never digs a valley that isn't there: if the ground rises along the course it warns and cuts through (`max_cut` still applies).
   **Per point (P8):** **Depth ±** in the panel deepens (a pool) or shallows (a riffle) the channel at the selected point, blended to its neighbours; the water level stays the same. **Pin** keeps a point where it is when shaping (purple ring).

10. **Direction and feedback (P6):** white chevrons along the centre line show which way the path runs (for rivers: which way the water flows, `water_flow_direction` included); rivers also show **spring** and **mouth** at their ends. **Reverse** in the Path tools panel flips a path. While you drag points, handles, the height or the width knob, the road or water mesh follows right away (a quick preview, about 8 times a second; the exact mesh replaces it once the channel is carved). Simulated water stays as simulated until you simulate again. **Simulate river** and **sim_clear_now** are undo steps: Ctrl+Z brings back the previous water.

11. **River networks (a main river with branches):** where two rivers overlap their channels merge (the deeper cut wins), so a tributary runs into the main channel instead of filling it in; a road over a river still wins (a ford). Press **Add branch** in the Path tools panel (on a river, with a point selected where it should join): a new river is added **under it in the Scene dock**, ending on it (that end is pinned). Any river you put under another river in the Scene dock is a branch too. Dragging a branch's last point near its main river snaps it onto the centre line. A network is simulated as one (Simulate on any of its rivers), the branches flow into the main river, and the simulated water is **one mesh** drawn by the main river with its Water look; the branches show none of their own. Without a simulation, a branch's water stops at the main river's edge. Branches move with their main river (they are its children).

It all goes through the terrain changes: moving or deleting the path heals the trench and restores the textures, sculpting beside it stays, objects stand on the carved ground, and Scatter all / Clear all include it in their undo step. Paths apply in Scene dock order; where two overlap, the later one wins (road over river = ford). A path of a TerrainScatter higher in the Scene dock is avoided by the nodes below it. Road and water meshes are built in (step 7); `get_cross_section_at(offset)` is there for tools that add more (kerbs, bridges).

## Variants from one scene (D8)
Example: five rocks modelled side by side in `rocks.glb`.
1. On the layer, set **`variant_source`** to that scene and press **Import variants** right under it.
2. Every direct child of the scene's root that holds a mesh becomes one Terrain3D mesh asset, saved as `rocks_variants/<child>.scn` next to the source, with a thumbnail. Their IDs are added to `mesh_ids` (other IDs you had stay in front).
3. Children named `_something` are skipped. All meshes inside a child are merged into one variant (rotation and scale kept, the side-by-side position dropped). Meshes named `..._LOD0` to `..._LOD3` inside a child become that variant's LODs. Collision shapes inside a child are copied too, so collision **From scene** (C1) works per variant.
4. After editing the source, press **Import variants** again: variants are rebuilt in place (same IDs, so nothing moves), new children are added, and for children you deleted you get a dialog: **Remove them** (clears that Terrain3D mesh asset and all its instances) or **Keep them**.
5. **`variant_weights`**: one number per `mesh_ids` entry, for example `[3, 1, 1]` makes the first variant three times as common. Empty = equal. Changing weights never moves instances, it only swaps which mesh they show.

Why baking: Terrain3D only reads the Mesh of each MeshInstance3D (node transforms are ignored) and treats several meshes in one scene as LOD levels, so a raw child scene would lose its rotation and scale, and a two-mesh tree would turn into LOD0 + LOD1. The import is not undoable with Ctrl+Z; the variant files are plain scenes you can inspect or delete.

## Soft avoid (D2)
Example: grass gets smaller and sparser toward a rock instead of stopping at a hard line.
1. Set up a normal avoid rule on the grass layer that points at the rock layer (see above).
2. Set the rule's **`mode`** to **Soft**. The inspector now shows the soft settings instead of `distance`:
   - `hard_core`: metres from the rock's footprint edge with no grass at all (0 = grass may reach the edge);
   - `falloff_distance`: metres from the edge over which the effect fades out (beyond it: unchanged grass);
   - `scale_at_edge` (0.3 = 30 % size at the edge) and `density_at_edge` (0.2 = one in five kept at the edge);
   - `falloff_curve` (optional): shape of the fade, X = edge..falloff_distance, value = effect strength 1..0. Empty = linear.
3. Exceptions: no rule for a layer = no effect (shrink near rocks but not near trees); `only_mesh_ids` on a rule limits it to some of the target's meshes (boulders, not pebbles); `ignore_soft_rules` on a layer makes its soft rules act like hard ones (full size).

Several soft rules multiply. Distances use the obstacle's footprint, which scales with the obstacle. Placement stays deterministic: instances beyond `falloff_distance` are exactly the ones you had before. The soft rules work with `use_exclusion_raster` on; the raster only does the hard no-overlap part.

## Attract rules, the magnet (D9)
Example: fallen branches only under trees.
1. The tree layer needs a higher priority than the branch layer.
2. On the branch layer, open **Overlap** and add an entry to **`attract`** (a ScatterAttractRule). Pick the tree layer in `layer_name`.
3. `max_distance`: how far from the tree's footprint edge branches may lie (about the canopy radius). `min_distance`: keep a gap to the trunk (below 0 = allow inside the footprint).
4. `only_near` on (default): no branches anywhere else, and the layer's `density` is the density right at the tree (times `strength`). Off: the layer stays everywhere at its normal density, `strength` 3 makes it three times as dense near the target.
5. `softness` 0 = hard ring, 1 = smooth fade out to `max_distance` (or draw it with `falloff_curve`).
6. Optional: `orient` (Away from / Toward target: local +Z points away from / at the nearest tree; `yaw_random` then spreads around that direction, 0.1 = about 18 degrees), `inherit_scale` (big trees, big branches), `scale_with_target` (distances grow with the tree), `only_mesh_ids`.

The attracted instances are tied to their nearest target by distance, not a stored link, so moving or re-seeding the trees moves the branches along. With several attract rules the strongest one wins at each spot. Like avoid, attract rules can point at a layer of an earlier TerrainScatter node (`<node>/<layer>`).

## Slope and height fades (D4)
Each layer has four optional curves in its **Filters** group, for soft changes instead of hard limits:
- `slope_density_curve`: how much of the density is kept, by slope. X = 0..90 degrees (the curve's own X range), value 0..1. Example: 1 on the left falling to 0 on the right, so grass thins out as the ground gets steeper.
- `slope_scale_curve`: scale multiplier by slope (0..1). Example: 1 down to 0.4, so grass gets smaller on slopes. Footprints for overlap rules shrink with it.
- `height_density_curve` / `height_scale_curve`: the same by world height, over `height_curve_from`..`height_curve_to` metres (default 0..100). Example: smaller and fewer trees toward the tree line.

Values are clamped to 0..1 (curves only thin out and shrink). Empty = no effect. Editing a curve's points re-scatters live. `slope_min/max_degrees` and `height_min/max` stay hard cut-offs; use them together, for example a hard limit at 45 degrees and a fade from 10 to 40. Placement stays deterministic: the same seed gives the same result, and lowering a density curve only removes instances, the others stay where they were.

## Several TerrainScatter nodes: the stack (D7)
You can add several TerrainScatter nodes to one terrain, each with its own rules. They form a **stack**: they are applied in Scene-dock order (top first), and each one builds on the ones above it. Reorder them by dragging in the Scene dock.
- **Nodes can share meshes.** The same mesh ID can be used by several nodes (for example the same rock in "Rocks & trees" and in "Riverbank"). Terrain3D keeps one list of instances per mesh per 32 m cell, so whichever node writes a cell also adds the other nodes' instances of the shared meshes in that cell. It works them out from their settings, the same way volumes of one node are merged. Nobody overwrites anybody, and the result is the same whichever node updates last.
  - Only shared meshes cost extra, and only in cells where another node places them.
  - The scatter record (B6) of every node sharing a mesh keeps the merged count, so a cell another node wrote is not mistaken for hand-painting.
  - **Clear all** leaves shared meshes alone (the log says which): clearing them would remove the other nodes' instances too, and they would be merged back on the next update. Take the mesh out of this node's layers to remove this node's part.
  - **Deleting a node** wipes its unshared meshes; for shared ones, the other nodes redo the deleted node's cells without its part (they need `auto_update` on and must not be paused). Undo brings the node back and it scatters again.
  - A node merges in the other nodes' *current* settings, also those of a paused node.
- **Rules across nodes:** an avoid rule (hard or soft) or an attract rule can point at a layer of an earlier node. The `layer_name` dropdown lists them as `<node>/<layer>` (for example `Rocks & trees/boulders`). The later node keeps clear of those instances exactly where the earlier node places them, inside that node's volumes. It does not read them back from the terrain: it rebuilds them from the earlier node's settings, so both nodes can work at the same time.
- **Changes flow down the stack:** when an earlier node re-scatters some cells, later nodes whose rules point at it redo the same cells (plus one cell around them).
- **Seeing the stack:** with more than one node on a terrain, the status shows `2/3 'Ground cover'`, and the TerrainScatter inspector lists the stack with a button to select each node and its **Paused** toggle.
- **Volumes:** a volume belongs to the nearest TerrainScatter above it in the scene tree. Set its `scatter_node` to give it to another node, or to keep it elsewhere in the scene.
- **Renaming:** each node has a stable hidden ID, so its scatter record (B6) now survives renaming the node; an older record named after the node is read once and saved under the ID. Rules that point at `<node>/<layer>` use the node's name, so after renaming an earlier node, pick the rule's target again (a warning shows until you do).
- Terrain changes per node (roads, mounds) come with F1 later in phase 2; for now the stack is about objects.

## Layer list, presets and grouping (B5c)
- **Layer list:** a profile's `layers` is a list in placement order: the top row is placed first. Drag a row (by its grip or its summary) onto another to reorder, or use Move up / Move down in the row's **⋮** menu. Reordering rewrites the priorities (top = highest, steps of 10), so you no longer type priority numbers. Each row has: enabled, **Isolate**, the name (renaming also renames avoid rules that point at it; a taken name gets a number), a summary (meshes, density, and the number of warnings, orange; hover for the list; cut short with "…" when the inspector is narrow), **Edit** (opens all the layer's settings), and a **⋮** menu with Move up, Move down, **Duplicate** (the copy starts without meshes, so two layers never own the same mesh) and **Remove**. **Add layer** adds one at the bottom; the **Preset** menu next to it holds the presets. ScatterLayer `.tres` files dropped from the FileSystem dock are inserted where you drop them. Every action is one Ctrl+Z step.
- **Presets** (the **Preset** menu under the list): Meadow, Forest, Rocky Slope, Desert, Beach. A preset replaces the layers (asks first if there are any; Ctrl+Z restores them) with 4 or 5 layers in sensible order: big things first, smaller layers avoid bigger ones, dense layers use the exclusion raster, ground cover comes in noise patches. Meshes are guessed from the terrain's mesh names (a mesh named "Pine_A" goes to Trees, "rock_small" to Rocks); each mesh goes to one layer only, and a layer with no match gets none (its row shows a warning). Scripts: `ScatterProfile.get_preset_names()`, `make_preset_layers(name, assets)`, `apply_preset(name, assets)`.
- **Grouping:** a layer's inspector keeps its original groups: enabled, name, priority, meshes and seed on top, then **Placement**, **Transform**, **Filters**, **Collision** and **Overlap**. (A plain-language regrouping was tried and reverted: the technical names were clearer.)
- **Removed layers are cleaned up:** removing a layer, or replacing the layers with a preset, clears the old layers' scattered instances inside the volumes (also when a mesh id is taken out of `mesh_ids`). Undo brings the layers back and scatters them again.

## Friendlier layer inspector (B5b)
- **Mesh picker:** `mesh_ids` is a grid of the terrain's meshes (name, plus a thumbnail once Terrain3D has made one). Click a mesh to add or remove it; several selected = random variants. The text field under the grid still takes typed IDs (`0, 3`). The grid follows the terrain of the selected TerrainScatter (otherwise the first Terrain3D in the scene) and picks up meshes added in the Terrain3D dock within a second.
- **Texture picker:** `allowed_textures` and `forbidden_textures` work the same way, with the terrain's textures.
- **Inline warnings** (orange, right above the field that causes them, updated while you edit): no mesh selected; a mesh or texture ID that does not exist; `scale_max` below `scale_min`; `slope_max` or `height_max` below its minimum (nothing is placed); a texture in both lists; a noise threshold so high nothing shows; avoid rules that point at a missing or disabled layer, or at one placed after this layer. The same rule warning shows inside the rule itself.
- **Isolate:** in the profile's layer list, press a row's **Isolate** to see only that layer (several can be isolated). The other layers are treated as disabled, so their instances are cleared until you turn Isolate off. It lives only in the layer list (not in the layer's own inspector), is not saved and does nothing in a running game. While it is on, the toolbar status starts with `Isolated: <layers>` and the TerrainScatter node shows a warning: turn it off before saving the terrain, or the saved data misses the other layers. Scripts: `ScatterLayer.isolate`, `ScatterProfile.has_isolated()`.
- Per-layer filters: slope, height, texture id + weight, noise mask. Transform: scale, yaw, tilt, align to normal, sink, color variation.

## Layout
- `doc_classes/*.xml`: inspector tooltips and help pages.
- `src/core/scatter_core.h`: engine-independent generator (tested by `tests/core_test.cpp`).
- `src/core/scatter_record.h`: engine-independent record of what the scatter wrote (B6, also tested).
- `src/terrain_scatter.*`: node, snapshotting, threading, Terrain3D write-back.
- `src/scatter_editor_plugin.*`: editor-only plugin (toolbar, selection tracking, undo/redo access), registered at the editor init level.
- `src/scatter_outline_editor.*`: B2 viewport outline editor (input, drawing, undo), owned by the editor plugin.
- `src/scatter_status.*`: A2 inspector status panel, TerrainScatter icon (gizmo) and the combined warning list.
- `src/scatter_inspector.*`: B5b/B5c inspector plugin (mesh and texture pickers, inline warnings, layer list).
- `src/scatter_presets.cpp`: B5c profile presets. `src/core/layer_order.h`: engine-independent layer ordering and preset mesh matching (tested).
- `src/core/outline_edit.h`: engine-independent outline geometry for B2 (also tested).
- `src/scatter_resources.*`: ScatterProfile / ScatterLayer / ScatterAvoidRule.

## Editor plugin (Phase 0)
The extension now registers an editor plugin by itself when it loads inside the editor. Nothing to enable in Project Settings > Plugins, and it is never loaded in a running game or export.
Select a `TerrainScatter` (or a `ScatterVolume`, which controls the TerrainScatter that uses it) and a small toolbar appears under the 3D viewport (not in the menu bar above it, which would push the side docks around as the status text changes; the bar wraps onto a second row when the window is narrow, and the status has a fixed width, with the full text in its tooltip): **Pause updates** (same as the `pause_updates` property, kept in sync), **Scatter all**, and a status text (`Paused`, `Scattering...`, `Preview shown, full density pending`, `Done: N instances in X ms`). The progress bar and **Cancel** button are always there (greyed out when idle, so nothing moves when a run starts), and the status reads `Scattering 412 / 1,024 cells`. Cancel stops queued and running work; cells already written stay (the terrain can be left partly scattered, use **Scatter all** to finish). Scripts can use `get_progress_done_cells()`, `get_progress_total_cells()`, `cancel_run()` and the `scatter_cancelled` signal. The outline and path tools (handles, height, width, Simulate river, Reset to circle) are not in that toolbar: they float in a small panel at the bottom left of the 3D view while a volume or path is selected, so the docks never get pushed aside. Its header (**▾ Outline tools / Path tools**) collapses it to one line; the help for the mouse is in it too.

**Seeing what it does (A2):**
- **Inspector status:** the TerrainScatter inspector starts with a `Status:` line (the same text as the toolbar), a progress bar and **Cancel** while a run is going, and every current warning in orange.
- **Viewport overlay:** while a run is going, each 3D view shows a small panel at the top with the status, a progress bar and a clickable **Cancel**. It shows while the TerrainScatter or one of its volumes is selected.
- **Icon:** every TerrainScatter has an icon in the 3D view (click it to select the node). It turns orange while a scatter runs and white when done.
- **Warnings in the status line:** the toolbar shows `| N warnings` after the status; hover it for the list. The list combines the node's own warnings, its volumes' warnings (too few points, not a child...) and every layer's inline warnings (missing mesh, mesh ID that does not exist, ignored avoid rule, ...), each prefixed with where it comes from (`Layer 'Grass': ...`).
`ScatterVolume` is no longer a `Path3D` (D1, see below); its `curve` property is unchanged, so scenes saved with earlier builds keep working.

## Editing the outline in the viewport (B2)
Select a `ScatterVolume` and its outline is drawn on the terrain surface (sampled about every metre): thick and green for a scattering volume, red for a hole, grey when disabled, with a soft fill and a thin inner line where `edge_falloff` begins. Handles have a constant size on screen, so they stay easy to hit at any distance, and they sit on the terrain, so they are never hidden underground. A live estimate (`~8,400 instances · 8 points`) is shown under the shape.

| Action | How |
|---|---|
| Move a point | Drag it. It follows the terrain under the mouse |
| Add a point | Shift+click. The point goes on the nearest edge, where you clicked |
| Delete a point | Alt+click it, or select it and press **Delete point** (refused below 3 points) |
| Smooth / sharp | Double-click the point, or **Make smooth / Make sharp** in the Outline tools panel. Circles are smooth points, squares are sharp |
| Move the whole shape | Drag the centre cross |
| Resize | Drag the diamond, or Ctrl+wheel with the mouse over the shape |
| Reset to circle | Toolbar: radius field + **Reset to circle** (around the volume's origin) |
| Cancel a drag | Esc or right-click while dragging |

Every edit is one undo step (Ctrl+Z). Off the terrain (over a hole, outside regions) points move on a flat plane at the volume's average height. **Edit outline** in the toolbar turns the editor off, for example to use only Godot's tools.

**Bending the curve:** select a smooth point (circle) and two yellow tangent knobs appear; drag one to bend the curve at that point, the other side mirrors it. The **Delete** key is not used, because in Godot it deletes the selected node before the viewport sees the key.

**One outline, always on the terrain (D1).** `ScatterVolume` used to be a Godot `Path3D`, so Godot drew a second, thin curve with its own handles. That curve did not follow when you moved the parent node and only snapped back once you clicked a point. The volume is now a plain node with the same `curve` property, so Godot's Path3D editor leaves it alone and there is only the plugin's outline:
- Selected: the thick green editor outline (as before). Not selected: a thin outline in the same colour, on exactly the same path; click it to select the volume.
- Points and outline sit `surface_offset` (default 0.5 m) above the terrain, the same everywhere. They are re-draped automatically when you sculpt under the volume or move it (or its parent), so they are never buried and never left floating. Re-draping changes heights only, so it never re-scatters.
- Old scenes load unchanged and their points are lifted to `surface_offset` once when opened.

The estimate is area times the summed density of the enabled layers, so filters, noise, falloff and overlap rules make the real number lower.

## Warnings
`TerrainScatter` and `ScatterVolume` show a yellow warning icon in the scene tree (hover it for the text) when: `terrain_path` is not a Terrain3D node, there is no volume (and `whole_terrain_without_volumes` is off), only negative or disabled volumes exist, no profile is assigned, a volume has fewer than 3 curve points, a volume is not a child of a TerrainScatter, or a volume has no TerrainScatter at all. The icons refresh about once per second. The same warnings, plus the layers' warnings, also appear in the toolbar (`| N warnings`) and at the top of the TerrainScatter inspector (A2).

## Tooltips and units
Hover any property in the inspector for a short explanation (compiled in from `doc_classes/*.xml`, also shown in the built-in help).
Length, angle, density and time properties show unit suffixes (`m`, `deg`, `/m2`, `s`, `ms`). `scons` regenerates `src/gen/doc_data.gen.cpp` from the XML files; edit the XML, not the generated file.

## Deleting the node removes its scatter (B5a)
Deleting a `TerrainScatter` in the editor now removes what it scattered (property `clear_on_delete`, on by default): every mesh ID its layers own, the IDs of its volumes' profiles, IDs of volumes removed earlier, and every ID in its scatter record are cleared from the terrain, hand-painted instances of those IDs included (the same ownership rule as Clear all). **Ctrl+Z** brings the node back and scatters again.
Nothing is cleared when you move or re-parent the node, switch scenes, close the scene or quit the editor. Nodes freed straight away by a script (`free()` / `queue_free()`) are not cleaned: call `clear_all()` first. A running game never clears. Save the terrain data afterwards. Turn `clear_on_delete` off to keep the instances.

## Leftover clearing
- A volume that becomes invalid (fewer than 3 points) or is disabled has its old footprint cleared instead of being left behind.
- A batch with no valid volume now writes empty cells for every mesh id the node owns, instead of being dropped.
- Deleting a volume in the editor clears its footprint, including mesh ids only its own profile used. Undoing the delete scatters it again (within about a second).
- Live cleanup of a deleted volume works for the current editor session. Across editor restarts, **Scatter all** clears leftovers using the scatter record (see Safety, B6): cells the scatter wrote earlier that no volume covers any more.

## Live updates and debugging
- Settings edits are throttled (not debounced), so dragging a slider keeps updating instead of waiting for you to let go.
- **Cancel and restart (A1):** a change that arrives while a scatter is running does not wait for stale work. Queued cells always use the newest values (each batch of cells reads the settings when it starts). Unwritten cells of the running batch that the change affects are dropped: worker threads skip them if they have not started, and they are never written. They are generated again with the new values. Cells the change does not touch keep their results. A cell that is being generated at that moment finishes, and its result is thrown away. The toolbar's Done line says how many cells were restarted; scripts can read `get_last_restarted_cells()`.
- `redraw_after_scatter` (on by default, editor only) forces one viewport redraw when a run finishes, in case the
  editor 3D view does not redraw by itself. Turn it off if you see hitching.
- **Pause (B3):** `pause_updates` holds all automatic re-scattering. Edits are remembered and flushed once, at full density, when you turn it off. Work already queued still finishes; `scatter_all_now` still works. The node shows a warning icon while paused.
- **Low-density preview (B3):** while you drag a slider or a volume handle (changes less than ~0.35 s apart, at least 3 in a row), cells are generated at `preview_density` (default 0.25 of the normal density). When changes stop for `preview_settle_seconds` (default 0.6 s) the previewed cells are redone at full density. Turn it off with `preview_while_dragging`. Preview placement is not a thinned copy of the final result (the candidate grid changes with density), so objects will move slightly when the full pass lands. Terrain sculpting and painting are not previewed.
- `is_preview_active()` tells a script whether a full-density pass is still pending.
- `debug_log` prints every auto-update trigger (reason, volumes, dirty cells) and every finished run.
- Taking a mesh id out of every layer (removing it from `mesh_ids`, removing the layer, replacing the layers with a preset) clears that id's scattered instances on the next update (B5c), inside the volumes. With `auto_update` off this happens on the next change after you turn it back on; use `clear_all_now` to clear right away.

## Transform handedness (F1, flipped normals fix)
Scattered objects used to show flipped normals (inside-out shading, back faces visible, lighting wrong). Cause: the generator built a mirrored transform basis (z axis = up x right instead of right x up, determinant -1), and a mirrored basis reverses triangle winding. Every instance is now written with a proper right-handed, orthonormal-direction basis (x = right, y = up, z = right x up), scale still applied per axis (always positive).
- **Instances that are already scattered keep the old mirrored transforms**, because they are stored in the terrain's region data. After updating, run `scatter_all_now` (or any edit with `auto_update` on) once to rewrite them. Positions, spacing and variation do not change, only the mirroring.
- `tests/core_test.cpp` now checks that every generated basis has a positive determinant and orthogonal axes, over combinations of `align_to_normal`, `tilt_max` and `yaw_random`.

## Safety (B6): undo, hand-painted instances, scatter record
**Undo (editor only).** Scatter all, Cancel and Clear all are each one Ctrl+Z step ("Scatter all", "Scatter all (cancelled)", "Clear all"). Before a run changes a cell, the old contents are kept; undo puts them back, redo writes the new ones again. Live updates (auto update, dragging, sculpting) are not recorded: undo the setting you changed instead, and the live update follows. Memory is limited by `undo_memory_mb` (default 256, 0 = off; the size is an estimate). A run too big for the limit still runs but cannot be undone, and says so. Only the last 16 steps (and as many as fit the limit) are kept. Undo restores the scatter's cells; it does not know about changes you made by hand in between.

**Hand-painted instances.** The mesh ids used by layers are owned by the scatter. The scatter now remembers how many instances it wrote into each 32 m cell of each owned mesh id (the *record*). A cell whose contents the record does not explain (you painted into it, erased from it, or there is no record yet) is treated as hand-painted:
- **Scatter all** shows a dialog ("Scatter all would overwrite N cell(s) with M instance(s)...") and queues nothing until you press Overwrite. In a script, `scatter_all()` in the editor shows the same dialog (and returns); call `scatter_all_overwriting()` to skip the question.
- **Live updates** (auto update, dragging, sculpting, volume edits) never overwrite such cells. They are skipped, a warning says how many, and the toolbar status reads "Done, N cell(s) skipped...". Press Scatter all and confirm to take them over.
- **Clear all** removes every instance of owned mesh ids, hand-painted ones included (undoable).
- **After updating from an older build** there is no record yet, so everything already scattered counts as hand-painted: press Scatter all once and confirm. The record exists from then on.
- At runtime (running game, exports) none of this applies: no record, no dialog, no undo.

**The record file.** Plain text next to the terrain data, in the Terrain3D data directory: `scatter_record_<node id>.txt` (a stable hidden ID per node, D7; records from older builds named after the node are read once and moved to the ID), one line per cell (`mesh_id region_x region_y cell_x cell_y count`). Keep it with the terrain data (commit it with the other terrain files). Renaming the node keeps its record (D7). If the terrain data has no directory yet, the record is kept for the editor session only (a warning says so). It is saved after each finished run, not after every low-density preview. If you restore older terrain data without the matching record, expect one confirmation.

**Leftovers across restarts.** With a record, Scatter all also clears cells the scatter wrote earlier that no volume covers any more, such as the footprint of a volume you deleted last week. If there is no valid volume at all, nothing is cleared this way (use Clear all).

## Collision (C1)
Terrain3D draws instances on the GPU, so the player walks through them. `ScatterCollider` adds collision without creating scene nodes: it reads the instance transforms Terrain3D already stores (scattered and hand-painted) and builds static bodies directly on the physics server for the 32 m cells around the player, freeing them again when the player moves away.

1. Add a `ScatterCollider` as a child of the `TerrainScatter` node.
2. Give each solid layer a `collision` shape (rocks: Convex from mesh or Box; trees: Capsule with an Y offset of half its height). Grass gets none.
3. Foliage you painted by hand: add a `ScatterCollisionEntry` to the collider's `shapes` with the Terrain3D mesh ID(s).
4. Set `follow_target` to the player (empty = active camera). Make sure the player's collision mask includes `collision_layer` (default 1).
5. Tick `debug_draw` (and `run_in_editor`) to see the shapes as orange wireframes.

**Using the collision you already made (From scene):** set the shape's `shape_type` to **From scene**. Every enabled `CollisionShape3D` in the mesh's scene is copied onto each instance, with its position, rotation and scale. That scene is the `scene_file` of the Terrain3D mesh asset (the .tscn you dropped into Terrain3D), or set `scene` to use another one. Supported shapes are box, sphere, capsule, cylinder, convex and concave; shapes under an `Area3D` are skipped. After editing the scene's shapes, press `rebuild_now`. Concave shapes cost much more memory than convex ones.

Notes: it never writes anything into the scene or terrain. It rebuilds by itself after a scatter finishes; after painting by hand press `rebuild_now`. Instances of one mesh with nearly the same scale share a physics shape (`scale_step`). Per-instance scale is read along the instance's own axes. Terrain3D has native instance collision on its roadmap; when it ships, this node can be retired.

## Known limits (v1)
- Hard overlap rules only (no soft density falloff yet). No chunk/streaming backend yet (baked path only).
- Writes through Terrain3D's Variant-based instance storage; very dense cells cost main-thread time (budgeted per frame by `apply_budget_ms`).
- Assumes the Terrain3D node sits at the world origin.

## Shape
A new volume starts as a smooth closed circle (10 m) with its points placed on the terrain surface. Set `shape_radius` and press `reset_shape_now` to rebuild it (also draped). Edit it in the viewport (see "Editing the outline in the viewport (B2)" above); Godot's tangent handles still bend the curve.
Points follow the terrain by themselves (D1): they are re-draped `surface_offset` above it when you sculpt under the volume or move it. `drape_now` does the same on demand. Draping does not re-scatter, because the outline in X/Z does not change. The node must stay upright (no tilt) for draping; the node's own height does not matter for scattering.
