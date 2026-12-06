#include "scatter_lod.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

#include <godot_cpp/classes/area3d.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/base_material3d.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/collision_object3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_toaster.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/importer_mesh.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/shape3d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "core/auto_lod.h"
#include "scatter_inspector.h"
#include "scatter_resources.h"
#include "scatter_wind.h"

using namespace godot;

static const char *META = "scatter_lod_original"; // on the Terrain3D mesh asset: what to put back
static const char *SHADER_PATH = "res://addons/terrain3d_scatter/materials/impostor.gdshader";

namespace {

sc::V3 to_v3(const Vector3 &v) { return { v.x, v.y, v.z }; }
Vector3 to_vec(const sc::V3 &v) { return Vector3(v.x, v.y, v.z); }

Transform3D relative_xform(Node *p_node, Node *p_root) {
	Transform3D t;
	for (Node *n = p_node; n && n != p_root; n = n->get_parent())
		if (Node3D *n3 = Object::cast_to<Node3D>(n)) t = n3->get_transform() * t;
	return t;
}

// Terrain3D's choice of the mesh it draws: the lowest "...LOD<digit>" MeshInstance3D, else the first one.
MeshInstance3D *drawn_mesh(Node *p_root) {
	MeshInstance3D *best = nullptr;
	int best_digit = 100;
	TypedArray<Node> lods = p_root->find_children("*LOD?", "MeshInstance3D", true, false);
	for (int i = 0; i < lods.size(); i++) {
		MeshInstance3D *m = Object::cast_to<MeshInstance3D>((Object *)lods[i]);
		if (!m) continue;
		const String n = m->get_name();
		const int d = (int)n.unicode_at(n.length() - 1) - '0';
		if (d >= 0 && d < best_digit) {
			best_digit = d;
			best = m;
		}
	}
	if (best) return best;
	if (MeshInstance3D *m = Object::cast_to<MeshInstance3D>(p_root)) return m;
	TypedArray<Node> all = p_root->find_children("*", "MeshInstance3D", true, false);
	return all.is_empty() ? nullptr : Object::cast_to<MeshInstance3D>((Object *)all[0]);
}

// p_src[order[i] * stride + c] for every i, c
template <typename PA>
PA gather(const PA &p_src, int p_stride, const std::vector<int> &p_order) {
	PA out;
	out.resize((int64_t)p_order.size() * p_stride);
	for (size_t i = 0; i < p_order.size(); i++)
		for (int c = 0; c < p_stride; c++) out.set((int64_t)i * p_stride + c, p_src[(int64_t)p_order[i] * p_stride + c]);
	return out;
}

// Surface arrays with only the vertices p_indices uses, re-indexed.
Array compact_surface(const Array &p_arrays, const PackedInt32Array &p_indices) {
	const PackedVector3Array verts = p_arrays[Mesh::ARRAY_VERTEX];
	const int64_t vc = verts.size();
	std::vector<int> remap((size_t)vc, -1), order;
	PackedInt32Array idx;
	idx.resize(p_indices.size());
	for (int64_t i = 0; i < p_indices.size(); i++) {
		const int v = p_indices[i];
		if (remap[v] < 0) {
			remap[v] = (int)order.size();
			order.push_back(v);
		}
		idx.set(i, remap[v]);
	}
	Array out;
	out.resize(Mesh::ARRAY_MAX);
	for (int k = 0; k < Mesh::ARRAY_MAX; k++) {
		const Variant a = p_arrays[k];
		if (k == Mesh::ARRAY_INDEX || a.get_type() == Variant::NIL) continue;
		switch (a.get_type()) {
			case Variant::PACKED_VECTOR3_ARRAY: {
				const PackedVector3Array s = a;
				out[k] = gather(s, (int)(s.size() / std::max<int64_t>(1, vc)), order);
			} break;
			case Variant::PACKED_VECTOR2_ARRAY: {
				const PackedVector2Array s = a;
				out[k] = gather(s, (int)(s.size() / std::max<int64_t>(1, vc)), order);
			} break;
			case Variant::PACKED_COLOR_ARRAY: {
				const PackedColorArray s = a;
				out[k] = gather(s, (int)(s.size() / std::max<int64_t>(1, vc)), order);
			} break;
			case Variant::PACKED_FLOAT32_ARRAY: {
				const PackedFloat32Array s = a;
				out[k] = gather(s, (int)(s.size() / std::max<int64_t>(1, vc)), order);
			} break;
			case Variant::PACKED_INT32_ARRAY: {
				const PackedInt32Array s = a;
				out[k] = gather(s, (int)(s.size() / std::max<int64_t>(1, vc)), order);
			} break;
			case Variant::PACKED_BYTE_ARRAY: {
				const PackedByteArray s = a;
				out[k] = gather(s, (int)(s.size() / std::max<int64_t>(1, vc)), order);
			} break;
			default:
				break;
		}
	}
	out[Mesh::ARRAY_INDEX] = idx;
	return out;
}

struct Level {
	Ref<ArrayMesh> mesh;
	float error = 0.f; // m, unscaled
	int triangles = 0;
};

// The simplified levels of p_mesh (not the full mesh itself).
std::vector<Level> simplify(const Ref<Mesh> &p_mesh, int p_levels, int &r_full_triangles) {
	r_full_triangles = 0;
	std::vector<Level> out;
	Ref<ImporterMesh> im;
	im.instantiate();
	std::vector<int> full;
	std::vector<int> surf; // surface index in the source mesh
	ArrayMesh *am = Object::cast_to<ArrayMesh>(p_mesh.ptr());
	for (int s = 0; s < p_mesh->get_surface_count(); s++) {
		if (am && am->surface_get_primitive_type(s) != Mesh::PRIMITIVE_TRIANGLES) continue;
		Array arr = p_mesh->surface_get_arrays(s);
		const PackedVector3Array v = arr[Mesh::ARRAY_VERTEX];
		if (v.is_empty()) continue;
		PackedInt32Array idx = arr[Mesh::ARRAY_INDEX];
		if (idx.is_empty()) { // not indexed: one index per vertex
			idx.resize(v.size());
			for (int64_t i = 0; i < v.size(); i++) idx.set(i, (int)i);
			arr[Mesh::ARRAY_INDEX] = idx;
		}
		const uint64_t flags = am ? (am->surface_get_format(s) & ~(uint64_t)((1 << Mesh::ARRAY_MAX) - 1)) : 0;
		im->add_surface(Mesh::PRIMITIVE_TRIANGLES, arr, TypedArray<Array>(), Dictionary(), p_mesh->surface_get_material(s), String(), flags);
		full.push_back((int)idx.size());
		surf.push_back(s);
		r_full_triangles += (int)idx.size() / 3;
	}
	if (full.empty() || p_levels <= 0) return out;
	im->generate_lods(25.f, 60.f, Array());
	std::vector<std::vector<sc::LodStep>> steps(full.size());
	for (int s = 0; s < (int)full.size(); s++)
		for (int l = 0; l < im->get_surface_lod_count(s); l++)
			steps[s].push_back({ 2.f * im->get_surface_lod_size(s, l), (int)im->get_surface_lod_indices(s, l).size() }); // 2x: the measured error is up to twice the reported size
	for (const sc::LodLevel &L : sc::pick_lod_levels(full, steps, p_levels)) {
		Level lv;
		lv.mesh.instantiate();
		lv.error = L.error;
		lv.triangles = L.indices / 3;
		for (int s = 0; s < (int)full.size(); s++) {
			const Array arr = im->get_surface_arrays(s);
			const PackedInt32Array idx = L.pick[s] < 0 ? PackedInt32Array(arr[Mesh::ARRAY_INDEX]) : im->get_surface_lod_indices(s, L.pick[s]);
			const uint64_t flags = am ? (am->surface_get_format(surf[s]) & ~(uint64_t)((1 << Mesh::ARRAY_MAX) - 1)) : 0;
			lv.mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, compact_surface(arr, idx), Array(), Dictionary(), flags);
			lv.mesh->surface_set_material(s, im->get_surface_material(s));
			if (am) lv.mesh->surface_set_name(s, am->surface_get_name(surf[s]));
		}
		out.push_back(lv);
	}
	return out;
}

