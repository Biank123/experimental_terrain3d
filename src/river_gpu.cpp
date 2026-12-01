#include "river_gpu.h"

#include <cmath>
#include <cstring>

#include <godot_cpp/classes/rd_shader_source.hpp>
#include <godot_cpp/classes/rd_shader_spirv.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/core/memory.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/typed_array.hpp>

#include "core/river_swe_glsl.h"

namespace {
struct Push {
	int32_t stage, active, total, averaging;
	float dx, g, n2, cfl, dt_max, dry, max_speed, foam_decay;
};
template <class T>
PackedByteArray bytes(const std::vector<T> &p_v) {
	PackedByteArray b;
	b.resize((int64_t)(p_v.size() * sizeof(T)));
	if (!p_v.empty()) std::memcpy(b.ptrw(), p_v.data(), p_v.size() * sizeof(T));
	return b;
}
} // namespace

void RiverGpu::free_all() {
	if (!rd) return;
	for (RID &r : set)
		if (r.is_valid()) rd->free_rid(r);
	for (RID &r : buf)
		if (r.is_valid()) rd->free_rid(r);
	for (RID &r : pipeline)
		if (r.is_valid()) rd->free_rid(r);
	for (RID &r : shader)
		if (r.is_valid()) rd->free_rid(r);
	memdelete(rd);
	rd = nullptr;
}

bool RiverGpu::setup(const sc::RiverSim &S, String &r_error) {
	G.build(S);
	dx = S.cell;
	g = S.gravity;
	rd = RenderingServer::get_singleton()->create_local_rendering_device();
	if (!rd) {
		r_error = "this renderer has no GPU compute";
		return false;
	}
	if (G.active == 0 || G.active > 65535 * 64) {
		r_error = "the river has too many cells for the GPU";
		return false;
	}
	for (int k = 0; k < 3; k++) {
		Ref<RDShaderSource> src;
		src.instantiate();
		src->set_language(RenderingDevice::SHADER_LANGUAGE_GLSL);
		src->set_stage_source(RenderingDevice::SHADER_STAGE_COMPUTE,
				String("#version 450\n#define STEP ") + String::num_int64(k) + "\nlayout(local_size_x = " + (k == 1 ? "1" : "64") + ") in;\n" + sc::SWE_GLSL);
		Ref<RDShaderSPIRV> sp = rd->shader_compile_spirv_from_source(src);
		const String err = sp.is_valid() ? sp->get_stage_compile_error(RenderingDevice::SHADER_STAGE_COMPUTE) : String("no shader compiler");
		if (!err.is_empty()) {
			r_error = "shader: " + err;
			return false;
		}
		shader[k] = rd->shader_create_from_spirv(sp);
		if (shader[k].is_valid()) pipeline[k] = rd->compute_pipeline_create(shader[k]);
		if (!pipeline[k].is_valid()) {
			r_error = "the compute pipeline could not be made";
			return false;
		}
	}
	std::vector<float> u((size_t)G.total * 4, 0.f), bed((size_t)G.total * 4, 0.f);
	for (int i = 0; i < G.total; i++) {
		if (i < G.active) u[(size_t)i * 4] = S.d[G.cell[i]];
		bed[(size_t)i * 4] = G.b[i];
		bed[(size_t)i * 4 + 1] = G.cs[i];
		bed[(size_t)i * 4 + 2] = G.keep[i] >= 0.f ? -1.f - G.keep[i] : G.rate[i];
		bed[(size_t)i * 4 + 3] = G.n2[i];
	}
	const std::vector<float> zero((size_t)G.total * 4, 0.f), zero2((size_t)G.active * 8, 0.f), zero1((size_t)G.active * 2, 0.f);
	const std::vector<uint32_t> head(4, 0);
	const PackedByteArray data[8] = { bytes(u), bytes(zero), bytes(zero2), bytes(bed), bytes(G.nb), bytes(zero1), bytes(head), bytes(zero) };
	for (int k = 0; k < 8; k++) {
		buf[k] = rd->storage_buffer_create((uint32_t)data[k].size(), data[k]);
		if (!buf[k].is_valid()) {
			r_error = "not enough GPU memory";
			return false;
		}
	}
	for (int k = 0; k < 3; k++) {
		TypedArray<Ref<RDUniform>> un;
		for (int b = 0; b < 8; b++) {
			Ref<RDUniform> q;
			q.instantiate();
			q->set_uniform_type(RenderingDevice::UNIFORM_TYPE_STORAGE_BUFFER);
			q->set_binding(b);
			q->add_id(buf[b]);
			un.push_back(q);
		}
		set[k] = rd->uniform_set_create(un, shader[k], 0);
		if (!set[k].is_valid()) {
			r_error = "the uniform set could not be made";
			return false;
		}
	}
	spill.assign(G.active, 0.f);
	h.assign(G.active, 0.f);
	hu = hv = hf = h;
	for (int i = 0; i < G.active; i++) h[i] = S.d[G.cell[i]];
	return true;
}

