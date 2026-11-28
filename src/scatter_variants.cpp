#include "scatter_variants.h"

#include <map>
#include <set>
#include <string>
#include <vector>

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/area3d.hpp>
#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/collision_object3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/confirmation_dialog.hpp>
#include <godot_cpp/classes/accept_dialog.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/editor_file_system.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_toaster.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/classes/shape3d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "core/variant_import.h"
#include "scatter_inspector.h"
#include "scatter_resources.h"

using namespace godot;

static std::string to_std(const String &s) {
	return std::string(s.utf8().get_data());
}
static String from_std(const std::string &s) {
	return String::utf8(s.c_str());
}

String scatter_variant_folder(const String &p_source_path) {
	if (p_source_path.is_empty() || p_source_path.contains("::")) return String();
	return p_source_path.get_base_dir().path_join(p_source_path.get_file().get_basename() + "_variants");
}

// ------------------------------------------------------------------ scanning
namespace {

struct Variant3D {
	String name; // child name
	Node *node = nullptr;
};

// Transform of p_node relative to p_root (p_root's own transform not included).
Transform3D rel_xform(Node *p_node, Node *p_root) {
	Transform3D t;
	for (Node *n = p_node; n && n != p_root; n = n->get_parent()) {
		if (Node3D *n3 = Object::cast_to<Node3D>(n)) t = n3->get_transform() * t;
	}
	return t;
}

std::vector<MeshInstance3D *> meshes_of(Node *p_node) {
	std::vector<MeshInstance3D *> out;
	if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(p_node)) {
		if (mi->get_mesh().is_valid()) out.push_back(mi);
	}
	TypedArray<Node> found = p_node->find_children("*", "MeshInstance3D", true, false);
	for (int i = 0; i < found.size(); i++) {
		MeshInstance3D *mi = Object::cast_to<MeshInstance3D>((Object *)found[i]);
		if (mi && mi->get_mesh().is_valid()) out.push_back(mi);
	}
	return out;
}

std::vector<Variant3D> find_variants(Node *p_root) {
	std::vector<Variant3D> out;
	for (int i = 0; i < p_root->get_child_count(); i++) {
		Node *c = p_root->get_child(i);
		const String n = c->get_name();
		if (sc::variant_is_helper(to_std(n))) continue;
		if (meshes_of(c).empty()) continue;
		out.push_back({ n, c });
	}
	return out;
}

// file name (no extension) -> mesh id, for the Terrain3D mesh assets whose scene lives in p_folder
std::map<std::string, int> existing_variants(Object *p_assets, const String &p_folder) {
	std::map<std::string, int> out;
	if (!p_assets) return out;
	const int n = (int)(int64_t)p_assets->call("get_mesh_count");
	for (int id = 0; id < n; id++) {
		Ref<Resource> ma = p_assets->call("get_mesh_asset", id);
		if (ma.is_null() || !ma->has_method("get_scene_file")) continue;
		Ref<PackedScene> sc_ = ma->call("get_scene_file");
		if (sc_.is_null()) continue;
		const String path = sc_->get_path();
		if (path.get_base_dir() != p_folder) continue;
		out[to_std(path.get_file().get_basename())] = id;
	}
	return out;
}

bool is_built_in(const Ref<Resource> &r) {
	return r.is_valid() && (r->get_path().is_empty() || r->get_path().contains("::"));
}