struct Impostor {
	Ref<Image> albedo, normal;
	Vector3 center;
	float radius = 1.f;
};

// Renders p_views x p_views views of the mesh (each p_res pixels): albedo with Godot's unshaded debug view, object
// space normals from the normal buffer debug view (view-space normals, rgb * 2 - 1).
// p_inner_shade 0..1: the albedo darkens by up to this much deep inside the silhouette (a crown shades itself; a flat
// card can't).
void inner_shade(const Ref<Image> &p_albedo, int p_views, int p_res, float p_inner_shade) {
	if (p_inner_shade <= 0.f) return;
	const int W = p_views * p_res, F = p_res;
	PackedByteArray px = p_albedo->get_data();
	uint8_t *a = px.ptrw();
	std::vector<float> d((size_t)F * F);
	const float D = 1.4142f, reach = 0.12f * F; // full shade this far (in texels) from the edge
	for (int fj = 0; fj < p_views; fj++)
		for (int fi = 0; fi < p_views; fi++) {
			auto at = [&](int x, int y) -> uint8_t * { return a + (((int64_t)(fj * F + y) * W) + fi * F + x) * 4; };
			for (int y = 0; y < F; y++)
				for (int x = 0; x < F; x++) d[(size_t)y * F + x] = at(x, y)[3] >= 128 ? 1e9f : 0.f;
			auto g = [&](int x, int y) { return (x < 0 || y < 0 || x >= F || y >= F) ? 0.f : d[(size_t)y * F + x]; };
			for (int y = 0; y < F; y++) // two-pass chamfer distance to the nearest empty texel
				for (int x = 0; x < F; x++) {
					float &c = d[(size_t)y * F + x];
					if (c > 0.f) c = std::min({ c, g(x - 1, y) + 1.f, g(x, y - 1) + 1.f, g(x - 1, y - 1) + D, g(x + 1, y - 1) + D });
				}
			for (int y = F - 1; y >= 0; y--)
				for (int x = F - 1; x >= 0; x--) {
					float &c = d[(size_t)y * F + x];
					if (c > 0.f) c = std::min({ c, g(x + 1, y) + 1.f, g(x, y + 1) + 1.f, g(x + 1, y + 1) + D, g(x - 1, y + 1) + D });
				}
			for (int y = 0; y < F; y++)
				for (int x = 0; x < F; x++) {
					const float t = std::min(1.f, d[(size_t)y * F + x] / reach);
					const float k = 1.f - p_inner_shade * t * t * (3.f - 2.f * t);
					uint8_t *p = at(x, y);
					for (int c = 0; c < 3; c++) p[c] = (uint8_t)std::lround(p[c] * k);
				}
		}
	p_albedo->set_data(W, W, false, Image::FORMAT_RGBA8, px);
}

