## NOTAS PARA EL USUARIO:

## Tras cada cambio de C++ o tooltips (src/*.cpp, src/*.h), ejecutar en la terminal esto para recompilar:

´py -m SCons platform=windows target=template_debug api_version=4.7´  

**importante: ESTO SE EJECUTA POR EL USUARIO MANUALMENTE, NINGUNA IA PUEDE OCUPAR LA TERMINAL SIN AUTORIZACIÓN"

## Luego re-abrir godot para que cargue el addon actualizado. 
- Verificación: La terminal muestra scons: done building targets. sin errores en rojo y la fecha de modificación del .dll cambia a la hora actual.

## Si solo se han modificado shaders, materiales o scripts (*.gdshader, .tres, .gd), no es necesario recompilar (ni cerrar Godot ni correr SCons). Solo guarda en Cursor (Ctrl + S) y al volver a la ventana de Godot el cambio se recarga automáticamente.

### Está conectado mediante SymbolicLink a "C:\Users\bianc\OneDrive\Documents\test-scatter\addons\terrain3d_scatter" para hacer las pruebas.

### Proyecto vinculado al repositorio fork: https://github.com/Biank123/experimental_terrain3d

--------------------------------------------------------------

## NOTAS PARA CURSOR:

# Roadmap de Exploración Técnica: 

### Contexto general para Cursor:
Estamos modificando una GDExtension en C++17 para Godot 4.7+ (Terrain3D Scatter). Toda modificación en src/ debe mantener compatibilidad con el sistema de historial Undo/Redo del editor, el cálculo no destructivo del terreno (TerrainScatter) y la edición manual posterior mediante los gizmos existentes en src/scatter_outline_editor.*.

## Punto 1: 
- Generación procedural de ríos por descenso de pendiente (Downhill Pathfinding)
### Estado: DESCARTADO (2026-12-08)
- No se implementa. El código de Generate rivers / Trace to sea / `path_trace` fue retirado en 0.12.0. Los ríos se siguen editando a mano (TerrainPath River + simulación).
### Objetivo (histórico, no hacer): 
- Añadir un botón en el panel de herramientas del editor (Path tools en src/scatter_inspector.cpp / src/terrain_path.cpp) que genere automáticamente el trazado completo de un río desde un punto de origen (spring) hasta alcanzar la cota del mar (Y <= sea_level) o un cuerpo de agua, manteniendo el nodo resultante 100 % editable de forma manual.

### Comportamiento esperado:

El usuario coloca un TerrainPath en modo River (o selecciona el punto inicial en una zona alta).

Al presionar el botón "Trace to Sea Level", el algoritmo consulta el mapa de alturas de Terrain3D de forma iterativa.

En cada paso evalúa el gradiente de pendiente (vecindario radial/cuadrícula) para avanzar cuesta abajo, aplicando inercia direccional y ruido de erosión/meandros (curling) para evitar zigzags artificiales y estancamientos en micro-depresiones locales (necesita lógica de escape de mínimos locales o excavación progresiva).

Al llegar a sea_level, finaliza la curva, asigna los puntos generados al TerrainPath (con suavizado automático Auto) y dispara el esculpido del cauce.

El usuario puede arrastrar, borrar o ajustar cualquier punto generado después de ejecutar el botón.

Archivos clave a revisar en Cursor: src/terrain_path.h, src/terrain_path.cpp, src/scatter_inspector.cpp y src/core/.

## Punto 2: 
- Trazado de caminos por puntos de control (Waypoints) y bifurcaciones automáticas
### Estado: DESCARTADO (2026-12-08)
- No se implementa. El dibujo manual de caminos con los gizmos de `TerrainPath` del addon es suficiente.
### Objetivo (histórico, no hacer): 
- Permitir marcar una secuencia de puntos o zonas clave en el terreno para generar un camino (TerrainPath en modo Road) que los conecte automáticamente, soportando desde tramos rectos hasta rutas curvas y redes bifurcadas.