// All surfaces of p_meshes merged into one mesh, each moved by its transform (relative to the variant, position of the
// variant itself already dropped). Materials as the scene shows them (overrides included).
Ref<ArrayMesh> bake(const std::vector<std::pair<MeshInstance3D *, Transform3D>> &p_meshes) {
	Ref<ArrayMesh> out;
	out.instantiate();
	for (const auto &pr : p_meshes) {
		MeshInstance3D *mi = pr.first;
		const Transform3D &T = pr.second;
		Ref<Mesh> m = mi->get_mesh();
		if (m.is_null()) continue;
		Ref<ArrayMesh> am = m;
		const Basis nb = T.basis.inverse().transposed();
		const bool flip = T.basis.determinant() < 0.f; // mirrored: winding and tangent sign flip
		for (int s = 0; s < m->get_surface_count(); s++) {
			if (out->get_surface_count() >= 256) break;
			Array arr = m->surface_get_arrays(s);
			if (arr.size() != Mesh::ARRAY_MAX) continue;
			const Mesh::PrimitiveType prim = am.is_valid() ? am->surface_get_primitive_type(s) : Mesh::PRIMITIVE_TRIANGLES;
			PackedVector3Array v = arr[Mesh::ARRAY_VERTEX];
			if (v.is_empty()) continue;
			for (int i = 0; i < v.size(); i++) v.set(i, T.xform(v[i]));
			arr[Mesh::ARRAY_VERTEX] = v;
			if (arr[Mesh::ARRAY_NORMAL].get_type() == Variant::PACKED_VECTOR3_ARRAY) {
				PackedVector3Array nn = arr[Mesh::ARRAY_NORMAL];
				for (int i = 0; i < nn.size(); i++) nn.set(i, nb.xform(nn[i]).normalized());
				arr[Mesh::ARRAY_NORMAL] = nn;
			}
			if (arr[Mesh::ARRAY_TANGENT].get_type() == Variant::PACKED_FLOAT32_ARRAY) {
				PackedFloat32Array tt = arr[Mesh::ARRAY_TANGENT];
				for (int i = 0; i + 3 < tt.size(); i += 4) {
					const Vector3 t = T.basis.xform(Vector3(tt[i], tt[i + 1], tt[i + 2])).normalized();
					tt.set(i, t.x);
					tt.set(i + 1, t.y);
					tt.set(i + 2, t.z);
					if (flip) tt.set(i + 3, -tt[i + 3]);
				}
				arr[Mesh::ARRAY_TANGENT] = tt;
			}
			if (flip && prim == Mesh::PRIMITIVE_TRIANGLES) {
				PackedInt32Array idx = arr[Mesh::ARRAY_INDEX];
				if (idx.is_empty()) {
					idx.resize(v.size());
					for (int i = 0; i < v.size(); i++) idx.set(i, i);
				}
				for (int i = 0; i + 2 < idx.size(); i += 3) {
					const int32_t a = idx[i + 1];
					idx.set(i + 1, idx[i + 2]);
					idx.set(i + 2, a);
				}
				arr[Mesh::ARRAY_INDEX] = idx;
			}
			out->add_surface_from_arrays(prim, arr);
			Ref<Material> mat = mi->get_active_material(s);
			if (is_built_in(mat)) mat = mat->duplicate(); // a sub-resource of the source scene: give the variant its own copy
			out->surface_set_material(out->get_surface_count() - 1, mat);
		}
	}
	return out;
}

void set_owner_recursive(Node *p_node, Node *p_owner) {
	for (int i = 0; i < p_node->get_child_count(); i++) {
		Node *c = p_node->get_child(i);
		c->set_owner(p_owner);
		set_owner_recursive(c, p_owner);
	}
}