String bake_impostor(const Ref<Mesh> &p_mesh, const Ref<Material> &p_override, int p_views, int p_res, bool p_hemi, Impostor &r) {
	SceneTree *tree = Object::cast_to<SceneTree>(Engine::get_singleton()->get_main_loop());
	if (!tree || !tree->get_root()) return "no scene tree to render in";
	// the views are centred on the bounding box and wide enough for the farthest vertex (tighter than the box's corner)
	const AABB ab = p_mesh->get_aabb();
	r.center = ab.get_center();
	float far2 = 0.f;
	for (int s = 0; s < p_mesh->get_surface_count(); s++) {
		const Array arr = p_mesh->surface_get_arrays(s);
		const PackedVector3Array v = arr[Mesh::ARRAY_VERTEX];
		for (int64_t i = 0; i < v.size(); i++) far2 = std::max(far2, (v[i] - r.center).length_squared());
	}
	r.radius = std::max(0.01f, far2 > 0.f ? std::sqrt(far2) * 1.01f : 0.5f * ab.size.length());
	const int N = p_views, F = p_res, total = N * N, batch = std::min(total, 36);

	Node *holder = memnew(Node);
	tree->get_root()->add_child(holder);
	Ref<World3D> world;
	world.instantiate();
	std::vector<SubViewport *> vps;
	std::vector<Camera3D *> cams;
	for (int b = 0; b < batch; b++) {
		SubViewport *vp = memnew(SubViewport);
		vp->set_size(Vector2i(F, F));
		vp->set_world_3d(world);
		vp->set_transparent_background(true);
		vp->set_update_mode(SubViewport::UPDATE_ALWAYS);
		// plain rendering whatever the project uses: FSR 2 (and TAA) lose the alpha channel and blend frames over time,
		// MSAA / screen-space AA blur the edges, and Godot's own mesh LOD would capture a reduced mesh
		vp->set_scaling_3d_mode(Viewport::SCALING_3D_MODE_BILINEAR);
		vp->set_scaling_3d_scale(1.f);
		vp->set_msaa_3d(Viewport::MSAA_DISABLED);
		vp->set_screen_space_aa(Viewport::SCREEN_SPACE_AA_DISABLED);
		vp->set_use_taa(false);
		vp->set_use_debanding(false);
		vp->set_mesh_lod_threshold(0.f);
		vp->set_use_occlusion_culling(false);
		holder->add_child(vp);
		Camera3D *cam = memnew(Camera3D);
		cam->set_projection(Camera3D::PROJECTION_ORTHOGONAL);
		cam->set_size(2.f * r.radius);
		cam->set_near(0.01f * r.radius);
		cam->set_far(4.f * r.radius);
		vp->add_child(cam);
		cam->set_current(true);
		vps.push_back(vp);
		cams.push_back(cam);
	}
	MeshInstance3D *mi = memnew(MeshInstance3D);
	mi->set_mesh(p_mesh);
	if (p_override.is_valid()) mi->set_material_override(p_override);
	vps[0]->add_child(mi);

	RenderingServer *rs = RenderingServer::get_singleton();
	r.albedo = Image::create_empty(N * F, N * F, false, Image::FORMAT_RGBA8);
	PackedByteArray nbytes;
	nbytes.resize((int64_t)N * F * N * F * 4);
	nbytes.fill(0);
	bool warmed = false;
	for (int pass = 0; pass < 2; pass++) {
		for (SubViewport *vp : vps) {
			vp->set_debug_draw(pass == 0 ? Viewport::DEBUG_DRAW_UNSHADED : Viewport::DEBUG_DRAW_NORMAL_BUFFER);
			vp->set_use_hdr_2d(pass == 1); // the normals as they are (no conversion to sRGB)
		}
		for (int start = 0; start < total; start += batch) {
			for (int b = 0; b < batch; b++) {
				const int k = std::min(start + b, total - 1);
				const sc::V3 d = sc::view_direction(k % N, k / N, N, p_hemi);
				sc::V3 x, y;
				sc::frame_basis(d, x, y);
				// straight to the rendering server: a node's transform change only reaches it at the end of the frame,
				// after this forced draw
				const Transform3D xf(Basis(to_vec(x), to_vec(y), to_vec(d)), r.center + to_vec(d) * (2.f * r.radius));
				cams[b]->set_transform(xf);
				rs->camera_set_transform(cams[b]->get_camera_rid(), xf);
			}
			if (!warmed) {
				rs->force_draw(false, 0.0);
				warmed = true;
			}
			rs->force_draw(false, 0.0);
			for (int b = 0; b < batch && start + b < total; b++) {
				const int k = start + b, i = k % N, j = k / N;
				Ref<Image> img = vps[b]->get_texture()->get_image();
				if (img.is_null() || img->get_width() != F) continue;
				if (pass == 0) {
					img->convert(Image::FORMAT_RGBA8);
					r.albedo->blit_rect(img, Rect2i(0, 0, F, F), Vector2i(i * F, j * F));
					continue;
				}
				img->convert(Image::FORMAT_RGBAF);
				const PackedByteArray raw = img->get_data();
				const float *px = reinterpret_cast<const float *>(raw.ptr());
				const sc::V3 d = sc::view_direction(i, j, N, p_hemi);
				sc::V3 x, y;
				sc::frame_basis(d, x, y);
				uint8_t *dst = nbytes.ptrw();
				for (int py = 0; py < F; py++)
					for (int qx = 0; qx < F; qx++) {
						const float *p = px + ((int64_t)py * F + qx) * 4;
						const float vx = p[0] * 2.f - 1.f, vy = p[1] * 2.f - 1.f, vz = p[2] * 2.f - 1.f;
						const sc::V3 n = sc::normalized({ x.x * vx + y.x * vy + d.x * vz, x.y * vx + y.y * vy + d.y * vz, x.z * vx + y.z * vy + d.z * vz });
						uint8_t *o = dst + (((int64_t)(j * F + py) * N * F) + i * F + qx) * 4;
						o[0] = (uint8_t)std::lround((n.x * 0.5f + 0.5f) * 255.f);
						o[1] = (uint8_t)std::lround((n.y * 0.5f + 0.5f) * 255.f);
						o[2] = (uint8_t)std::lround((n.z * 0.5f + 0.5f) * 255.f);
					}
			}
		}
	}
	holder->queue_free();
	// the normals take the albedo's coverage, then both spread their colour into the empty texels around the
	// object (so filtering and mipmaps don't pull in black)
	const PackedByteArray abytes = r.albedo->get_data();
	uint8_t *dst = nbytes.ptrw();
	for (int64_t i = 3; i < nbytes.size(); i += 4) dst[i] = abytes[i];
	r.normal = Image::create_from_data(N * F, N * F, false, Image::FORMAT_RGBA8, nbytes);
	r.normal->fix_alpha_edges();
	return String(); // the albedo's edges are fixed after inner_shade (finish_texture)
}