### Comportamiento esperado:
- 2 puntos marcados: Genera una conexión directa (línea recta ajustada al perfil del terreno o suavizada).
- 3 o más puntos marcados: Genera una ruta continua que interpela y atraviesa los puntos en orden, suavizando las curvas según la topografía (bank_angle, max_cut) para evitar pendientes imposibles.
- Detección de bifurcaciones (Intersecciones): Si al trazar o conectar puntos se selecciona un punto perteneciente a otro TerrainPath existente (o se cruza dentro de un umbral de distancia), el sistema debe crear un nodo/ramal conectado limpiamente al camino principal (similar a la lógica de ramas de ríos, pero adaptado a intersecciones viales sin cortes bruscos en la malla ni en el pintado de texturas).
- El trazado resultante queda como un TerrainPath estándar editable con los gizmos del visor 3D.

Archivos clave a revisar en Cursor: src/terrain_path.cpp, src/scatter_outline_editor.cpp y src/scatter_inspector.cpp.

## Punto 3: EN PROGRESO
- Creación de lagos mediante semillas y flood-fill a una cota absoluta.
### Enfoque implementado:
- Solo en **Inspector → Lakes**: **Place lake seeds**, **Generate lakes**, **Clear lake seeds**, más el slider **lake_fill** (0–1) para subir/bajar el agua tras generar (reescribe el lago con las últimas semillas y el terreno actual).
- **Generate lakes** detecta el vertedero (spill) y llena según `lake_fill`. `lake_water_level` es un tope Y absoluto opcional.
- Grupo **Lake water**: mismos multiplicadores de shader que TerrainPath (olas, velocidad, espuma, refracción, reflectividad, cáusticas, orilla), en vivo sobre los lagos generados.
- El color del fondo con la profundidad lo da la absorción del shader al mirar el lecho (una sola malla). `lake_muffle_audio` atenúa el audio bajo el agua en runtime.
- Valles abiertos que drenan no retienen agua. Regenerar sustituye solo lagos automáticos (undoable).

### Pendiente:
- Evaluar esculpido no destructivo de orillas, humedad y texturas de fondo.
- Evaluar la conexión de TerrainPath con los lagos sin escalones ni conflictos de altura.

Archivos clave: `src/core/lake_fill.h`, `src/terrain_scatter.cpp`, `src/scatter_editor_plugin.cpp` y `project/addons/terrain3d_scatter/materials/river_water.gdshader`.

## Punto 4: 
- Análisis de viabilidad y prototipo de Océano en la extensión
### Objetivo: 
- Evaluar arquitectónicamente si conviene integrar un sistema de océano dentro de esta GDExtension en C++ o mantenerlo como un sistema externo acoplado al TerrainScatter.

#### Puntos a analizar y probar en el código:

- Limitación actual: TerrainPath y la simulación 2D (shallow water) usan mallas lineales sin LOD por distancia y simulación de alto costo por celda, lo cual es inviable para escalas de kilómetros de mar abierto.

#### Enfoque de prototipo si se integra en el addon:

- Definir un parámetro global de nivel del mar (sea_level) en TerrainScatter para que todas las reglas de vegetación (scatter), excavación de ríos y generación de playas conozcan automáticamente dónde empieza el agua sin configurarlo capa por capa.

- Evaluar la generación de una malla de océano basada en Clipmap o anillos concéntricos centrados en la cámara (desde C++ o shader de vértices) frente a usar un MeshInstance3D independiente.

- Crear una zona de transición (estuario/desembocadura) donde el shader river_water.gdshader mezcle su transparencia y espuma al cruzar sea_level para evitar cortes visuales con el shader del océano.

Archivos clave a revisar en Cursor: src/terrain_scatter.h, src/terrain_scatter.cpp, src/scatter_stream.cpp (para ver cómo el addon ya gestiona geometría/instancias alrededor de la cámara) y project/addons/terrain3d_scatter/materials/.


## Punto 5: 
- Auditoría y optimización profunda de las funciones nativas del addon (Culling, LOD, Streaming y Colisiones)
### Objetivo: 
- Perfilar (profile) y optimizar los sistemas que el addon original ya ejecuta, reduciendo el tiempo de CPU en el hilo principal, las llamadas de dibujo (draw calls) y el consumo de memoria/VRAM sin alterar la calidad visual ni el determinismo de la generación.

#### Áreas concretas de optimización a investigar y mejorar en C++:
- Escritura rápida en Terrain3D (Eliminar cuello de botella de Variant):
- Problema actual: El README advierte que escribir celdas muy densas consume tiempo en el hilo principal porque usa la API basada en Variant de Terrain3D (apply_budget_ms).
- Meta: Analizar si es posible agrupar (batch) las transformaciones en bloques contiguos o reducir asignaciones de memoria dinámicas durante el write-back en src/terrain_scatter.cpp para minimizar los picos de frame time al regenerar celdas.
- Culling multinivel y sombras en capas Streamed (stream_near_camera):

