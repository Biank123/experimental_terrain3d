#include "scatter_wind.h"

#include <algorithm>
#include <map>
#include <vector>

#include <godot_cpp/classes/base_material3d.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_toaster.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/reg_ex.hpp>
#include <godot_cpp/classes/reg_ex_match.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/texture.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/window.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "core/mesh_slice.h"
#include "core/scatter_core.h"
#include "scatter_inspector.h"
#include "scatter_lod.h"
#include "scatter_resources.h"

using namespace godot;

static const char *WMETA = "scatter_wind_original"; // on the Terrain3D mesh asset: { scene, keys, materials }
static const char *INCLUDE_PATH = "res://addons/terrain3d_scatter/materials/scatter_wind.gdshaderinc";
// impostor.gdshader (baked before 0.9), impostor_v2.gdshader, impostor_v2_hash.gdshader
static const char *IMPOSTOR_PREFIX = "res://addons/terrain3d_scatter/materials/impostor";
static const char *VISUALIZER_GROUP = "_native_shader_source_visualizer";
static const char *WIND_CALL = "\n\tscatter_wind(VERTEX, NORMAL, COLOR, MODEL_MATRIX, TIME); // Terrain3D Scatter wind\n";

void ScatterWindCatcher::_bind_methods() {
	ClassDB::bind_method(D_METHOD("_inspect_shader", "shader"), &ScatterWindCatcher::_inspect_shader);
}

// ---- the wind table -------------------------------------------------------------------------------------------------

namespace {
const char *TABLE_NAME = "scatter_wind_table";
constexpr int TABLE_W = 2 * sc::WIND_AREA_SLOTS; // row 0: two texels per area; row 1: one per layer (512)
static_assert(sc::WIND_LAYER_SLOTS <= TABLE_W, "the layer row must fit the table");
struct WindTable {
	Ref<Image> image;
	Ref<ImageTexture> texture; // made once the RenderingServer is up
	bool pending = false;
	bool watching = false; // editor: connected to RenderingServer.frame_post_draw (table_watch)
	uint64_t watch_usec = 0;
	std::map<int, uint64_t> owners[2]; // slot -> owner's instance id, per kind
};
WindTable *table = nullptr;

// Editor only. While the editor starts up it loads the project's shader globals again from the project settings, and
// ours is declared there without a texture (scatter_wind_table_init): the global then holds no texture, the wind
// shaders read a fixed default and no wind setting has any effect. Measured: bound at plugin start, empty two frames
// later, and nothing sets it back. Godot can do the same again (e.g. the Shader Globals tab of Project Settings), so
// the editor checks, at most twice a second of drawn frames and on every wind change, that the global still holds the
// table and binds it again. (The editor draws only when something changes, so this goes by time, not frame count.) A
// game never reloads them; it does not check.
void table_rebind() {
	RenderingServer *rs = RenderingServer::get_singleton();
	const Variant v = rs->global_shader_parameter_get(TABLE_NAME);
	if (v.get_type() == Variant::OBJECT && (Object *)v == table->texture.ptr()) return;
	rs->global_shader_parameter_set(TABLE_NAME, table->texture);
}
void table_watch() {
	if (!table || !table->texture.is_valid()) return;
	const uint64_t now = Time::get_singleton()->get_ticks_usec();
	if (now - table->watch_usec < 500000) return;
	table->watch_usec = now;
	table_rebind();
}

// The texture goes to the global shader parameter once the RenderingServer exists (after this library's start-up).
bool table_bind() {
	if (!table) return false;
	if (table->texture.is_valid()) {
		if (table->watching) table_rebind(); // editor: a wind change always reaches the shaders
		return true;
	}
	if (!Engine::get_singleton()->has_singleton("RenderingServer")) return false;
	RenderingServer *rs = RenderingServer::get_singleton();
	table->texture = ImageTexture::create_from_image(table->image);
	rs->global_shader_parameter_set(TABLE_NAME, table->texture); // declared by the project setting (scatter_wind_table_init)
	if (Engine::get_singleton()->is_editor_hint() && !table->watching) {
		rs->connect("frame_post_draw", callable_mp_static(&table_watch));
		table->watching = true;
	}
	return true;
}
void table_flush() {
	if (!table) return;
	table->pending = false;
	if (table_bind()) table->texture->update(table->image);
}
void table_touch() {
	if (!table || table->pending) return;
	table->pending = true;
	callable_mp_static(&table_flush).call_deferred(); // many settings in one frame: one upload
}
} // namespace

void scatter_wind_table_init() {
	if (table) return;
	table = new WindTable();
	table->image = Image::create_empty(TABLE_W, 2, false, Image::FORMAT_RGBAF);
	// Materials with the wind compile while a scene loads, before any of this plugin's nodes exist, and the
	// RenderingServer is not reachable yet at this point of start-up. A project setting is how Godot declares global
	// shader parameters before anything compiles: declared here in memory only (equal to its default, so never written
	// to project.godot, and hidden), its texture is set once the server is up.
	ProjectSettings *ps = ProjectSettings::get_singleton();
	const String key = String("shader_globals/") + TABLE_NAME;
	if (!ps->has_setting(key)) {
		Dictionary d;
		d["type"] = "sampler2D";
		d["value"] = "";
		ps->set_setting(key, d);
		ps->set_initial_value(key, d);
		ps->set_as_internal(key, true);
	}
	scatter_wind_set_area(0, 0.f, 1.f, 3.f, 0.5f, 20.f); // slot 0: TerrainArea's defaults, for a profile outside areas
}