Ref<ImageTexture> finish_texture(const Ref<Image> &p_img, bool p_compress, bool p_srgb) {
	p_img->fix_alpha_edges();
	p_img->generate_mipmaps();
	if (p_compress) {
		Ref<Image> c = p_img->duplicate();
		if (c->compress(Image::COMPRESS_BPTC, p_srgb ? Image::COMPRESS_SOURCE_SRGB : Image::COMPRESS_SOURCE_GENERIC) == OK ||
				(c = p_img->duplicate(), c->compress(Image::COMPRESS_S3TC, p_srgb ? Image::COMPRESS_SOURCE_SRGB : Image::COMPRESS_SOURCE_GENERIC) == OK))
			return ImageTexture::create_from_image(c);
	}
	return ImageTexture::create_from_image(p_img);
}

// Does any material of the mesh (or the override) use backlight (p_what 0: leaves let light through) or cut-out
// transparency (1: foliage, whose crown shades itself)?
bool materials_use(const Ref<Mesh> &p_mesh, const Ref<Material> &p_override, int p_what) {
	auto check = [p_what](const Ref<Material> &m) {
		if (BaseMaterial3D *b = Object::cast_to<BaseMaterial3D>(m.ptr()))
			return p_what == 0 ? b->get_feature(BaseMaterial3D::FEATURE_BACKLIGHT) : b->get_transparency() != BaseMaterial3D::TRANSPARENCY_DISABLED;
		if (ShaderMaterial *sm = Object::cast_to<ShaderMaterial>(m.ptr())) {
			Ref<Shader> sh = sm->get_shader();
			return sh.is_valid() && sh->get_code().contains(p_what == 0 ? "BACKLIGHT" : "ALPHA");
		}
		return false;
	};
	if (p_override.is_valid()) return check(p_override);
	for (int s = 0; s < p_mesh->get_surface_count(); s++)
		if (check(p_mesh->surface_get_material(s))) return true;
	return false;
}