// Builds the variant scene (root Node3D, one MeshInstance3D per LOD named <file>_LOD<k>, collision under "_collision").
// Returns null when nothing could be baked.
Ref<PackedScene> build_variant_scene(const Variant3D &p_v, const String &p_file) {
	Node3D *vn = Object::cast_to<Node3D>(p_v.node);
	const Basis B = vn ? vn->get_transform().basis : Basis(); // the child's position in the source is dropped
	const Transform3D base(B, Vector3());

	// LOD groups
	std::map<int, std::vector<std::pair<MeshInstance3D *, Transform3D>>> lods;
	std::vector<std::pair<MeshInstance3D *, Transform3D>> plain;
	for (MeshInstance3D *mi : meshes_of(p_v.node)) {
		const Transform3D T = base * rel_xform(mi, p_v.node);
		const int lod = sc::variant_lod_index(to_std(mi->get_name()));
		if (lod >= 0) lods[lod].push_back({ mi, T });
		else plain.push_back({ mi, T });
	}
	std::vector<std::vector<std::pair<MeshInstance3D *, Transform3D>>> levels;
	if (lods.empty()) levels.push_back(plain);
	else {
		for (auto &kv : lods) { // meshes without a LOD suffix are part of every level (a shared trunk, say)
			std::vector<std::pair<MeshInstance3D *, Transform3D>> l = kv.second;
			l.insert(l.end(), plain.begin(), plain.end());
			levels.push_back(l);
		}
	}

	Node3D *root = memnew(Node3D);
	root->set_name(p_v.name);
	int made = 0;
	for (size_t k = 0; k < levels.size() && made < 4; k++) {
		Ref<ArrayMesh> m = bake(levels[k]);
		if (m.is_null() || m->get_surface_count() == 0) continue;
		MeshInstance3D *mi = memnew(MeshInstance3D);
		mi->set_name(p_file + String("_LOD") + String::num_int64(made));
		mi->set_mesh(m);
		root->add_child(mi);
		made++;
	}
	if (made == 0) {
		memdelete(root);
		return Ref<PackedScene>();
	}

	// collision (C1 "From scene" reads it relative to the LOD0 mesh, which sits at the root)
	TypedArray<Node> shapes = p_v.node->find_children("*", "CollisionShape3D", true, false);
	if (CollisionShape3D *self = Object::cast_to<CollisionShape3D>(p_v.node)) shapes.push_front(self);
	StaticBody3D *body = nullptr;
	for (int i = 0; i < shapes.size(); i++) {
		CollisionShape3D *cs = Object::cast_to<CollisionShape3D>((Object *)shapes[i]);
		if (!cs || cs->get_shape().is_null()) continue;
		bool in_area = false;
		for (Node *n = cs->get_parent(); n && n != p_v.node->get_parent(); n = n->get_parent()) {
			if (Object::cast_to<CollisionObject3D>(n)) {
				in_area = Object::cast_to<Area3D>(n) != nullptr;
				break;
			}
		}
		if (in_area) continue; // triggers stay behind
		if (!body) {
			body = memnew(StaticBody3D);
			body->set_name("_collision");
			root->add_child(body);
		}
		CollisionShape3D *copy = memnew(CollisionShape3D);
		copy->set_name(cs->get_name());
		Ref<Shape3D> sh = cs->get_shape();
		if (is_built_in(sh)) sh = sh->duplicate();
		copy->set_shape(sh);
		copy->set_disabled(cs->is_disabled());
		copy->set_transform(base * rel_xform(cs, p_v.node));
		body->add_child(copy);
	}

	set_owner_recursive(root, root);
	Ref<PackedScene> packed;
	packed.instantiate();
	const Error err = packed->pack(root);
	memdelete(root);
	if (err != OK) return Ref<PackedScene>();
	return packed;
}

struct Scan {
	String error;
	String folder;
	std::vector<Variant3D> variants;
	std::vector<std::string> files;
	std::map<std::string, int> existing;
	Node *root = nullptr; // instantiated source, free with done()
	void done() {
		if (root) memdelete(root);
		root = nullptr;
	}
};

Scan scan(ScatterLayer *p_layer, Object *p_assets) {
	Scan s;
	if (!p_layer) {
		s.error = "No layer.";
		return s;
	}
	Ref<PackedScene> src = p_layer->get_variant_source();
	if (src.is_null()) {
		s.error = "Set variant_source to a scene first (one child per variant).";
		return s;
	}
	if (!p_assets) {
		s.error = "No Terrain3D with assets found in the edited scene.";
		return s;
	}
	s.folder = scatter_variant_folder(src->get_path());
	if (s.folder.is_empty()) {
		s.error = "variant_source must be a scene saved as its own file (.tscn, .scn, .glb, ...).";
		return s;
	}
	if (src->get_path().get_base_dir() == s.folder || src->get_path().get_base_dir().ends_with("_variants")) {
		s.error = "variant_source is itself an imported variant. Pick the original scene.";
		return s;
	}
	s.root = src->instantiate();
	if (!s.root) {
		s.error = "Could not open variant_source.";
		return s;
	}
	s.variants = find_variants(s.root);
	if (s.variants.empty()) {
		s.error = "variant_source has no direct child with a mesh (children named \"_...\" are skipped).";
		s.done();
		return s;
	}
	std::vector<std::string> names;
	for (const Variant3D &v : s.variants) names.push_back(to_std(v.name));
	s.files = sc::variant_file_names(names);
	s.existing = existing_variants(p_assets, s.folder);
	return s;
}