void scatter_wind_table_finish() {
	if (!table) return;
	if (table->watching && Engine::get_singleton()->has_singleton("RenderingServer")) {
		RenderingServer *rs = RenderingServer::get_singleton();
		const Callable c = callable_mp_static(&table_watch);
		if (rs->is_connected("frame_post_draw", c)) rs->disconnect("frame_post_draw", c);
	}
	delete table;
	table = nullptr;
}

void scatter_wind_set_area(int p_slot, float p_from_deg, float p_strength, float p_speed, float p_gust, float p_gust_size) {
	if (!table || p_slot < 0 || p_slot >= sc::WIND_AREA_SLOTS) return;
	const double from = Math::deg_to_rad((double)p_from_deg); // the compass direction it comes from: 0 north (-Z), 90 east (+X)
	table->image->set_pixel(2 * p_slot, 0, Color((float)-std::sin(from), (float)std::cos(from), std::max(0.f, p_strength), std::max(0.f, p_speed)));
	table->image->set_pixel(2 * p_slot + 1, 0, Color(std::clamp(p_gust, 0.f, 1.f), std::max(1.f, p_gust_size), 0.f, 0.f));
	table_touch();
}

void scatter_wind_set_layer(int p_slot, float p_amount, float p_flutter) {
	if (!table || p_slot < 0 || p_slot >= sc::WIND_LAYER_SLOTS) return;
	table->image->set_pixel(p_slot, 1, Color(std::max(0.f, p_amount), std::max(0.f, p_flutter), 0.f, 0.f));
	table_touch();
}

int scatter_wind_claim(int p_kind, int p_slot, uint64_t p_owner, bool p_may_move) {
	if (!table || p_kind < 0 || p_kind > 1) return -1;
	std::map<int, uint64_t> &own = table->owners[p_kind];
	const int first = p_kind == SCATTER_WIND_AREA ? 1 : 0; // area slot 0 is the default wind
	const int count = p_kind == SCATTER_WIND_AREA ? sc::WIND_AREA_SLOTS : sc::WIND_LAYER_SLOTS;
	auto free_for = [&](int s) {
		auto it = own.find(s);
		return it == own.end() || it->second == p_owner || !ObjectDB::get_instance(ObjectID(it->second));
	};
	if (p_slot >= first && p_slot < count && free_for(p_slot)) {
		for (auto it = own.begin(); it != own.end();) // one slot per owner
			it = (it->second == p_owner && it->first != p_slot) ? own.erase(it) : std::next(it);
		own[p_slot] = p_owner;
		return p_slot;
	}
	if (!p_may_move) return -1;
	for (int s = first; s < count; s++)
		if (free_for(s)) return scatter_wind_claim(p_kind, s, p_owner, false);
	return -1;
}

void scatter_wind_release(int p_kind, int p_slot, uint64_t p_owner) {
	if (!table || p_kind < 0 || p_kind > 1) return;
	auto it = table->owners[p_kind].find(p_slot);
	if (it != table->owners[p_kind].end() && it->second == p_owner) table->owners[p_kind].erase(it);
}

