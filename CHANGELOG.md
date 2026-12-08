# Changelog

## [0.18.2] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/materials/river_water.gdshader`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- El vertedero ya no confunde el borde de la ventana con el borde del estanque (una semilla vuelve a llenar toda la cubeta); semillas solapadas se fusionan en un solo lago
- Revertido el tinte/reflectividad extra por profundidad que ensuciaba el agua; el shader de río ya colorea el fondo por absorción al mirar hacia abajo

## [0.18.1] - 2026-12-08

### Fixed - Lake water
- **Archivos modificados**: `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/VERSION`
- Corregida la API de `AudioEffectLowPassFilter` (`set_cutoff`) para que compile con godot-cpp 4.7

## [0.18.0] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.cpp`, `tests/core_test.cpp`
- `lake_fill` al máximo vuelve a llenar hasta casi el vertedero; ya no lo corta un `lake_water_level` antiguo

### Added - Lake water
- **Archivos modificados**: `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/materials/river_water.gdshader`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Tinte azul y menos reflectividad según profundidad relativa del lago; `lake_muffle_audio` aplica low-pass al bus Master si la cámara está bajo el agua en runtime

## [0.17.0] - 2026-12-08

### Added - Lake water
- **Archivos modificados**: `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Grupo Inspector **Lake water** con sliders de olas, velocidad, espuma, refracción, reflectividad, cáusticas y orilla (mismo shader que TerrainPath), con valores calmados por defecto

## [0.16.0] - 2026-12-08

### Added - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Slider `lake_fill` (0.05–1) para subir o bajar el agua tras Generate; recalcula con las últimas semillas y el terreno actual (útil si se alzaron las orillas)

## [0.15.0] - 2026-12-08

### Changed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.h`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Generate lakes llena cubetas cerradas hasta el vertedero natural (spill); `lake_water_level` es solo un tope opcional
- En Inspector → Lakes quedan solo Place lake seeds, Generate lakes y Clear lake seeds; se quitó Add lake seed y los botones duplicados de la toolbar

## [0.14.5] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.h`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Se eliminó el fill a semilla+profundidad que creaba un disco flotante; solo cota absoluta, rechazo si se derrama, Add lake seed marca el punto en el viewport y sube `lake_water_level` al suelo+1 m

## [0.14.4] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.h`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- El fill ya no salta a un bache lejano ni genera un cuadrado minúsculo: inunda desde la semilla (cota absoluta o semilla+1.5 m), con radio máximo, rechazo de terreno plano y malla por celdas en el sitio correcto

## [0.14.3] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Generate lakes ya no falla en silencio cuando `lake_water_level` (-1.5 m) está por debajo del suelo de la cubeta: rellena con profundidad de respaldo sobre el mínimo local y avisa en Output si no hay depresión

## [0.14.2] - 2026-12-08

### Added - Lakes
- **Archivos modificados**: `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.cpp`, `project/addons/terrain3d_scatter/VERSION`
- En el Inspector (grupo Lakes) hay Add lake seed (apunta la cámara a la cubeta) y Clear lake seeds, además de Generate lakes, para no depender de encontrar la barra inferior del viewport 3D

## [0.14.1] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/VERSION`
- El build de MSVC fallaba al convertir el nombre de uniformes del shader a `StringName`; ahora se aplican los parámetros de agua calmada directamente

## [0.14.0] - 2026-12-08

### Added - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.h`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `doc_classes/TerrainScatter.xml`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- Se añadió la colocación temporal de semillas en el visor y la generación reversible de lagos por flood-fill bajo una cota Y absoluta, con mallas de agua calma que sustituyen solo los lagos automáticos al regenerar
- Se añadieron controles de toolbar e inspector, documentación y pruebas sintéticas para crear cuencas sin inundar terrenos planos en Y=0

## [0.13.0] - 2026-12-08

### Removed - Waypoints
- **Archivos modificados**: `src/core/road_route.h`, `src/terrain_path.cpp`, `src/terrain_path.h`, `src/terrain_scatter.cpp`, `src/scatter_outline_editor.cpp`, `src/scatter_outline_editor.h`, `src/scatter_editor_plugin.cpp`, `src/scatter_editor_plugin.h`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- Se retiraron el trazado por waypoints, sus controles y marcadores del editor, las pruebas de rutas y las redes de caminos automáticas; el dibujo manual de `TerrainPath` se mantiene como flujo suficiente