void make_thumbnail(Object *p_assets, int p_id) {
	if (!p_assets->has_method("create_mesh_thumbnails")) return;
	if (p_assets->get_method_argument_count("create_mesh_thumbnails") >= 3) p_assets->call("create_mesh_thumbnails", p_id, Vector2i(512, 512), true);
	else p_assets->call("create_mesh_thumbnails", p_id);
}

} // namespace

Dictionary scatter_plan_variants(ScatterLayer *p_layer, Object *p_assets) {
	Dictionary d;
	Scan s = scan(p_layer, p_assets);
	d["error"] = s.error;
	if (!s.error.is_empty()) return d;
	const sc::VariantSyncPlan p = sc::plan_variant_sync(s.files, s.existing);
	PackedStringArray names;
	for (const Variant3D &v : s.variants) names.push_back(v.name);
	PackedInt32Array missing;
	for (int id : p.missing) missing.push_back(id);
	d["found"] = (int)s.variants.size();
	d["add"] = (int)p.add.size();
	d["update"] = (int)p.update.size();
	d["missing"] = missing;
	d["names"] = names;
	d["folder"] = s.folder;
	s.done();
	return d;
}

Dictionary scatter_import_variants(ScatterLayer *p_layer, Object *p_assets, bool p_remove_missing) {
	Dictionary d;
	Scan s = scan(p_layer, p_assets);
	d["error"] = s.error;
	if (!s.error.is_empty()) return d;
	const sc::VariantSyncPlan plan = sc::plan_variant_sync(s.files, s.existing);
	if (DirAccess::make_dir_recursive_absolute(s.folder) != OK) {
		d["error"] = String("Could not create the folder ") + s.folder + ".";
		s.done();
		return d;
	}

	std::map<std::string, int> id_of(plan.update.begin(), plan.update.end());
	int added = 0, updated = 0;
	PackedStringArray failed;
	std::vector<int> ordered;
	for (size_t i = 0; i < s.variants.size(); i++) {
		const String file = from_std(s.files[i]);
		const String path = s.folder.path_join(file + String(".scn"));
		Ref<PackedScene> packed = build_variant_scene(s.variants[i], file);
		if (packed.is_null()) {
			failed.push_back(s.variants[i].name);
			continue;
		}
		packed->take_over_path(path); // a Terrain3D asset holding the old version sees a new resource and reloads
		if (ResourceSaver::get_singleton()->save(packed, path) != OK) {
			failed.push_back(s.variants[i].name);
			continue;
		}
		auto it = id_of.find(s.files[i]);
		int id;
		Ref<Resource> ma;
		if (it != id_of.end()) {
			id = it->second;
			ma = p_assets->call("get_mesh_asset", id);
			updated++;
		} else {
			Variant v = ClassDBSingleton::get_singleton()->instantiate("Terrain3DMeshAsset");
			ma = v;
			if (ma.is_null()) {
				d["error"] = "Could not create a Terrain3DMeshAsset (is Terrain3D enabled?).";
				break;
			}
			id = (int)(int64_t)p_assets->call("get_mesh_count");
			p_assets->call("set_mesh_asset", id, ma);
			added++;
		}
		if (ma.is_null()) continue;
		ma->call("set_scene_file", packed);
		const String nice = s.variants[i].name;
		if (ma->has_method("set_asset_name")) ma->call("set_asset_name", nice);
		else if (ma->has_method("set_name")) ma->call("set_name", nice);
		make_thumbnail(p_assets, id);
		ordered.push_back(id);
	}

	// missing variants
	int removed = 0, kept_missing = 0;
	std::vector<int> missing_kept;
	for (int id : plan.missing) {
		if (p_remove_missing) {
			Ref<Resource> ma = p_assets->call("get_mesh_asset", id);
			String old_path;
			if (ma.is_valid()) {
				Ref<PackedScene> ps = ma->call("get_scene_file");
				if (ps.is_valid()) old_path = ps->get_path();
			}
			p_assets->call("set_mesh_asset", id, Variant()); // clears its instances; later ids keep their numbers
			if (!old_path.is_empty()) DirAccess::remove_absolute(old_path);
			removed++;
		} else {
			missing_kept.push_back(id);
			kept_missing++;
		}
	}

	// the layer's mesh_ids: ids that are not this source's variants stay first, then the variants in source order
	std::set<int> variant_ids;
	for (const auto &kv : s.existing) variant_ids.insert(kv.second);
	for (int id : ordered) variant_ids.insert(id);
	PackedInt32Array old_ids = p_layer->get_mesh_ids(), ids;
	for (int k = 0; k < old_ids.size(); k++)
		if (!variant_ids.count(old_ids[k]) && !ids.has(old_ids[k])) ids.push_back(old_ids[k]);
	for (int id : ordered)
		if (!ids.has(id)) ids.push_back(id);
	for (int id : missing_kept) // still there, still used, until you remove them
		if (old_ids.has(id) && !ids.has(id)) ids.push_back(id);
	p_layer->set_mesh_ids(ids);
	p_layer->emit_signal("collision_changed"); // C1: From-scene shapes may have changed

	if (p_assets->has_method("save")) {
		Ref<Resource> ar = Object::cast_to<Resource>(p_assets);
		if (ar.is_valid() && !ar->get_path().is_empty() && !ar->get_path().contains("::")) p_assets->call("save", String());
	}
	if (EditorInterface *ei = EditorInterface::get_singleton()) {
		ei->mark_scene_as_unsaved();
		if (EditorFileSystem *fs = ei->get_resource_filesystem()) fs->scan();
	}

	d["added"] = added;
	d["updated"] = updated;
	d["removed"] = removed;
	d["kept_missing"] = kept_missing;
	d["failed"] = failed;
	PackedInt32Array out_ids;
	for (int id : ordered) out_ids.push_back(id);
	d["ids"] = out_ids;
	d["folder"] = s.folder;
	s.done();
	return d;
}

