# Changelog

## [0.10.10] - 2026-12-09

### Fixed - Ocean
- **Archivos modificados**: `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`, `src/terrain_scatter.cpp`, `src/terrain_scatter.h`, `project/addons/terrain3d_scatter/VERSION`
- Efecto lupa en orilla: tope duro al offset de refracción en pantalla, fade de orilla más suave, rim/foam menos agresivo
- Breath más largo y suave (menos “cúpula” local que tapaba el fondo)
- Refracción del lecho visible por ondulación de normals, sin zoom extremo del checkerboard

## [0.10.9] - 2026-12-09

### Fixed - Ocean
- **Archivos modificados**: `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`, `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/VERSION`
- Fin del bloque blanco: `ocean_breath`/`ocean_swash` pasaron a uniforms normales (el límite de 16 instance uniforms hacía fallar la compilación del shader)

## [0.10.8] - 2026-12-09

### Added - Ocean
- **Archivos modificados**: `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`, `project/addons/terrain3d_scatter/materials/underwater_distort.gdshader`, `src/terrain_scatter.cpp`, `src/terrain_scatter.h`, `AGUA.md`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- Breath, borde foam en orilla, wave size mayor lejos de tierra, cáusticas inversas a shore, scroll de olas 0–1 sin saltos de río
- Distorsión ligera bajo el agua (`underwater_distort.gdshader`) al mirar la escena sumergido

### Changed - Ocean
- **Archivos modificados**: `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`
- Material: duplicate de `river_water.tres` + `set_shader(ocean_surface)` con verificación de texturas (fallback si fallan)
- Refracción máxima del fondo solo cuando hay lecho/objeto que ver

## [0.10.7] - 2026-12-09

### Fixed - Ocean
- **Archivos modificados**: `src/terrain_scatter.cpp`, `AGUA.md`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- El océano vuelve a ser solo un duplicate de `river_water.tres` (con texturas). Se dejó de montar `ocean_surface.gdshader` en runtime porque las texturas no quedaban ligadas y el mar salía como losa blanca/gris opaca

## [0.10.6] - 2026-12-09

### Fixed - Ocean
- **Archivos modificados**: `src/terrain_scatter.cpp`, `src/terrain_scatter.h`, `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`, `AGUA.md`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- Fin del bloque blanco: texturas de `river_water.tres` copiadas a un material nuevo con `ocean_surface.gdshader` (sin `set_shader` sobre el duplicate)
- Borde de espuma solo en la orilla (ya no pinta todo el mar poco profundo de blanco)

### Changed - Ocean
- **Archivos modificados**: `src/terrain_scatter.cpp`, `src/terrain_scatter.h`, `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`
- Refracción del fondo marino al máximo por defecto

## [0.10.5] - 2026-12-09

### Changed - Ocean
- **Archivos modificados**: `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`, `project/addons/terrain3d_scatter/materials/ocean_surface.tres`, `src/terrain_scatter.cpp`, `src/terrain_scatter.h`, `AGUA.md`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- Refracción alta en el fondo; `ocean_breath` mueve la superficie; olas más grandes en alta mar y más chicas cerca de tierra
- Borde blanco difuminado en el contacto con tierra (`ocean_foam`); `ocean_shore` ensancha el pulso de orilla y baja las cáusticas al subir

## [0.10.4] - 2026-12-09

### Fixed - Ocean
- **Archivos modificados**: `src/terrain_scatter.cpp`, `AGUA.md`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- El océano usa solo una copia de `river_water.tres` (sin cambiar a `ocean_surface`); vuelve el aspecto de agua en lugar del bloque blanco

## [0.10.3] - 2026-12-09

### Changed - Ocean
- **Archivos modificados**: `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.h`, `src/scatter_editor_plugin.cpp`, `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`, `AGUA.md`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- Eliminados los puntos de exclusión y el fade sobre lagos: el océano vuelve a ser solo el plano a `sea_level`

## [0.10.2] - 2026-12-09

### Added - Docs
- **Archivos modificados**: `AGUA.md`, `project/addons/terrain3d_scatter/VERSION`
- Documento de cómo funcionan lagos y océano, y por qué un lago sobre `sea_level` no se superpone al plano del mar

## [0.10.1] - 2026-12-09