namespace {

// The MeshInstance3Ds Terrain3D draws from a scene, in LOD order (its own rule: "...LOD<digit>" sorted by the digit,
// else every MeshInstance3D in order, else the root).
std::vector<MeshInstance3D *> lod_meshes(Node *p_root) {
	std::vector<MeshInstance3D *> out;
	TypedArray<Node> lods = p_root->find_children("*LOD?", "MeshInstance3D", true, false);
	for (int i = 0; i < lods.size(); i++)
		if (MeshInstance3D *m = Object::cast_to<MeshInstance3D>((Object *)lods[i])) out.push_back(m);
	std::stable_sort(out.begin(), out.end(), [](MeshInstance3D *a, MeshInstance3D *b) {
		const String na = a->get_name(), nb = b->get_name();
		return na.unicode_at(na.length() - 1) < nb.unicode_at(nb.length() - 1);
	});
	if (out.empty()) {
		TypedArray<Node> all = p_root->find_children("*", "MeshInstance3D", true, false);
		for (int i = 0; i < all.size(); i++)
			if (MeshInstance3D *m = Object::cast_to<MeshInstance3D>((Object *)all[i])) out.push_back(m);
	}
	if (out.empty())
		if (MeshInstance3D *m = Object::cast_to<MeshInstance3D>(p_root)) out.push_back(m);
	if (out.size() > 10) out.resize(10);
	return out;
}

String wind_folder(const Ref<PackedScene> &p_scene) {
	const String p = p_scene.is_valid() ? p_scene->get_path() : String();
	if (p.is_empty() || p.contains("::")) return "res://scatter_wind";
	return p.get_base_dir().path_join(p.get_file().get_basename() + "_wind");
}

bool is_impostor(const Ref<Material> &p_mat) {
	Ref<ShaderMaterial> sm = p_mat;
	if (sm.is_null() || sm->get_shader().is_null()) return false;
	const String path = sm->get_shader()->get_path();
	return path.begins_with(IMPOSTOR_PREFIX) && path.ends_with(".gdshader");
}

bool uses_wind(const Ref<Material> &p_mat) {
	Ref<ShaderMaterial> sm = p_mat;
	return sm.is_valid() && sm->get_shader().is_valid() && sm->get_shader()->get_code().contains("scatter_wind(");
}

// The shader's code with the include and the wind call (first thing in vertex()). Empty + r_err when it can't be done.
String inject(const String &p_code, String &r_err) {
	Ref<RegEx> re;
	re.instantiate();
	re->compile("shader_type\\s+spatial\\s*;");
	Ref<RegExMatch> type = re->search(p_code);
	if (type.is_null()) {
		r_err = "not a spatial shader";
		return String();
	}
	if (p_code.contains("world_vertex_coords")) {
		r_err = "its shader works in world coordinates (world_vertex_coords, e.g. world triplanar)";
		return String();
	}
	String code = p_code;
	re->compile("void\\s+vertex\\s*\\(\\s*\\)\\s*\\{");
	Ref<RegExMatch> vx = re->search(code);
	if (vx.is_valid()) code = code.insert(vx->get_end(), WIND_CALL);
	else code += String("\nvoid vertex() {") + WIND_CALL + "}\n";
	re->compile("render_mode[^;]*;");
	Ref<RegExMatch> rm = re->search(code);
	const int at = rm.is_valid() ? rm->get_end() : type->get_end();
	return code.insert(at, String("\n#include \"") + INCLUDE_PATH + "\"\n");
}

// A copy of p_src that moves in the wind. p_base_shader: the StandardMaterial3D's own shader (from the catcher).
Ref<Material> wind_copy(const Ref<Material> &p_src, const RID &p_base_shader, float p_height, bool p_small, String &r_err) {
	Ref<ShaderMaterial> out;
	bool leaves = p_small;
	if (Ref<ShaderMaterial> sm = p_src; sm.is_valid()) {
		if (sm->get_shader().is_null()) {
			r_err = "a ShaderMaterial without a shader";
			return Ref<Material>();
		}
		const String code = sm->get_shader()->get_code();
		const String wcode = inject(code, r_err);
		if (wcode.is_empty()) return Ref<Material>();
		Ref<Shader> sh;
		sh.instantiate();
		sh->set_code(wcode);
		out = sm->duplicate(false);
		out->set_shader(sh);
		leaves = leaves || code.contains("ALPHA");
	} else if (Ref<BaseMaterial3D> bm = p_src; bm.is_valid()) {
		RenderingServer *rs = RenderingServer::get_singleton();
		const String code = p_base_shader.is_valid() ? rs->shader_get_code(p_base_shader) : String();
		if (code.is_empty()) {
			r_err = "the renderer did not hand out its shader (run it in the editor with a rendering device)";
			return Ref<Material>();
		}
		const String wcode = inject(code, r_err);
		if (wcode.is_empty()) return Ref<Material>();
		Ref<Shader> sh;
		sh.instantiate();
		sh->set_code(wcode);
		out.instantiate();
		out->set_shader(sh);
		// the material's textures by their RID (the renderer holds textures as RIDs)
		std::map<int64_t, Ref<Texture>> textures;
		const TypedArray<Dictionary> props = bm->get_property_list();
		for (int i = 0; i < props.size(); i++) {
			const Dictionary d = props[i];
			if ((int)d.get("type", 0) != Variant::OBJECT) continue;
			Ref<Texture> t = bm->get(d["name"]);
			if (t.is_valid()) textures[t->get_rid().get_id()] = t;
		}
		const TypedArray<Dictionary> params = rs->get_shader_parameter_list(p_base_shader);
		for (int i = 0; i < params.size(); i++) {
			const StringName name = Dictionary(params[i]).get("name", String());
			const Variant v = rs->material_get_param(bm->get_rid(), name);
			if (v.get_type() == Variant::RID) {
				auto it = textures.find(RID(v).get_id());
				if (it != textures.end()) out->set_shader_parameter(name, it->second);
			} else if (v.get_type() != Variant::NIL) {
				out->set_shader_parameter(name, v);
			}
		}
		out->set_render_priority(bm->get_render_priority());
		out->set_next_pass(bm->get_next_pass());
		leaves = leaves || bm->get_transparency() != BaseMaterial3D::TRANSPARENCY_DISABLED;
	} else {
		r_err = String("a ") + p_src->get_class() + " (only StandardMaterial3D, ORMMaterial3D and ShaderMaterial)";
		return Ref<Material>();
	}
	out->set_shader_parameter("scatter_wind_height", std::max(0.05f, p_height));
	out->set_shader_parameter("scatter_wind_bend", 1.f);
	out->set_shader_parameter("scatter_wind_flutter", leaves ? 1.f : 0.f); // bark and solid parts of tall meshes stay firm
	return out;
}

// The bend needs rows of vertices to curve along. A low-poly mesh (grass cards: vertices at the bottom and top only)
// whose triangles reach over more than a band of its height gets a copy cut into p_bands bands (ScatterLayer.
// wind_bend_bands; sc::slice_by_height); detailed meshes (ferns, trees) already have rows and are kept. Null = keep
// p_mesh (also for p_bands 1). Its original stays untouched; the copy lives in the wind scene only.
constexpr int WIND_SLICE_MAX_VERTICES = 2000;
Ref<ArrayMesh> sliced_for_wind(const Ref<Mesh> &p_mesh, float p_height, int p_bands, int &r_triangles_before, int &r_triangles_after) {
	if (p_mesh.is_null() || !(p_height > 0.f) || p_bands < 2) return Ref<ArrayMesh>();
	const float step = p_height / (float)p_bands;
	const ArrayMesh *am = Object::cast_to<ArrayMesh>(p_mesh.ptr());
	if (am && am->get_blend_shape_count() > 0) return Ref<ArrayMesh>();
	bool needed = false;
	for (int s = 0; s < p_mesh->get_surface_count(); s++) {
		const Array a = p_mesh->surface_get_arrays(s);
		const PackedVector3Array v = a[Mesh::ARRAY_VERTEX];
		if (v.size() > WIND_SLICE_MAX_VERTICES) return Ref<ArrayMesh>();
		if (a[Mesh::ARRAY_BONES].get_type() != Variant::NIL || a[Mesh::ARRAY_CUSTOM0].get_type() != Variant::NIL ||
				a[Mesh::ARRAY_CUSTOM1].get_type() != Variant::NIL || a[Mesh::ARRAY_CUSTOM2].get_type() != Variant::NIL ||
				a[Mesh::ARRAY_CUSTOM3].get_type() != Variant::NIL)
			return Ref<ArrayMesh>();
		if (am && am->surface_get_primitive_type(s) != Mesh::PRIMITIVE_TRIANGLES) return Ref<ArrayMesh>();
		const PackedInt32Array ix = a[Mesh::ARRAY_INDEX];
		const int n = ix.size() ? ix.size() : v.size();
		for (int t = 0; t + 2 < n && !needed; t += 3) {
			float lo = 1e30f, hi = -1e30f;
			for (int k = 0; k < 3; k++) {
				const float y = v[ix.size() ? ix[t + k] : t + k].y;
				lo = std::min(lo, y);
				hi = std::max(hi, y);
			}
			needed = hi - lo > step * 1.01f;
		}
	}
	if (!needed) return Ref<ArrayMesh>();
	Ref<ArrayMesh> out;
	out.instantiate();
	r_triangles_before = r_triangles_after = 0;
	for (int s = 0; s < p_mesh->get_surface_count(); s++) {
		const Array a = p_mesh->surface_get_arrays(s);
		const PackedVector3Array v = a[Mesh::ARRAY_VERTEX];
		const PackedVector3Array nr = a[Mesh::ARRAY_NORMAL];
		const PackedFloat32Array tg = a[Mesh::ARRAY_TANGENT];
		const PackedColorArray cl = a[Mesh::ARRAY_COLOR];
		const PackedVector2Array uv = a[Mesh::ARRAY_TEX_UV], uv2 = a[Mesh::ARRAY_TEX_UV2];
		PackedInt32Array ix = a[Mesh::ARRAY_INDEX];
		const int nv = v.size();
		sc::SliceMesh m;
		int at = 3;
		const int n_at = nr.size() == nv ? at : -1;
		at += n_at >= 0 ? 3 : 0;
		const int t_at = tg.size() == nv * 4 ? at : -1;
		at += t_at >= 0 ? 4 : 0;
		const int c_at = cl.size() == nv ? at : -1;
		at += c_at >= 0 ? 4 : 0;
		const int u_at = uv.size() == nv ? at : -1;
		at += u_at >= 0 ? 2 : 0;
		const int u2_at = uv2.size() == nv ? at : -1;
		at += u2_at >= 0 ? 2 : 0;
		m.stride = at;
		m.normal_at = n_at;
		m.tangent_at = t_at;
		m.v.resize((size_t)nv * at);
		for (int i = 0; i < nv; i++) {
			float *p = &m.v[(size_t)i * at];
			p[0] = v[i].x, p[1] = v[i].y, p[2] = v[i].z;
			if (n_at >= 0) p[n_at] = nr[i].x, p[n_at + 1] = nr[i].y, p[n_at + 2] = nr[i].z;
			if (t_at >= 0)
				for (int k = 0; k < 4; k++) p[t_at + k] = tg[i * 4 + k];
			if (c_at >= 0) p[c_at] = cl[i].r, p[c_at + 1] = cl[i].g, p[c_at + 2] = cl[i].b, p[c_at + 3] = cl[i].a;
			if (u_at >= 0) p[u_at] = uv[i].x, p[u_at + 1] = uv[i].y;
			if (u2_at >= 0) p[u2_at] = uv2[i].x, p[u2_at + 1] = uv2[i].y;
		}
		if (ix.is_empty())
			for (int i = 0; i < nv; i++) ix.push_back(i);
		m.idx.assign(ix.ptr(), ix.ptr() + ix.size());
		const sc::SliceMesh r = sc::slice_by_height(m, 0.f, step);
		r_triangles_before += (int)m.idx.size() / 3;
		r_triangles_after += (int)r.idx.size() / 3;
		const int rn = r.vertex_count();
		PackedVector3Array ov, on;
		PackedFloat32Array ot;
		PackedColorArray oc;
		PackedVector2Array ou, ou2;
		PackedInt32Array oi;
		for (int i = 0; i < rn; i++) {
			const float *p = &r.v[(size_t)i * at];
			ov.push_back(Vector3(p[0], p[1], p[2]));
			if (n_at >= 0) on.push_back(Vector3(p[n_at], p[n_at + 1], p[n_at + 2]));
			if (t_at >= 0)
				for (int k = 0; k < 4; k++) ot.push_back(p[t_at + k]);
			if (c_at >= 0) oc.push_back(Color(p[c_at], p[c_at + 1], p[c_at + 2], p[c_at + 3]));
			if (u_at >= 0) ou.push_back(Vector2(p[u_at], p[u_at + 1]));
			if (u2_at >= 0) ou2.push_back(Vector2(p[u2_at], p[u2_at + 1]));
		}
		for (int i : r.idx) oi.push_back(i);
		Array arrays;
		arrays.resize(Mesh::ARRAY_MAX);
		arrays[Mesh::ARRAY_VERTEX] = ov;
		if (n_at >= 0) arrays[Mesh::ARRAY_NORMAL] = on;
		if (t_at >= 0) arrays[Mesh::ARRAY_TANGENT] = ot;
		if (c_at >= 0) arrays[Mesh::ARRAY_COLOR] = oc;
		if (u_at >= 0) arrays[Mesh::ARRAY_TEX_UV] = ou;
		if (u2_at >= 0) arrays[Mesh::ARRAY_TEX_UV2] = ou2;
		arrays[Mesh::ARRAY_INDEX] = oi;
		out->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
		out->surface_set_material(s, p_mesh->surface_get_material(s));
		if (am) out->surface_set_name(s, am->surface_get_name(s));
	}
	out->set_custom_aabb(p_mesh->get_aabb()); // the wind moves vertices a little beyond it; keep the original culling box
	out->set_name(p_mesh->get_name());
	return out;
}

// Sets the asset's scene, keeping what Terrain3D resets when the scene changes (LOD distances, last LODs, shadows,
// height offset, density, fade margin, material override).
void swap_scene(const Ref<Resource> &p_asset, const Ref<PackedScene> &p_scene) {
	float ranges[10];
	for (int k = 0; k < 10; k++) ranges[k] = (float)(double)p_asset->call("get_lod_range", k);
	const Variant ho = p_asset->call("get_height_offset"), dens = p_asset->call("get_density");
	const Variant last = p_asset->call("get_last_lod"), last_shadow = p_asset->call("get_last_shadow_lod");
	const Variant fade = p_asset->call("get_fade_margin");
	const bool has_imp = p_asset->has_method("get_shadow_impostor");
	const Variant imp = has_imp ? p_asset->call("get_shadow_impostor") : Variant();
	const Ref<Material> mo = p_asset->call("get_material_override");
	p_asset->call("set_scene_file", p_scene);
	p_asset->call("set_height_offset", ho);
	p_asset->call("set_density", dens);
	for (int k = 0; k < 10; k++) p_asset->call("set_lod_range", k, ranges[k]);
	p_asset->call("set_last_lod", last);
	p_asset->call("set_last_shadow_lod", last_shadow);
	if (has_imp) p_asset->call("set_shadow_impostor", imp);
	p_asset->call("set_fade_margin", fade);
	if (mo.is_valid()) p_asset->call("set_material_override", mo);
}

struct Made {
	PackedStringArray keys; // the source materials' paths
	Array materials; // their wind copies, in step
	std::map<int64_t, Ref<Material>> by_object; // this run: source material's instance id -> wind copy
};

// Builds <folder>/<asset>.scn from p_base with wind materials and points the asset at it. p_shaders: the base
// shader of each StandardMaterial3D (by instance id) for new copies; empty when only reusing p_made (rebase).
// Returns a line for the report; r_missing counts surfaces left without wind.
String build_asset(const Ref<Resource> &p_asset, const Ref<PackedScene> &p_base, const std::map<int64_t, RID> &p_shaders,
		Made &p_made, bool p_new, int p_bands, int &r_missing, String &r_err) {
	const String name = p_asset->call("get_asset_name");
	Node *src = p_base->instantiate();
	if (!src) {
		r_err = "its scene could not be opened";
		return String();
	}
	const std::vector<MeshInstance3D *> meshes = lod_meshes(src);
	if (meshes.empty() || meshes[0]->get_mesh().is_null()) {
		memdelete(src);
		r_err = "its scene has no mesh";
		return String();
	}
	const AABB box = meshes[0]->get_mesh()->get_aabb();
	const float height = std::max(0.05f, (float)(box.position.y + box.size.y));
	const bool small = height < 2.5f; // grass, ferns, shrubs: every surface is blades or leaves
	const String folder = wind_folder(p_base);
	DirAccess::make_dir_recursive_absolute(folder);

	Node3D *root = memnew(Node3D);
	root->set_name(name.validate_node_name());
	int converted = 0, kept_own = 0;
	PackedStringArray problems, cuts;
	for (size_t k = 0; k < meshes.size(); k++) {
		MeshInstance3D *from = meshes[k];
		const Ref<Mesh> mesh = from->get_mesh();
		MeshInstance3D *m = memnew(MeshInstance3D);
		m->set_name(String("LOD") + String::num_int64((int64_t)k));
		bool impostor = mesh.is_valid() && mesh->get_surface_count() > 0;
		for (int s = 0; mesh.is_valid() && s < mesh->get_surface_count(); s++) impostor = impostor && is_impostor(from->get_active_material(s));
		int tri_before = 0, tri_after = 0;
		const Ref<ArrayMesh> cut = impostor ? Ref<ArrayMesh>() : sliced_for_wind(mesh, height, p_bands, tri_before, tri_after);
		m->set_mesh(cut.is_valid() ? Ref<Mesh>(cut) : mesh); // surface materials below are matched by index: same surfaces
		if (cut.is_valid())
			cuts.push_back(String("LOD") + String::num_int64((int64_t)k) + " " + String::num_int64(tri_before) + " -> " + String::num_int64(tri_after) + " triangles");
		root->add_child(m);
		m->set_owner(root);
		if (mesh.is_null()) continue;
		for (int s = 0; s < mesh->get_surface_count(); s++) {
			Ref<Material> mat = from->get_active_material(s);
			if (mat.is_null() || is_impostor(mat)) { // impostors are far away: they stay still
				if (mat.is_valid()) m->set_surface_override_material(s, mat);
				continue;
			}
			if (uses_wind(mat)) { // your own wind shader
				m->set_surface_override_material(s, mat);
				kept_own++;
				continue;
			}
			Ref<Material> w;
			auto it = p_made.by_object.find((int64_t)mat->get_instance_id());
			if (it != p_made.by_object.end()) w = it->second;
			if (w.is_null() && !mat->get_path().is_empty()) {
				const int at = p_made.keys.find(mat->get_path());
				if (at >= 0) w = p_made.materials[at];
			}
			if (w.is_null() && (p_new || Object::cast_to<ShaderMaterial>(mat.ptr()))) {
				auto sh = p_shaders.find((int64_t)mat->get_instance_id());
				String err;
				w = wind_copy(mat, sh != p_shaders.end() ? sh->second : RID(), height, small, err);
				if (w.is_null()) {
					problems.push_back(String("surface ") + String::num_int64(s) + " of LOD" + String::num_int64((int64_t)k) + ": " + err);
				} else {
					String base = mat->get_name();
					if (base.is_empty()) base = mat->get_path().get_file().get_basename();
					if (base.is_empty()) base = String("surface") + String::num_int64((int64_t)p_made.materials.size());
					const String path = folder.path_join((name + String("_") + base).validate_filename() + ".tres");
					if (ResourceSaver::get_singleton()->save(w, path) == OK) w->take_over_path(path);
					else problems.push_back(String("could not save ") + path);
					p_made.by_object[(int64_t)mat->get_instance_id()] = w;
					if (!mat->get_path().is_empty()) {
						p_made.keys.push_back(mat->get_path());
						p_made.materials.push_back(w);
					}
				}
			}
			if (w.is_valid()) {
				m->set_surface_override_material(s, w);
				converted++;
			} else {
				m->set_surface_override_material(s, mat);
				r_missing++;
			}
		}
	}
	scatter_copy_collision(src, root);
	memdelete(src);
	Ref<PackedScene> packed;
	packed.instantiate();
	packed->pack(root);
	memdelete(root);
	const String path = folder.path_join(name.validate_filename() + ".scn");
	if (ResourceSaver::get_singleton()->save(packed, path) != OK) {
		r_err = String("could not save ") + path;
		return String();
	}
	packed->take_over_path(path);
	Dictionary meta;
	meta["scene"] = p_base;
	meta["keys"] = p_made.keys;
	meta["materials"] = p_made.materials;
	meta["bands"] = p_bands; // the same cut again when Generate LODs rebuilds the scene (scatter_wind_rebase)
	p_asset->set_meta(WMETA, meta);
	swap_scene(p_asset, packed);
	String line = name + String(": ") + String::num_int64(converted) + " surface(s) with wind, height " + String::num(height, 2);
	if (kept_own) line += String(", ") + String::num_int64(kept_own) + " already using scatter_wind (kept)";
	if (!cuts.is_empty()) line += String(", cut into ") + String::num_int64(p_bands) + " bands so it can bend (" + String(", ").join(cuts) + ")";
	for (int i = 0; i < problems.size(); i++) line += String("\n    not moved: ") + problems[i];
	return line;
}

void report(const String &p_what, const String &p_msg, bool p_warn) {
	const String msg = p_what + String(": ") + p_msg;
	UtilityFunctions::print(msg);
	if (EditorInterface *ei = Engine::get_singleton()->is_editor_hint() ? EditorInterface::get_singleton() : nullptr) {
		if (EditorToaster *t = ei->get_editor_toaster()) t->push_toast(msg, p_warn ? EditorToaster::SEVERITY_WARNING : EditorToaster::SEVERITY_INFO);
	}
}

void editor_after_change(bool p_changed) {
	if (EditorInterface *ei = Engine::get_singleton()->is_editor_hint() ? EditorInterface::get_singleton() : nullptr) {
		if (p_changed) ei->mark_scene_as_unsaved();
		if (EditorFileSystem *fs = ei->get_resource_filesystem()) fs->scan();
	}
}

// one Make run between its two halves (the shaders arrive through deferred calls)
struct Pending {
	uint64_t layer = 0, assets = 0, catcher = 0;
	std::vector<Ref<Material>> asked; // in the order their shaders arrive
};
Pending *pending = nullptr;

void finish_make() {
	Pending *p = pending;
	pending = nullptr;
	if (!p) return;
	ScatterWindCatcher *catcher = Object::cast_to<ScatterWindCatcher>(ObjectDB::get_instance(ObjectID(p->catcher)));
	std::map<int64_t, RID> shaders;
	if (catcher) {
		for (size_t i = 0; i < p->asked.size() && (int64_t)i < catcher->rids.size(); i++) shaders[(int64_t)p->asked[i]->get_instance_id()] = catcher->rids[i];
		catcher->queue_free();
	}
	ScatterLayer *layer = Object::cast_to<ScatterLayer>(ObjectDB::get_instance(ObjectID(p->layer)));
	Object *assets = ObjectDB::get_instance(ObjectID(p->assets));
	delete p;
	if (!layer || !assets) return;
	PackedStringArray done, skipped;
	const PackedInt32Array ids = layer->get_mesh_ids();
	Made made; // shared by the layer's meshes (variants often share materials)
	for (int i = 0; i < ids.size(); i++) {
		Ref<Resource> a = assets->call("get_mesh_asset", ids[i]);
		if (a.is_null()) continue;
		const Ref<PackedScene> base = scatter_wind_base_scene(a);
		if (base.is_null()) {
			skipped.push_back(String(a->call("get_asset_name")) + ": no scene (generated meshes such as texture cards are left as they are)");
			continue;
		}
		int missing = 0;
		String err;
		const String line = build_asset(a, base, shaders, made, true, layer->get_wind_bend_bands(), missing, err);
		if (line.is_empty()) skipped.push_back(String(a->call("get_asset_name")) + ": " + err);
		else done.push_back(line);
	}
	String msg = String::num_int64(done.size()) + " mesh(es) done";
	if (!skipped.is_empty()) msg += String(", ") + String::num_int64(skipped.size()) + " skipped";
	for (int i = 0; i < done.size(); i++) msg += String("\n  ") + done[i];
	for (int i = 0; i < skipped.size(); i++) msg += String("\n  skipped ") + skipped[i];
	if (!done.is_empty() && !layer->get_wind_enabled()) msg += "\n  Turn on wind_enabled on the layer to move it.";
	report("Make wind materials", msg, !skipped.is_empty() || msg.contains("not moved"));
	editor_after_change(!done.is_empty());
}

} // namespace