Ref<ArrayMesh> impostor_mesh(const Impostor &p_imp, const Ref<Texture2D> &p_albedo, const Ref<Texture2D> &p_normal, int p_views, bool p_hemi, float p_backlight) {
	Array arr;
	arr.resize(Mesh::ARRAY_MAX);
	PackedVector3Array v = { Vector3(-1, -1, 0), Vector3(1, -1, 0), Vector3(1, 1, 0), Vector3(-1, 1, 0) };
	PackedVector3Array n = { Vector3(0, 0, 1), Vector3(0, 0, 1), Vector3(0, 0, 1), Vector3(0, 0, 1) };
	PackedVector2Array uv = { Vector2(0, 1), Vector2(1, 1), Vector2(1, 0), Vector2(0, 0) };
	PackedInt32Array idx = { 0, 2, 1, 0, 3, 2 };
	arr[Mesh::ARRAY_VERTEX] = v;
	arr[Mesh::ARRAY_NORMAL] = n;
	arr[Mesh::ARRAY_TEX_UV] = uv;
	arr[Mesh::ARRAY_INDEX] = idx;
	Ref<ArrayMesh> m;
	m.instantiate();
	m->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arr);
	const Vector3 r3(p_imp.radius, p_imp.radius, p_imp.radius);
	m->set_custom_aabb(AABB(p_imp.center - r3, 2.f * r3)); // the shader moves the card anywhere in this sphere
	Ref<ShaderMaterial> mat;
	mat.instantiate();
	mat->set_shader(ResourceLoader::get_singleton()->load(SHADER_PATH));
	mat->set_shader_parameter("albedo_atlas", p_albedo);
	mat->set_shader_parameter("normal_atlas", p_normal);
	mat->set_shader_parameter("views", (float)p_views);
	mat->set_shader_parameter("hemisphere", p_hemi);
	mat->set_shader_parameter("center", p_imp.center);
	mat->set_shader_parameter("radius", p_imp.radius);
	mat->set_shader_parameter("backlight", p_backlight);
	m->surface_set_material(0, mat);
	return m;
}

// Collision shapes of the original scene, placed relative to its drawn mesh, under one StaticBody3D (TerrainCollider's
// "From scene" reads them from the asset's scene).
void copy_collision(Node *p_src_root, Node3D *p_dst_root) {
	MeshInstance3D *drawn = drawn_mesh(p_src_root);
	const Transform3D to_instance = relative_xform(drawn ? (Node *)drawn : p_src_root, p_src_root).affine_inverse();
	StaticBody3D *body = nullptr;
	TypedArray<Node> found = p_src_root->find_children("*", "CollisionShape3D", true, false);
	for (int i = 0; i < found.size(); i++) {
		CollisionShape3D *cs = Object::cast_to<CollisionShape3D>((Object *)found[i]);
		if (!cs || cs->get_shape().is_null()) continue;
		bool in_area = false;
		for (Node *n = cs->get_parent(); n; n = n->get_parent())
			if (Object::cast_to<CollisionObject3D>(n)) {
				in_area = Object::cast_to<Area3D>(n) != nullptr;
				break;
			}
		if (in_area) continue;
		if (!body) {
			body = memnew(StaticBody3D);
			body->set_name("_collision");
			p_dst_root->add_child(body);
			body->set_owner(p_dst_root);
		}
		CollisionShape3D *c = memnew(CollisionShape3D);
		c->set_name(cs->get_name());
		c->set_shape(cs->get_shape());
		c->set_disabled(cs->is_disabled());
		c->set_transform(to_instance * relative_xform(cs, p_src_root));
		body->add_child(c);
		c->set_owner(p_dst_root);
	}
}

String lod_folder(const Ref<PackedScene> &p_scene) {
	const String p = p_scene.is_valid() ? p_scene->get_path() : String();
	if (p.is_empty() || p.contains("::")) return "res://scatter_lods";
	return p.get_base_dir().path_join(p.get_file().get_basename() + "_lods");
}

bool has_generated(const Ref<Resource> &p_asset) { return p_asset.is_valid() && p_asset->has_meta(META); }

// the asset's own scene (from before any generated LODs and wind materials)
Ref<PackedScene> original_scene(const Ref<Resource> &p_asset) {
	if (has_generated(p_asset)) return Dictionary(p_asset->get_meta(META)).get("scene", Variant());
	return scatter_wind_base_scene(p_asset); // W1: under wind materials
}