### Fixed - Ocean
- **Archivos modificados**: `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- El océano vuelve a cargar texturas desde `river_water.tres` y solo cambia el shader a `ocean_surface` (fin del bloque blanco)
- Sin huecos rectangulares en la malla: lagos/excludes se atenúan en el shader con borde suave
- Filtro submarino = tinte azul simple; en el viewport 3D del editor (overlay del plugin) y en Play (`ColorRect`)

## [0.10.0] - 2026-12-09

### Added - Ocean
- **Archivos modificados**: `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.h`, `src/scatter_editor_plugin.cpp`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- `ocean_swash`: espuma de playa que avanza y retrocede donde el mar toca la orilla (solo `ocean_surface`; lagos intactos)
- Exclusión automática de lagos `auto_lake` en la malla del clipmap + puntos manuales (**Place ocean excludes**) con radio configurable

### Fixed - Ocean
- **Archivos modificados**: `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/materials/underwater_filter.gdshader`
- Huecos de exclusión se recalculan en el anillo Near al mover la cámara para no tapar lagos
- Filtro submarino usable en Play: `BackBufferCopy` + detección bajo `sea_level`/lago (sigue sin efecto en el viewport del editor)

## [0.9.2] - 2026-12-09

### Fixed - Ocean
- **Archivos modificados**: `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`, `project/addons/terrain3d_scatter/materials/ocean_surface.tres`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- El océano vuelve a verse como agua: `ocean_surface` es el mismo look que los lagos (`river_water` no se edita)
- Sin hueco rectangular al moverse: ya no se recortan lagos en la malla
- El clipmap no tapa los lagos: `depth_draw_never` + `sorting_offset` (el plano del mar ya no escribe depth delante de ellos)

## [0.9.1] - 2026-12-09

### Fixed - Lakes
- **Archivos modificados**: `project/addons/terrain3d_scatter/materials/river_water.gdshader`, `src/terrain_scatter.cpp`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- Revertido `river_water` a su versión sin océano: los lagos/ríos ya no comparten cambios del mar

### Fixed - Ocean
- **Archivos modificados**: `project/addons/terrain3d_scatter/materials/ocean_surface.gdshader`, `project/addons/terrain3d_scatter/materials/ocean_surface.tres`, `src/terrain_scatter.cpp`
- El océano usa material propio `ocean_surface` (breath/swash); far usa el mismo shader barato (sin bloques café/blanco)

## [0.9.0] - 2026-12-09

### Fixed - Ocean
- **Archivos modificados**: `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/materials/river_water.gdshader`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Menos lag: radios tope (near 220 / mid 700 / far 1600), malla más gruesa y al mover la cámara solo se regenera el anillo near
- Fondo más azul (absorción/scatter del océano) para que el lecho no se vea como rejilla blanca cruda

### Added - Ocean water
- **Archivos modificados**: `project/addons/terrain3d_scatter/materials/river_water.gdshader`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `doc_classes/TerrainScatter.xml`, `README.md`
- `ocean_breath`: la superficie sube y baja despacio; `ocean_swash`: espuma de playa que avanza y retrocede (olas que llegan de a pocas)

## [0.8.0] - 2026-12-09

### Changed - Ocean
- **Archivos modificados**: `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Near/mid usan el mismo `river_water` que ríos y lagos, con grupo **Ocean water** (velocidad, fuerza, tamaño, espuma, refracción, reflectividad, cáusticas, orilla)
- Far LOD es solo un bloque estático del color del mar; se eliminaron los controles del shader de océano aparte que salía blanco

## [0.7.1] - 2026-12-08

### Fixed - Ocean
- **Archivos modificados**: `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/materials/ocean_water.gdshader`, `README.md`, `project/addons/terrain3d_scatter/VERSION`
- El material del océano se carga como los lagos (con fallback) para que deje de verse como un plano blanco cuadriculado
- El océano abre huecos sobre los lagos generados para no taparlos al mover la cámara

## [0.7.0] - 2026-12-08

### Added - Ocean
- **Archivos modificados**: `src/core/ocean_waves.h`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/materials/ocean_water.gdshader`, `project/addons/terrain3d_scatter/materials/ocean_water.tres`, `project/addons/terrain3d_scatter/materials/underwater_filter.gdshader`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Océano aparte de los lagos: clipmap near/mid/far centrado en cámara, shader con LOD (refracción/espuma solo cerca), `sea_level` y controles de oleaje
- API `get_ocean_height_at` / `get_water_at` (misma ola que el shader) para boyancia de barco/jugador en el proyecto del juego
- Filtro visual bajo el agua (overlay propio) en Play para lago u océano

### Changed - Lake water
- **Archivos modificados**: `src/terrain_scatter.h`, `doc_classes/TerrainScatter.xml`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- `lake_muffle_audio` queda apagado por defecto hasta que el juego tenga ruido ambiental

## [0.6.2] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/materials/river_water.gdshader`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- El vertedero ya no confunde el borde de la ventana con el borde del estanque (una semilla vuelve a llenar toda la cubeta); semillas solapadas se fusionan en un solo lago
- Revertido el tinte/reflectividad extra por profundidad que ensuciaba el agua; el shader de río ya colorea el fondo por absorción al mirar hacia abajo