bool scatter_wind_has(const Ref<Resource> &p_asset) { return p_asset.is_valid() && p_asset->has_meta(WMETA); }

Ref<PackedScene> scatter_wind_base_scene(const Ref<Resource> &p_asset) {
	if (scatter_wind_has(p_asset)) return Dictionary(p_asset->get_meta(WMETA)).get("scene", Variant());
	return p_asset->call("get_scene_file");
}

int scatter_wind_rebase(const Ref<Resource> &p_asset) {
	if (!scatter_wind_has(p_asset)) return 0;
	const Ref<PackedScene> base = p_asset->call("get_scene_file"); // what the other tool just set
	if (base.is_null()) return 0;
	const Dictionary meta = p_asset->get_meta(WMETA);
	Made made;
	made.keys = meta.get("keys", PackedStringArray());
	made.materials = meta.get("materials", Array());
	int missing = 0;
	String err;
	const int bands = meta.get("bands", 4); // made before the setting existed: 4, as then
	if (build_asset(p_asset, base, {}, made, false, bands, missing, err).is_empty()) {
		UtilityFunctions::push_warning("Terrain3D Scatter: wind materials could not be put back on '", p_asset->call("get_asset_name"), "': ", err);
		p_asset->remove_meta(WMETA);
		return 1;
	}
	if (missing) report("Wind materials", String(p_asset->call("get_asset_name")) + ": " + String::num_int64(missing) + " surface(s) have a material without a wind version: press Make wind materials again.", true);
	return missing;
}

