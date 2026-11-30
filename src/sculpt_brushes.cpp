#include "sculpt_brushes.h"

#include <map>

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/editor_interface.hpp>
#include <godot_cpp/classes/editor_settings.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/image.hpp>

using namespace godot;

static std::map<String, std::shared_ptr<const sc::Brush>> &cache() {
	static std::map<String, std::shared_ptr<const sc::Brush>> c;
	return c;
}

String SculptBrushes::extra_folder() {
	if (!Engine::get_singleton()->is_editor_hint()) return String();
	EditorInterface *ei = EditorInterface::get_singleton();
	Ref<EditorSettings> es = ei ? ei->get_editor_settings() : Ref<EditorSettings>();
	if (es.is_null() || !es->has_setting(EXTRA_SETTING)) return String();
	return es->get_setting(EXTRA_SETTING);
}

String SculptBrushes::path_of(const String &p_name) {
	if (p_name.is_empty() || p_name.get_file() != p_name) return String(); // a file name, not a path
	const String a = String(BRUSH_DIR).path_join(p_name);
	if (FileAccess::file_exists(a)) return a;
	const String extra = extra_folder();
	if (extra.is_empty()) return String();
	const String b = extra.path_join(p_name);
	return FileAccess::file_exists(b) ? b : String();
}

bool SculptBrushes::exists(const String &p_name) { return !path_of(p_name).is_empty(); }

void SculptBrushes::clear() { cache().clear(); }

std::shared_ptr<const sc::Brush> SculptBrushes::get(const String &p_name) {
	auto it = cache().find(p_name);
	if (it != cache().end()) return it->second;
	std::shared_ptr<const sc::Brush> out;
	const String path = path_of(p_name);
	Ref<Image> img = path.is_empty() ? Ref<Image>() : Image::load_from_file(path);
	if (img.is_valid() && !img->is_empty()) {
		if (img->is_compressed()) img->decompress();
		img->convert(Image::FORMAT_RF);
		auto b = std::make_shared<sc::Brush>();
		b->w = img->get_width();
		b->h = img->get_height();
		const PackedByteArray bytes = img->get_data();
		const float *f = reinterpret_cast<const float *>(bytes.ptr());
		b->a.assign(f, f + (size_t)b->w * b->h);
		for (float &v : b->a) v = std::isfinite(v) ? std::min(1.f, std::max(0.f, v)) : 0.f;
		out = b;
	} else if (p_name != String(DEFAULT_BRUSH)) {
		out = get(DEFAULT_BRUSH);
	} else {
		out = sc::Brush::round();
	}
	cache()[p_name] = out;
	return out;
}

PackedStringArray SculptBrushes::list() {
	PackedStringArray out;
	auto add = [&](const String &p_dir) {
		if (p_dir.is_empty()) return;
		Ref<DirAccess> d = DirAccess::open(p_dir);
		if (d.is_null()) return;
		PackedStringArray files = d->get_files();
		files.sort();
		for (int i = 0; i < files.size(); i++) {
			const String e = files[i].get_extension().to_lower();
			if ((e == "exr" || e == "png") && !out.has(files[i])) out.push_back(files[i]);
		}
	};
	add(BRUSH_DIR);
	add(extra_folder());
	return out;
}