bool RiverGpu::run(int p_steps, bool p_average) {
	const uint32_t groups = (uint32_t)(G.active + 63) / 64;
	const int64_t cl = rd->compute_list_begin();
	auto pass = [&](int k, int stage) {
		Push c = { stage, G.active, G.total, p_average ? 1 : 0, dx, g, 0.f, p.cfl, p.dt_max, p.dry, p.max_speed, p.foam_decay };
		PackedByteArray pb;
		pb.resize(sizeof(Push));
		std::memcpy(pb.ptrw(), &c, sizeof(Push));
		rd->compute_list_bind_compute_pipeline(cl, pipeline[k]);
		rd->compute_list_bind_uniform_set(cl, set[k], 0);
		rd->compute_list_set_push_constant(cl, pb, sizeof(Push));
		rd->compute_list_dispatch(cl, k == 1 ? 1 : groups, 1, 1);
		rd->compute_list_add_barrier(cl);
	};
	for (int s = 0; s < p_steps; s++) {
		pass(0, 0);
		pass(1, 0);
		pass(2, 0);
		pass(0, 1);
		pass(2, 1);
	}
	rd->compute_list_end();
	rd->submit();
	rd->sync();
	const PackedByteArray hb = rd->buffer_get_data(buf[6]);
	if (hb.size() < 16) return false;
	float t[4];
	std::memcpy(t, hb.ptr(), 16);
	if (!std::isfinite(t[2]) || t[2] <= 0.f) return false;
	time += t[2]; // counted per run, so a long one keeps its precision
	avg_time += t[3];
	PackedByteArray z;
	z.resize(16);
	z.fill(0);
	rd->buffer_update(buf[6], 0, 16, z);
	return true;
}

bool RiverGpu::read() {
	const PackedByteArray ub = rd->buffer_get_data(buf[0], 0, (uint32_t)G.active * 16), lb = rd->buffer_get_data(buf[5]);
	if (ub.size() < (int64_t)G.active * 16 || lb.size() < (int64_t)G.active * 8) return false;
	const float *u = (const float *)ub.ptr(), *l = (const float *)lb.ptr();
	for (int i = 0; i < G.active; i++) {
		h[i] = u[i * 4];
		hu[i] = u[i * 4 + 1];
		hv[i] = u[i * 4 + 2];
		hf[i] = u[i * 4 + 3];
		if (!std::isfinite(h[i]) || !std::isfinite(hu[i]) || !std::isfinite(hv[i])) return false;
		spill[i] += l[i * 2];
		spilled += l[i * 2];
		drained += l[i * 2 + 1];
	}
	PackedByteArray z;
	z.resize(lb.size());
	z.fill(0);
	rd->buffer_update(buf[5], 0, (uint32_t)z.size(), z);
	return true;
}

double RiverGpu::volume() const {
	double s = 0.0;
	for (float v : h) s += v;
	return s * dx * dx;
}

bool RiverGpu::finish(sc::RiverSim &S) {
	if (!read()) return false;
	S.time = time;
	S.drained = drained;
	S.spilled = spilled;
	S.added = (double)S.total_inflow() * time;
	for (int i = 0; i < G.active; i++) S.spill_at[G.cell[i]] = spill[i];
	if (avg_time > 1.0) {
		const PackedByteArray ab = rd->buffer_get_data(buf[7], 0, (uint32_t)G.active * 16);
		if (ab.size() < (int64_t)G.active * 16) return false;
		const float *a = (const float *)ab.ptr();
		const float k = (float)(1.0 / avg_time);
		for (int i = 0; i < G.active; i++) {
			h[i] = a[i * 4] * k;
			hu[i] = a[i * 4 + 1] * k;
			hv[i] = a[i * 4 + 2] * k;
			hf[i] = a[i * 4 + 3] * k;
			if (!std::isfinite(h[i])) return false;
		}
	}
	sc::swe_store(S, G, h, hu, hv, hf);
	return true;
}