void scatter_make_wind(ScatterLayer *p_layer, Object *p_assets) {
	if (!p_layer || !p_assets) {
		report("Make wind materials", "no Terrain3D found (open the scene with the terrain)", true);
		return;
	}
	if (!ResourceLoader::get_singleton()->exists(INCLUDE_PATH)) {
		report("Make wind materials", String("the wind shader is missing: ") + INCLUDE_PATH, true);
		return;
	}
	if (pending) return; // a run is between its halves
	const PackedInt32Array ids = p_layer->get_mesh_ids();
	if (ids.is_empty()) {
		report("Make wind materials", "the layer has no meshes", true);
		return;
	}
	pending = new Pending();
	pending->layer = p_layer->get_instance_id();
	pending->assets = p_assets->get_instance_id();
	// every StandardMaterial3D of the layer's meshes: Godot hands out its shader to the visualizer group (deferred)
	for (int i = 0; i < ids.size(); i++) {
		Ref<Resource> a = p_assets->call("get_mesh_asset", ids[i]);
		const Ref<PackedScene> base = a.is_valid() ? scatter_wind_base_scene(a) : Ref<PackedScene>();
		Node *src = base.is_valid() ? base->instantiate() : nullptr;
		if (!src) continue;
		for (MeshInstance3D *mi : lod_meshes(src)) {
			Ref<Mesh> mesh = mi->get_mesh();
			for (int s = 0; mesh.is_valid() && s < mesh->get_surface_count(); s++) {
				Ref<BaseMaterial3D> bm = mi->get_active_material(s);
				if (bm.is_null()) continue;
				bool seen = false;
				for (const Ref<Material> &q : pending->asked) seen = seen || q == bm;
				if (!seen) pending->asked.push_back(bm);
			}
		}
		memdelete(src);
	}
	SceneTree *tree = Object::cast_to<SceneTree>(Engine::get_singleton()->get_main_loop());
	if (!pending->asked.empty() && tree) {
		ScatterWindCatcher *catcher = memnew(ScatterWindCatcher);
		tree->get_root()->add_child(catcher);
		pending->catcher = catcher->get_instance_id();
		// the editor's own shader visualizer would open a window for each: out of the group while we ask
		TypedArray<Node> others = tree->get_nodes_in_group(VISUALIZER_GROUP);
		for (int i = 0; i < others.size(); i++) Object::cast_to<Node>((Object *)others[i])->remove_from_group(VISUALIZER_GROUP);
		catcher->add_to_group(VISUALIZER_GROUP);
		for (const Ref<Material> &m : pending->asked) m->inspect_native_shader_code();
		catcher->remove_from_group(VISUALIZER_GROUP);
		for (int i = 0; i < others.size(); i++) Object::cast_to<Node>((Object *)others[i])->add_to_group(VISUALIZER_GROUP);
	}
	callable_mp_static(&finish_make).call_deferred(); // after the shaders' deferred calls
}