// one mesh asset: { line, error }
Dictionary generate_one(ScatterLayer *p_layer, const Ref<Resource> &p_asset) {
	Dictionary res;
	const String name = p_asset->call("get_asset_name");
	const Ref<PackedScene> scene = original_scene(p_asset);
	if (scene.is_null()) {
		res["error"] = name + String(": no scene (generated meshes such as texture cards are left as they are)");
		return res;
	}
	Node *src = scene->instantiate();
	MeshInstance3D *drawn = src ? drawn_mesh(src) : nullptr;
	Ref<Mesh> mesh = drawn ? drawn->get_mesh() : Ref<Mesh>();
	if (mesh.is_null()) {
		if (src) memdelete(src);
		res["error"] = name + String(": its scene has no mesh");
		return res;
	}
	// the original LOD settings, kept the first time
	Dictionary orig;
	if (has_generated(p_asset)) orig = p_asset->get_meta(META);
	else {
		orig["scene"] = scene;
		PackedFloat32Array ranges;
		for (int i = 0; i < 10; i++) ranges.push_back((float)(double)p_asset->call("get_lod_range", i));
		orig["ranges"] = ranges;
		orig["last_lod"] = p_asset->call("get_last_lod");
		orig["last_shadow_lod"] = p_asset->call("get_last_shadow_lod");
		orig["fade_margin"] = p_asset->call("get_fade_margin");
	}
	// how far the asset was drawn: the range of its last LOD
	const PackedFloat32Array oranges = orig["ranges"];
	const int olast = std::min(9, std::max(0, (int)orig["last_lod"]));
	const float view_end = oranges.size() > olast ? oranges[olast] : 128.f;

	int full_tris = 0;
	const float scale = std::max(0.01f, p_layer->get_scale_max()); // a bigger instance shows its error further away
	const float px = std::max(0.1f, p_layer->get_lod_pixel_error());
	std::vector<Level> levels = simplify(mesh, std::min(8, std::max(0, p_layer->get_lod_mesh_levels())), full_tris);

	Ref<Material> override_mat = p_asset->call("get_material_override");
	const bool want_imp = p_layer->get_lod_impostor() && override_mat.is_null();
	const int views = std::min(32, std::max(4, p_layer->get_lod_impostor_views()));
	const int res_px = std::min(1024, std::max(16, p_layer->get_lod_impostor_resolution()));
	const bool hemi = p_layer->get_lod_impostor_hemisphere();
	Impostor imp;
	float imp_dist = 1e30f;
	if (want_imp) {
		String err = bake_impostor(mesh, override_mat, views, res_px, hemi, imp);
		if (err.is_empty() && materials_use(mesh, override_mat, 1)) // foliage only: a solid object doesn't shade its own inside
			inner_shade(imp.albedo, views, res_px, std::min(1.f, std::max(0.f, p_layer->get_lod_impostor_inner_shade())));
		if (!err.is_empty()) {
			memdelete(src);
			res["error"] = name + String(": ") + err;
			return res;
		}
		// its error: one texel of a view, plus how far a flat card is off between two baked directions (the object's
		// depth times the square of half the angle between neighbouring views)
		const float half_step = 0.5f * (hemi ? 1.5707963f : 3.1415927f) / views;
		imp_dist = sc::lod_switch_distance((2.f * imp.radius / res_px + imp.radius * half_step * half_step) * scale, px);
		if (p_layer->get_lod_impostor_distance() > 0.f) imp_dist = p_layer->get_lod_impostor_distance(); // set by hand
	}

	// switch distances: a mesh level as soon as its error is below the pixel limit, the impostor likewise; mesh levels
	// that the impostor would already replace are dropped, nothing beyond the asset's own view distance
	std::vector<float> starts; // where each kept level starts (level 0 starts at 0)
	std::vector<Ref<Mesh>> chain = { mesh };
	std::vector<String> names = { "LOD0" };
	PackedStringArray parts;
	parts.push_back(String::num_int64(full_tris));
	for (const Level &lv : levels) {
		const float d = sc::lod_switch_distance(lv.error * scale, px);
		if (d >= imp_dist || d >= view_end || (!starts.empty() && d <= starts.back())) continue;
		starts.push_back(d);
		chain.push_back(lv.mesh);
		parts.push_back(String::num_int64(lv.triangles) + String(" (") + String::num(d, 0) + " m)");
	}
	Ref<Texture2D> at, nt;
	if (want_imp && imp_dist < view_end && chain.size() < 10) {
		if (!starts.empty() && imp_dist <= starts.back()) imp_dist = starts.back() + 1.f;
		const String folder = lod_folder(scene);
		DirAccess::make_dir_recursive_absolute(folder);
		const String base = folder.path_join(name.validate_filename());
		at = finish_texture(imp.albedo, p_layer->get_lod_compress_textures(), true);
		nt = finish_texture(imp.normal, p_layer->get_lod_compress_textures(), false);
		ResourceSaver::get_singleton()->save(at, base + String("_impostor_albedo.res"));
		at->take_over_path(base + String("_impostor_albedo.res"));
		ResourceSaver::get_singleton()->save(nt, base + String("_impostor_normal.res"));
		nt->take_over_path(base + String("_impostor_normal.res"));
		starts.push_back(imp_dist);
		chain.push_back(impostor_mesh(imp, at, nt, views, hemi, materials_use(mesh, override_mat, 0) ? 0.3f : 0.f));
		parts.push_back(String("impostor (") + String::num(imp_dist, 0) + " m)");
	} else if (want_imp) {
		parts.push_back(String("no impostor: the asset is only drawn to ") + String::num(view_end, 0) + " m");
	}
	if (chain.size() < 2) {
		memdelete(src);
		res["error"] = name + String(": nothing to add (too few triangles to simplify, and no impostor within its view distance of ") + String::num(view_end, 0) + " m)";
		return res;
	}

	// the scene: LOD0..LODn at the origin (Terrain3D sorts them by the digit), then the original's collision
	Node3D *root = memnew(Node3D);
	root->set_name(name.validate_node_name());
	for (size_t k = 0; k < chain.size(); k++) {
		MeshInstance3D *m = memnew(MeshInstance3D);
		m->set_name(String("LOD") + String::num_int64((int64_t)k));
		m->set_mesh(chain[k]);
		root->add_child(m);
		m->set_owner(root);
	}
	copy_collision(src, root);
	memdelete(src);
	Ref<PackedScene> packed;
	packed.instantiate();
	packed->pack(root);
	memdelete(root);
	const String folder = lod_folder(scene);
	DirAccess::make_dir_recursive_absolute(folder);
	const String path = folder.path_join(name.validate_filename() + ".scn");
	if (ResourceSaver::get_singleton()->save(packed, path) != OK) {
		res["error"] = name + String(": could not save ") + path;
		return res;
	}
	packed->take_over_path(path);

	p_asset->set_meta(META, orig);
	p_asset->call("set_scene_file", packed);
	const int last = (int)chain.size() - 1;
	for (int k = 0; k < last; k++) p_asset->call("set_lod_range", k, starts[k]);
	p_asset->call("set_lod_range", last, std::max(view_end, starts.back() + 1.f));
	p_asset->call("set_last_lod", last);
	p_asset->call("set_last_shadow_lod", last); // the impostor faces the light in the shadow pass: its shadow has the right outline
	p_asset->call("set_fade_margin", std::min(8.f, std::max(0.5f, 0.1f * starts.front())));
	res["line"] = name + String(": ") + String(" -> ").join(parts);
	if (scatter_wind_has(p_asset)) { // W1: the wind materials go onto the new levels
		scatter_wind_rebase(p_asset);
		res["line"] = String(res["line"]) + " (wind materials kept)";
	}
	return res;
}

} // namespace