## [0.12.2] - 2026-12-08

### Fixed - Path tools
- **Archivos modificados**: `src/scatter_editor_plugin.h`, `project/addons/terrain3d_scatter/VERSION`
- Path tools del inspector arrancaba colapsado y Place waypoints no se veía; ahora abre expandido al seleccionar un TerrainPath

## [0.12.1] - 2026-12-08

### Fixed - Waypoints
- **Archivos modificados**: `src/terrain_path.cpp`, `src/terrain_path.h`, `src/scatter_outline_editor.cpp`, `src/scatter_editor_plugin.cpp`, `README.md`, `project/addons/terrain3d_scatter/VERSION`
- Place waypoints / Generate path funcionan en Road y River (antes solo Road); se conserva el modo y las uniones solo ocurren entre paths del mismo tipo

## [0.12.0] - 2026-12-08

### Removed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/terrain_scatter.cpp`, `src/terrain_scatter.h`, `src/terrain_path.cpp`, `src/terrain_path.h`, `src/scatter_editor_plugin.cpp`, `src/scatter_editor_plugin.h`, `tests/core_test.cpp`, `README.md`, `doc_classes/TerrainScatter.xml`, `STEPS.md`
- Se retiró la generación procedural de ríos (Generate rivers, Trace to sea level, `path_trace` y propiedades Rivers del Scatter); los ríos manuales y su simulación siguen disponibles

### Added - Road waypoints
- **Archivos modificados**: `src/core/road_route.h`, `src/terrain_path.cpp`, `src/terrain_path.h`, `src/scatter_outline_editor.cpp`, `src/scatter_outline_editor.h`, `src/scatter_editor_plugin.cpp`, `src/scatter_editor_plugin.h`, `tests/core_test.cpp`, `README.md`, `project/addons/terrain3d_scatter/VERSION`
- Place waypoints dibuja marcadores rojos sobre el terreno; Generate road crea un TerrainPath Road por esos puntos (undoable) y se une a otro camino si el trazo llega cerca

### Changed - Path networks
- **Archivos modificados**: `src/terrain_path.cpp`, `src/terrain_path.h`, `src/terrain_scatter.cpp`, `src/scatter_outline_editor.cpp`, `src/scatter_editor_plugin.cpp`
- Las ramas Road usan la misma jerarquía, snap al padre y mezcla vertical de unión que las redes fluviales para evitar escalones en el tallado

## [0.11.1] - 2026-12-08

### Fixed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `project/addons/terrain3d_scatter/VERSION`
- Priority-Flood sembraba todo el borde del mapa como salida y los ríos morían ~100 m en el borde (`end_sea=0`); ahora solo siembra celdas `h <= sea_level` (o el mínimo del mapa si no hay ninguna)

## [0.11.0] - 2026-12-08

### Changed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Generate rivers traza por red D8 tras Priority-Flood (relleno de depresiones en el buffer de flujo) para llegar a `sea_level` en vez de morir en mínimos locales del downhill codicioso
- Las alturas de la curva se remuestrean del terreno real; el heightmap de Terrain3D no se modifica

## [0.10.4] - 2026-12-08

### Fixed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `project/addons/terrain3d_scatter/VERSION`
- Con `sea_level` muy bajo los manantiales salían en el fondo del valle y morían en &lt;32 m; ahora exige springs altos (~20 % del relieve sobre el mar) y mezcla picos con drenaje

## [0.10.3] - 2026-12-08

### Fixed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `project/addons/terrain3d_scatter/VERSION`
- Los umbrales automáticos de longitud/descenso eran demasiado altos (~150 m / 15 % del relieve) y Generate rivers no creaba nada; ahora usan ~3.5 % de la diagonal y ~6 % del relieve

## [0.10.2] - 2026-12-08

### Fixed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/terrain_scatter.cpp`, `tests/core_test.cpp`, `README.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Rechaza stubs cortos (longitud/descenso mínimos) que se veían como rectángulos de agua; densifica puntos de control
- Orden create: `add_child` → `set_curve_data` → `rebuild_surface_mesh`; comprueba span local; ajusta `sea_level` si está pegado al suelo del mapa

## [0.10.1] - 2026-12-08