Dictionary scatter_remove_wind(ScatterLayer *p_layer, Object *p_assets) {
	Dictionary out;
	int restored = 0;
	if (!p_layer || !p_assets) {
		out["error"] = "no Terrain3D found (open the scene with the terrain)";
		return out;
	}
	const PackedInt32Array ids = p_layer->get_mesh_ids();
	for (int i = 0; i < ids.size(); i++) {
		Ref<Resource> a = p_assets->call("get_mesh_asset", ids[i]);
		if (!scatter_wind_has(a)) continue;
		const Ref<PackedScene> base = scatter_wind_base_scene(a);
		a->remove_meta(WMETA);
		if (base.is_valid()) swap_scene(a, base);
		restored++;
	}
	out["restored"] = restored;
	if (EditorInterface *ei = Engine::get_singleton()->is_editor_hint() ? EditorInterface::get_singleton() : nullptr)
		if (restored) ei->mark_scene_as_unsaved();
	return out;
}

void scatter_wind_status(ScatterLayer *p_layer, Object *p_assets, int &r_ready, int &r_total) {
	r_ready = r_total = 0;
	if (!p_layer || !p_assets) return;
	const PackedInt32Array ids = p_layer->get_mesh_ids();
	for (int i = 0; i < ids.size(); i++) {
		Ref<Resource> a = p_assets->call("get_mesh_asset", ids[i]);
		if (a.is_null()) continue;
		r_total++;
		if (scatter_wind_has(a)) r_ready++;
	}
}