void scatter_copy_collision(Node *p_src_root, Node3D *p_dst_root) { copy_collision(p_src_root, p_dst_root); }

Dictionary scatter_generate_lods(ScatterLayer *p_layer, Object *p_assets) {
	Dictionary out;
	PackedStringArray done, skipped;
	if (!p_layer || !p_assets) {
		out["error"] = "no Terrain3D found (open the scene with the terrain)";
		return out;
	}
	if (!ResourceLoader::get_singleton()->exists(SHADER_PATH)) {
		out["error"] = String("the impostor shader is missing: ") + SHADER_PATH;
		return out;
	}
	const PackedInt32Array ids = p_layer->get_mesh_ids();
	for (int i = 0; i < ids.size(); i++) {
		Ref<Resource> a = p_assets->call("get_mesh_asset", ids[i]);
		if (a.is_null()) {
			skipped.push_back(String("mesh id ") + String::num_int64(ids[i]) + ": not in Terrain3D's assets");
			continue;
		}
		const Dictionary r = generate_one(p_layer, a);
		if (r.has("error")) skipped.push_back(r["error"]);
		else done.push_back(r["line"]);
	}
	if (ids.is_empty()) out["error"] = "the layer has no meshes";
	out["done"] = done;
	out["skipped"] = skipped;
	if (EditorInterface *ei = Engine::get_singleton()->is_editor_hint() ? EditorInterface::get_singleton() : nullptr) {
		if (!done.is_empty()) ei->mark_scene_as_unsaved();
		if (EditorFileSystem *fs = ei->get_resource_filesystem()) fs->scan();
	}
	return out;
}

Dictionary scatter_remove_lods(ScatterLayer *p_layer, Object *p_assets) {
	Dictionary out;
	int restored = 0;
	if (!p_layer || !p_assets) {
		out["error"] = "no Terrain3D found (open the scene with the terrain)";
		return out;
	}
	const PackedInt32Array ids = p_layer->get_mesh_ids();
	for (int i = 0; i < ids.size(); i++) {
		Ref<Resource> a = p_assets->call("get_mesh_asset", ids[i]);
		if (!has_generated(a)) continue;
		const Dictionary o = a->get_meta(META);
		a->call("set_scene_file", o.get("scene", Variant()));
		const PackedFloat32Array r = o.get("ranges", PackedFloat32Array());
		for (int k = 0; k < r.size(); k++) a->call("set_lod_range", k, r[k]);
		a->call("set_last_lod", o.get("last_lod", 0));
		a->call("set_last_shadow_lod", o.get("last_shadow_lod", 0));
		a->call("set_fade_margin", o.get("fade_margin", 0.0));
		a->remove_meta(META);
		scatter_wind_rebase(a); // W1: wind materials stay, now on the asset's own scene
		restored++;
	}
	out["restored"] = restored;
	if (EditorInterface *ei = Engine::get_singleton()->is_editor_hint() ? EditorInterface::get_singleton() : nullptr)
		if (restored) ei->mark_scene_as_unsaved();
	return out;
}