// ------------------------------------------------------------------ inspector button
static void variants_report(const Dictionary &p_r) {
	const String err = p_r.get("error", String());
	String msg;
	EditorToaster::Severity sev = EditorToaster::SEVERITY_INFO;
	if (!err.is_empty()) {
		msg = String("Import variants: ") + err;
		sev = EditorToaster::SEVERITY_WARNING;
	} else {
		msg = String("Import variants: ") + String::num_int64((int64_t)p_r.get("added", 0)) + " added, " + String::num_int64((int64_t)p_r.get("updated", 0)) + " updated";
		const int64_t removed = p_r.get("removed", 0), kept = p_r.get("kept_missing", 0);
		if (removed) msg += String(", ") + String::num_int64(removed) + " removed";
		if (kept) msg += String(", ") + String::num_int64(kept) + " no longer in the scene but kept";
		const PackedStringArray failed = p_r.get("failed", PackedStringArray());
		if (!failed.is_empty()) {
			msg += String(". Could not build: ") + String(", ").join(failed);
			sev = EditorToaster::SEVERITY_WARNING;
		}
		msg += String(" (") + String(p_r.get("folder", String())) + ").";
	}
	UtilityFunctions::print(msg);
	if (EditorInterface *ei = EditorInterface::get_singleton()) {
		if (EditorToaster *t = ei->get_editor_toaster()) t->push_toast(msg, sev);
	}
}

static void variants_run(uint64_t p_layer_id, bool p_remove) {
	ScatterLayer *l = Object::cast_to<ScatterLayer>(UtilityFunctions::instance_from_id((int64_t)p_layer_id));
	if (!l) return;
	variants_report(scatter_import_variants(l, scatter_find_terrain_assets(), p_remove));
}