// ------------------------------------------------------------------ inspector row
static void wind_run(uint64_t p_layer_id, bool p_remove) {
	ScatterLayer *l = Object::cast_to<ScatterLayer>(ObjectDB::get_instance(ObjectID(p_layer_id)));
	if (!l) return;
	if (!p_remove) {
		scatter_make_wind(l, scatter_find_terrain_assets());
		return;
	}
	const Dictionary r = scatter_remove_wind(l, scatter_find_terrain_assets());
	if (r.has("error")) report("Remove wind materials", r["error"], true);
	else report("Remove wind materials", String::num_int64((int64_t)r["restored"]) + " mesh(es) back to their own materials.", false);
}

ScatterWindTools::ScatterWindTools() {
	make = memnew(Button);
	make->set_text("Make wind materials");
	make->set_tooltip_text("For every mesh of this layer: copies of its materials that move in the wind (same look; StandardMaterial3D becomes the equivalent ShaderMaterial with scatter_wind.gdshaderinc added).\nSaved as <mesh's scene folder>/<scene>_wind/. The Terrain3D mesh asset then uses them; its own scene comes back with Remove. Works with Generate LODs in either order.\nRun it again after changing the original materials. Materials that already call scatter_wind (your own shader) are kept.");
	add_child(make);
	make->connect("pressed", callable_mp(this, &ScatterWindTools::on_make));
	remove = memnew(Button);
	remove->set_text("Remove");
	remove->set_tooltip_text("Puts this layer's meshes back on their own scenes and materials (the generated files stay on disk).");
	add_child(remove);
	remove->connect("pressed", callable_mp(this, &ScatterWindTools::on_remove));
	info = memnew(Label);
	info->set_h_size_flags(Control::SIZE_EXPAND_FILL);
	info->set_clip_text(true);
	info->set_text_overrun_behavior(TextServer::OVERRUN_TRIM_ELLIPSIS);
	info->set_custom_minimum_size(Vector2(40, 0));
	info->set_modulate(Color(1, 1, 1, 0.7f));
	add_child(info);
}