## [0.6.1] - 2026-12-08

### Fixed - Lake water
- **Archivos modificados**: `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/VERSION`
- Corregida la API de `AudioEffectLowPassFilter` (`set_cutoff`) para que compile con godot-cpp 4.7

## [0.6.0] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.cpp`, `tests/core_test.cpp`
- `lake_fill` al máximo vuelve a llenar hasta casi el vertedero; ya no lo corta un `lake_water_level` antiguo

### Added - Lake water
- **Archivos modificados**: `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/materials/river_water.gdshader`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Tinte azul y menos reflectividad según profundidad relativa del lago; `lake_muffle_audio` aplica low-pass al bus Master si la cámara está bajo el agua en runtime

## [0.5.0] - 2026-12-08

### Added - Lake water
- **Archivos modificados**: `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Grupo Inspector **Lake water** con sliders de olas, velocidad, espuma, refracción, reflectividad, cáusticas y orilla (mismo shader que TerrainPath), con valores calmados por defecto

## [0.4.0] - 2026-12-08

### Added - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Slider `lake_fill` (0.05–1) para subir o bajar el agua tras Generate; recalcula con las últimas semillas y el terreno actual (útil si se alzaron las orillas)

## [0.3.0] - 2026-12-08

### Changed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.h`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Generate lakes llena cubetas cerradas hasta el vertedero natural (spill); `lake_water_level` es solo un tope opcional
- En Inspector → Lakes quedan solo Place lake seeds, Generate lakes y Clear lake seeds; se quitó Add lake seed y los botones duplicados de la toolbar

## [0.2.3] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.h`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Se eliminó el fill a semilla+profundidad que creaba un disco flotante; solo cota absoluta, rechazo si se derrama, Add lake seed marca el punto en el viewport y sube `lake_water_level` al suelo+1 m

## [0.2.2] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.h`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- El fill ya no salta a un bache lejano ni genera un cuadrado minúsculo: inunda desde la semilla (cota absoluta o semilla+1.5 m), con radio máximo, rechazo de terreno plano y malla por celdas en el sitio correcto

## [0.2.1] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `README.md`, `STEPS.md`, `doc_classes/TerrainScatter.xml`, `project/addons/terrain3d_scatter/VERSION`
- Generate lakes ya no falla en silencio cuando `lake_water_level` (-1.5 m) está por debajo del suelo de la cubeta: rellena con profundidad de respaldo sobre el mínimo local y avisa en Output si no hay depresión

## [0.2.0] - 2026-12-08

### Added - Lakes
- **Archivos modificados**: `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.cpp`, `project/addons/terrain3d_scatter/VERSION`
- En el Inspector (grupo Lakes) hay Add lake seed (apunta la cámara a la cubeta) y Clear lake seeds, además de Generate lakes, para no depender de encontrar la barra inferior del viewport 3D

## [0.1.1] - 2026-12-08

### Fixed - Lakes
- **Archivos modificados**: `src/terrain_scatter.cpp`, `project/addons/terrain3d_scatter/VERSION`
- El build de MSVC fallaba al convertir el nombre de uniformes del shader a `StringName`; ahora se aplican los parámetros de agua calmada directamente

## [0.1.0] - 2026-12-08

### Added - Lakes
- **Archivos modificados**: `src/core/lake_fill.h`, `src/terrain_scatter.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.h`, `src/scatter_editor_plugin.cpp`, `tests/core_test.cpp`, `doc_classes/TerrainScatter.xml`, `README.md`, `STEPS.md`, `project/addons/terrain3d_scatter/VERSION`
- Se añadió la colocación temporal de semillas en el visor y la generación reversible de lagos por flood-fill bajo una cota Y absoluta, con mallas de agua calma que sustituyen solo los lagos automáticos al regenerar
- Se añadieron controles de toolbar e inspector, documentación y pruebas sintéticas para crear cuencas sin inundar terrenos planos en Y=0
