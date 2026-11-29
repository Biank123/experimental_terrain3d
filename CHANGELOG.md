# Changelog

All notable changes to Terrain3D Scatter are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to
[Semantic Versioning](https://semver.org/spec/v2.0.0.html). Before 1.0.0, a minor version may contain breaking
changes; they are listed under **Changed** with upgrade steps.

## [Unreleased]

## [0.1.0] - 2026-11-29

First public release. Requires Godot 4.7+ and Terrain3D 1.1.0.

### Added

- `TerrainScatter` node: rule-based scattering into Terrain3D's instancer, generated per 32 m cell on worker
  threads, with live updates, low-density preview while dragging, pause, cancel and progress reporting.
- `ScatterProfile` / `ScatterLayer`: density, slope, height, texture and noise filters; slope and height fade curves;
  scale, rotation and tilt variation; mesh variants with weights and import from a single scene; presets
  (Meadow, Forest, Rocky Slope, Desert, Beach).
- Overlap rules: hard avoid, soft avoid and attract, also across several `TerrainScatter` nodes.
- `ScatterVolume`: scatter areas, holes and terrain protection, edited in the 3D viewport.
- Non-destructive terrain changes: mounds, flattening, sinking and ground paint around instances.
- `ScatterPath`: roads and rivers with carving, bank limits, texture painting, generated road and water meshes,
  a river water shader with per-river looks, 2D flow simulation with bank check, Shape river, and river networks.
- `ScatterCollider`: streaming physics collision for scattered and hand-painted instances.
- Editor integration: toolbar, floating outline / path tools panel, mesh and texture pickers, layer list,
  inline warnings, undo for Scatter all / Clear all, protection of hand-painted instances.
- Prebuilt binaries for Windows x86_64, Linux x86_64 and macOS (universal).

[Unreleased]: https://github.com/aL1-robot/terrain3d_scatter/compare/v0.1.0...HEAD
[0.1.0]: https://github.com/aL1-robot/terrain3d_scatter/releases/tag/v0.1.0