### Problema actual: 
- Las capas transmitidas dinámicamente alrededor de la cámara (src/scatter_stream.cpp) se calculan en un radio esférico alrededor de la cámara y no aprovechan el shadow impostor LOD de Terrain3D.
- Meta: Implementar Frustum Culling anticipado y Occlusion/Distance Culling por densidad (reducir gradualmente la densidad de celdas dentro del cono trasero de la cámara o detrás de crestas pronunciadas del mapa de alturas) y desactivar el cast shadows en instancias pequeñas/lejanas de capas streamed para ahorrar pasos de renderizado de sombras (shadow passes).

#### Optimización de LODs, Impostores y Batching de Materiales:
- Meta: Revisar src/scatter_lod.cpp y los shaders de impostores (impostor.gdshader / impostor_v2.gdshader) para optimizar el tamaño de atlas de texturas (compresión VRAM), reducir el overdraw por alfa (alpha-scissor vs alpha-hash según distancia) y asegurar que el wind shader (scatter_wind.gdshaderinc) corte sus cálculos de vértices más allá de una distancia configurable de la cámara.

#### Optimización de Colisiones Dinámicas (TerrainCollider):
- Meta: En src/terrain_collider.cpp, reducir el radio activo de creación de cuerpos físicos en el PhysicsServer3D usando predicción por dirección/velocidad del jugador (follow_target) en lugar de un radio omnidireccional fijo, y reutilizar shapes escaladas con mayor tolerancia (scale_step) para evitar saturar el broadphase de físicas.

#### Simulación de Ríos y Mallas de Agua (TerrainPath):
- Meta: Añadir generación de LODs o reducción adaptativa de vértices (mesh_spacing y mesh_cross_segments) en tramos rectos o lejanos de ríos y caminos, y optimizar los compute shaders de simulación 2D para que detengan automáticamente el cálculo en celdas donde la velocidad del agua converja a estado estacionario.

Archivos clave a revisar en Cursor: src/terrain_scatter.cpp, src/scatter_stream.cpp, src/scatter_lod.cpp, src/terrain_collider.cpp y project/addons/terrain3d_scatter/materials/.

Criterio de validación: Comparar métricas antes y después usando el Profiler de Godot (Frame Time, Physics Time, Draw Calls y Video RAM) y TerrainScatter.debug_log sobre una misma escena de prueba de alta densidad; cualquier cambio que no demuestre una ganancia medible o introduzca stuttering se descarta.


## ⚠️ REGLA CRÍTICA DE RENDIMIENTO Y ARQUITECTURA (NO NEGOCIABLE)
La optimización de rendimiento tiene prioridad absoluta sobre cualquier funcionalidad. El objetivo central de esta extensión en C++ es mantener tiempos de respuesta fluidos en el editor y un costo mínimo de CPU, GPU y memoria en tiempo de ejecución (runtime).

### Criterio de aceptación: 
- Si cualquiera de los objetivos anteriores (ríos procedurales, caminos conectados, lagos o prototipo de océano) resulta funcionalmente posible pero degrada los FPS, dispara los tiempos de frame (frame time), bloquea el hilo principal del editor, genera mallas excesivamente densas sin LOD/culling o consume memoria/VRAM desproporcionada, el objetivo se considera NO LOGRADO y la implementación debe descartarse o rediseñarse.

### Directrices obligatorias en cada implementación:

- Cero impacto innecesario en runtime: Siempre que sea posible, los cálculos pesados (trazado de rutas, esculpido, intersecciones, horneado de mallas) deben ejecutarse exclusivamente en el editor y almacenarse en los datos estáticos del terreno o mallas precalculadas.

- Evaluación incremental y espacial: Nunca procesar el terreno completo; operar estrictamente sobre las celdas de 32 m o el bounding box afectado, reutilizando la caché por capas y los hilos secundarios (WorkerThreadPool) existentes en TerrainScatter.

- Geometría y shaders eficientes: Evitar subdivisiones innecesarias en mallas de agua/caminos, respetar el frustum culling, usar clipmaps o LOD por distancia en grandes superficies y evitar simulaciones 2D costosas donde una solución analítica o de shader sea suficiente.