void ScatterWindTools::setup(ScatterLayer *p_layer) {
	layer_id = p_layer ? p_layer->get_instance_id() : 0;
	refresh();
}

// deferred: the inspector may be rebuilt while it runs, which frees this row
void ScatterWindTools::on_make() { callable_mp_static(&wind_run).bind(layer_id, false).call_deferred(); }
void ScatterWindTools::on_remove() { callable_mp_static(&wind_run).bind(layer_id, true).call_deferred(); }

void ScatterWindTools::refresh() {
	ScatterLayer *l = Object::cast_to<ScatterLayer>(ObjectDB::get_instance(ObjectID(layer_id)));
	int ready = 0, total = 0;
	scatter_wind_status(l, scatter_find_terrain_assets(), ready, total);
	remove->set_disabled(ready == 0);
	make->set_disabled(total == 0);
	String t = total == 0 ? String("No meshes") : String::num_int64(ready) + " of " + String::num_int64(total) + " meshes have wind materials";
	if (l && l->get_wind_enabled() && ready < total && total > 0) t += " (the others need a wind material to move)";
	if (info->get_text() != t) {
		info->set_text(t);
		info->set_tooltip_text(t);
	}
}

void ScatterWindTools::_notification(int p_what) {
	if (p_what == NOTIFICATION_READY) set_process(true);
	if (p_what == NOTIFICATION_PROCESS) {
		timer -= (float)get_process_delta_time();
		if (timer > 0.f) return;
		timer = 0.5f;
		refresh();
	}
}