### Fixed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/terrain_scatter.cpp`, `tests/core_test.cpp`, `README.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- El trazo ya no muere en el primer sumidero D8: usa downhill continuo con breach y meandros para cauces largos que se curvan ante elevaciones
- El mensaje de Generate rivers reporta springs intentados y descartados para que el cupo del inspector se entienda

### Added - Rivers
- **Archivos modificados**: `doc_classes/TerrainScatter.xml`
- Tooltips de inspector para `sea_level`, seed, densidad, hard cap, spacing, sea margin y el botón Generate rivers

## [0.10.0] - 2026-12-08

### Changed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `project/addons/terrain3d_scatter/VERSION`
- **Generate rivers** vuelve a drenaje D8 (cabezas de valle → cuesta abajo hasta `sea_level` o confluencia); la colonización espacial deja de ser el método principal
- Los afluentes se forman al unirse a un río ya trazado; sin excavación del heightmap (`carve` off) y anchos distintos tronco/afluente

## [0.9.4] - 2026-12-08

### Fixed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/terrain_scatter.cpp`, `README.md`, `project/addons/terrain3d_scatter/VERSION`
- El crecimiento inland ya no baja fuerte ni vuelve sobre sí mismo: exige subir (o casi plano), anti U-turn y distancia mínima al propio cauce
- Evita cruces entre ríos de distintas desembocaduras con ocupación compartida y descarta trazos que suben demasiado de manantial a boca

### Changed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/terrain_scatter.cpp`, `README.md`
- Las atracciones priorizan valles/drenaje (el paso entre montañas) y el crecimiento lleva sesgo de valle para reconocer cauces naturales

## [0.9.3] - 2026-12-08

### Changed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `project/addons/terrain3d_scatter/VERSION`
- Generación por colonización espacial desde la costa hacia el interior (desembocadura → atracciones en altura, meandros, sin bucles) con anchos Murray; ya no usa drenaje/picos como método principal
- Sin excavación brusca del heightmap; malla Water surface adaptada al terreno; fallback de costa si `sea_level` no coincide con la orilla

## [0.9.2] - 2026-12-08

### Changed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/terrain_scatter.cpp`, `tests/core_test.cpp`, `README.md`, `project/addons/terrain3d_scatter/VERSION`
- La generación automática usa acumulación de drenaje (flujo D8) para seguir valles y cauces esculpidos y formar redes tipo raíces con confluencias, en lugar de manantiales solo en picos
- Fallback a picos solo si no hay canales de drenaje claros; `sea_level` sigue marcando el final hacia el mar

## [0.9.1] - 2026-12-08

### Fixed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/terrain_path.cpp`, `README.md`
- Los ríos auto-generados ya no excavaban el heightmap ni activaban stepped bed (escalones); solo se adaptan al terreno con `carve` desactivado y malla Water surface
- El cupo dejaba un solo río en mapas &lt; ~1.5 km² (`lround`); ahora usa `ceil`, suelo por regiones y defaults más densos (`rivers_per_km2` 1.5, spacing 80 m)

### Changed - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`
- Detección de manantiales más permisiva en crestas altas (no solo máximos locales estrictos)

## [0.9.0] - 2026-12-08

### Added - Rivers
- **Archivos modificados**: `src/core/path_trace.h`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/terrain_path.h`, `src/terrain_path.cpp`, `src/scatter_editor_plugin.h`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `project/addons/terrain3d_scatter/VERSION`, `CHANGELOG.md`
- Generación procedural de ríos desde el heightmap de Terrain3D (manantiales en picos, cupo por área, spacing y seed) para crear varios `TerrainPath` River editables sin llenar el mapa
- Propiedades `sea_level`, `river_gen_seed`, `rivers_per_km2`, `river_hard_cap`, `min_spring_spacing_m` y `river_sea_margin` en `TerrainScatter`
- Botón de inspector/toolbar **Generate rivers from terrain** y Path tool **Trace to sea level** para re-trazar un río individual
- Parada natural en remansos cuando no hay salida a `sea_level`, y marcado de cascadas en tramos empinados
- Flag `auto_generated` en `TerrainPath` para reemplazar solo ríos auto-generados al volver a generar

### Changed - Docs
- **Archivos modificados**: `README.md`
- Documentación de ríos procedurales, parámetros de cupo y herramientas Path/Scatter asociadas