// Deferred from the button (the inspector is rebuilt when mesh_ids changes, which frees the button).
static void variants_start(uint64_t p_layer_id) {
	ScatterLayer *l = Object::cast_to<ScatterLayer>(UtilityFunctions::instance_from_id((int64_t)p_layer_id));
	if (!l) return;
	const Dictionary plan = scatter_plan_variants(l, scatter_find_terrain_assets());
	if (!String(plan.get("error", String())).is_empty()) {
		variants_report(plan);
		return;
	}
	const PackedInt32Array missing = plan.get("missing", PackedInt32Array());
	EditorInterface *ei = EditorInterface::get_singleton();
	if (missing.is_empty() || !ei) {
		variants_run(p_layer_id, false);
		return;
	}
	String ids;
	for (int i = 0; i < missing.size(); i++) ids += (i ? ", " : "") + String::num_int64(missing[i]);
	ConfirmationDialog *dlg = memnew(ConfirmationDialog);
	dlg->set_title("Import variants");
	dlg->set_text(String::num_int64(missing.size()) + (missing.size() == 1 ? " variant (mesh id " : " variants (mesh ids ") + ids +
			") no longer exist in the source scene.\nRemove them? Their Terrain3D mesh assets are cleared, together with every instance of them (also hand-painted ones).\nKeep them = they stay in Terrain3D and in this layer.");
	dlg->get_ok_button()->set_text("Remove them");
	dlg->set_cancel_button_text("Keep them");
	ei->get_base_control()->add_child(dlg);
	dlg->connect("confirmed", callable_mp_static(&variants_run).bind(p_layer_id, true));
	dlg->connect("canceled", callable_mp_static(&variants_run).bind(p_layer_id, false));
	dlg->connect("confirmed", Callable(dlg, "queue_free"));
	dlg->connect("canceled", Callable(dlg, "queue_free"));
	dlg->popup_centered();
}

ScatterVariantImport::ScatterVariantImport() {
	button = memnew(Button);
	button->set_text("Import variants");
	button->set_tooltip_text("Turns every direct child of variant_source into its own Terrain3D mesh asset and puts them in mesh_ids.\nRun it again after changing the source scene: variants are updated in place (same mesh ids), new children are added, and you are asked about removed ones.\nChildren named \"_...\" are skipped; \"...LOD0..3\" meshes inside a child become its LODs.");
	add_child(button);
	button->connect("pressed", callable_mp(this, &ScatterVariantImport::on_pressed));
	info = memnew(Label);
	info->set_h_size_flags(Control::SIZE_EXPAND_FILL);
	info->set_clip_text(true);
	info->set_text_overrun_behavior(TextServer::OVERRUN_TRIM_ELLIPSIS);
	info->set_custom_minimum_size(Vector2(40, 0));
	info->set_modulate(Color(1, 1, 1, 0.7f));
	add_child(info);
}

void ScatterVariantImport::setup(ScatterLayer *p_layer) {
	layer_id = p_layer ? p_layer->get_instance_id() : 0;
	refresh();
}

void ScatterVariantImport::refresh() {
	ScatterLayer *l = Object::cast_to<ScatterLayer>(UtilityFunctions::instance_from_id((int64_t)layer_id));
	const bool has = l && l->get_variant_source().is_valid();
	button->set_disabled(!has);
	String t = has ? String() : String("Set variant_source first");
	if (has) {
		const String folder = scatter_variant_folder(l->get_variant_source()->get_path());
		t = folder.is_empty() ? String("Save the source scene to a file first") : String("Writes to ") + folder.get_file() + "/";
	}
	if (info->get_text() != t) {
		info->set_text(t);
		info->set_tooltip_text(t);
	}
}

void ScatterVariantImport::on_pressed() {
	callable_mp_static(&variants_start).bind(layer_id).call_deferred();
}

void ScatterVariantImport::_notification(int p_what) {
	if (p_what == NOTIFICATION_READY) set_process(true);
	if (p_what == NOTIFICATION_PROCESS) {
		timer -= (float)get_process_delta_time();
		if (timer > 0.f) return;
		timer = 0.5f;
		refresh();
	}
}
