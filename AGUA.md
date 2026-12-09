# Lagos y océano

Estado actual del addon (`experimental_terrain3d`). Actualizar este archivo cuando cambie el comportamiento.

## Lagos

Un lago no es “agua a una altura fija del mundo”. Es el relleno de una **cubeta cerrada**:

1. **Place lake seeds**: clic en el fondo de la cubeta.
2. **Generate lakes**: desde cada seed sube el agua hasta el punto de desborde (spill). Si el valle está abierto y drena, no retiene agua.
3. `lake_fill` (0–1) elige qué fracción de esa cubeta se llena (entre el fondo y el spill).
4. La superficie queda en `water_y` de esa cubeta. **No usa `sea_level`.**

El material es `river_water` (el mismo de los ríos). El shader de océano no se aplica a los lagos.

## Océano

El océano **no** busca costas ni cubetas. Es un **plano a `sea_level`** (Y global) en todo el mapa.

Lo que se dibuja es una ventana alrededor de la cámara (clipmap):

| Anillo | Rol |
|--------|-----|
| Near | Detalle cerca de la cámara |
| Mid | Intermedio |
| Far | Más grueso, más lejos |

Esa ventana **se mueve con la cámara** (snap en XZ). No es un océano fijo del mapa que se genera delante y se oculta detrás. El LOD es “anillos más baratos lejos”, no “celdas del mundo que aparecen y desaparecen”.

En un mapa plano por debajo de `sea_level`, al moverte el clipmap te sigue y el mar cubre lo que entra en vista. Semánticamente el nivel del mar es global; la malla solo existe cerca de la cámara.

Material: duplicate de `river_water.tres` (texturas) + `set_shader(ocean_surface.gdshader)` al estilo del viento. Si tras el swap faltan texturas, se aborta y se queda en river_water (nunca losa blanca). Los lagos no se tocan.

Sliders (**Ocean water**):
- `ocean_refraction`: refracción del fondo (máxima; solo donde hay lecho/objeto).
- `ocean_wave_speed` (0–1): scroll calmado continuo; 0 = quieto.
- `ocean_wave_size`: base; el shader agranda en alta mar y reduce cerca de tierra.
- `ocean_shore`: orilla/pulso; a 0 → cáusticas máximas (inversas).
- `ocean_foam`: borde blanco difuminado en el contacto con tierra.
- `ocean_breath` / `ocean_swash`: sube-baja y lavado de playa.

## Nivel del mar y lagos

Los lagos **no tienen** que estar siempre sobre el nivel del mar en el código: su altura sale de la cubeta.

En la práctica conviene que sí lo estén:

- La tierra de interior queda **por encima** de `sea_level`.
- El plano del océano queda **debajo** de esa tierra, así que no se ve encima del lago.
- La costa es donde el terreno **cruza** `sea_level`. Ahí el mar se ve y la orilla tiene sentido.
- Un lago cuya superficie (`water_y`) queda **por debajo** de `sea_level` comparte el mismo plano que el océano: el mar lo tapa. Eso no es un fallo del lago; es el plano global atravesando la cubeta.

Si los lagos interiores se esculpen en cubetas **sobre** el nivel del mar, no hace falta recortar el océano para que no se superpongan.

## Puntos de exclusión

Quitados. No recortan el océano. Para que un lago interior no quede bajo el plano del mar, su cubeta tiene que estar **por encima** de `sea_level`.