void scatter_lod_status(ScatterLayer *p_layer, Object *p_assets, int &r_generated, int &r_total) {
	r_generated = r_total = 0;
	if (!p_layer || !p_assets) return;
	const PackedInt32Array ids = p_layer->get_mesh_ids();
	for (int i = 0; i < ids.size(); i++) {
		Ref<Resource> a = p_assets->call("get_mesh_asset", ids[i]);
		if (a.is_null()) continue;
		r_total++;
		if (has_generated(a)) r_generated++;
	}
}

// ------------------------------------------------------------------ inspector row
static void lod_report(const String &p_what, const Dictionary &p_r) {
	String msg;
	EditorToaster::Severity sev = EditorToaster::SEVERITY_INFO;
	const String err = p_r.get("error", String());
	if (!err.is_empty()) {
		msg = p_what + String(": ") + err;
		sev = EditorToaster::SEVERITY_WARNING;
	} else if (p_r.has("restored")) {
		msg = p_what + String(": ") + String::num_int64((int64_t)p_r["restored"]) + " mesh(es) back to their own scene and LODs.";
	} else {
		const PackedStringArray done = p_r.get("done", PackedStringArray()), skipped = p_r.get("skipped", PackedStringArray());
		msg = p_what + String(": ") + String::num_int64(done.size()) + " mesh(es) done";
		if (!skipped.is_empty()) {
			msg += String(", ") + String::num_int64(skipped.size()) + " skipped";
			sev = EditorToaster::SEVERITY_WARNING;
		}
		for (int i = 0; i < done.size(); i++) msg += String("\n  ") + done[i];
		for (int i = 0; i < skipped.size(); i++) msg += String("\n  skipped ") + skipped[i];
	}
	UtilityFunctions::print(msg);
	if (EditorInterface *ei = Engine::get_singleton()->is_editor_hint() ? EditorInterface::get_singleton() : nullptr)
		if (EditorToaster *t = ei->get_editor_toaster()) t->push_toast(msg, sev);
}

static void lod_run(uint64_t p_layer_id, bool p_remove) {
	ScatterLayer *l = Object::cast_to<ScatterLayer>(UtilityFunctions::instance_from_id((int64_t)p_layer_id));
	if (!l) return;
	if (p_remove) lod_report("Remove generated LODs", scatter_remove_lods(l, scatter_find_terrain_assets()));
	else lod_report("Generate LODs", scatter_generate_lods(l, scatter_find_terrain_assets()));
}

ScatterLodTools::ScatterLodTools() {
	generate = memnew(Button);
	generate->set_text("Generate LODs");
	generate->set_tooltip_text("For every mesh of this layer: simplified LOD levels and an impostor (a baked picture of the object from many directions) as the last level, with switch distances worked out from lod_pixel_error.\nSaved as <mesh's scene folder>/<scene>_lods/. The Terrain3D mesh asset then uses them; its own scene and LOD settings are kept and come back with Remove.\nRun it again after changing the settings or the model.");
	add_child(generate);
	generate->connect("pressed", callable_mp(this, &ScatterLodTools::on_generate));
	remove = memnew(Button);
	remove->set_text("Remove");
	remove->set_tooltip_text("Puts this layer's meshes back on their own scenes and LOD settings (the generated files stay on disk).");
	add_child(remove);
	remove->connect("pressed", callable_mp(this, &ScatterLodTools::on_remove));
	info = memnew(Label);
	info->set_h_size_flags(Control::SIZE_EXPAND_FILL);
	info->set_clip_text(true);
	info->set_text_overrun_behavior(TextServer::OVERRUN_TRIM_ELLIPSIS);
	info->set_custom_minimum_size(Vector2(40, 0));
	info->set_modulate(Color(1, 1, 1, 0.7f));
	add_child(info);
}

void ScatterLodTools::setup(ScatterLayer *p_layer) {
	layer_id = p_layer ? p_layer->get_instance_id() : 0;
	refresh();
}

// deferred: the inspector may be rebuilt while it runs, which frees this row
void ScatterLodTools::on_generate() { callable_mp_static(&lod_run).bind(layer_id, false).call_deferred(); }
void ScatterLodTools::on_remove() { callable_mp_static(&lod_run).bind(layer_id, true).call_deferred(); }

void ScatterLodTools::refresh() {
	ScatterLayer *l = Object::cast_to<ScatterLayer>(UtilityFunctions::instance_from_id((int64_t)layer_id));
	int gen = 0, total = 0;
	scatter_lod_status(l, scatter_find_terrain_assets(), gen, total);
	remove->set_disabled(gen == 0);
	generate->set_disabled(total == 0);
	const String t = total == 0 ? String("No meshes") : String::num_int64(gen) + " of " + String::num_int64(total) + " meshes have generated LODs";
	if (info->get_text() != t) {
		info->set_text(t);
		info->set_tooltip_text(t);
	}
}

void ScatterLodTools::_notification(int p_what) {
	if (p_what == NOTIFICATION_READY) set_process(true);
	if (p_what == NOTIFICATION_PROCESS) {
		timer -= (float)get_process_delta_time();
		if (timer > 0.f) return;
		timer = 0.5f;
		refresh();
	}
}
