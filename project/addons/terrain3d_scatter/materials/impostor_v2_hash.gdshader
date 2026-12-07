// Octahedral impostor of leaves with alpha hash (see impostor_v2.gdshaderinc).
shader_type spatial;
render_mode cull_disabled, depth_draw_opaque;

#define IMPOSTOR_ALPHA_HASH
#include "res://addons/terrain3d_scatter/materials/impostor_v2.gdshaderinc"
