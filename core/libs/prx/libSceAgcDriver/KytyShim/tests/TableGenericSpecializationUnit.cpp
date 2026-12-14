#include "graphics/shader/recompiler/ShaderRecompiler.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/recompiler/ir/passes/TableMode.h"
#include "graphics/shader/shaderCompiler.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace Libs::Graphics;
namespace Recompiler = Libs::Graphics::ShaderRecompiler;
namespace IR         = Recompiler::IR;

constexpr uint32_t Format32x4Float = 77u;
constexpr uint32_t Format8888UNorm = 56u;
constexpr uint32_t SwizzleXyzw     = 0xfacu;
constexpr uint64_t BufferAddress   = 0x200810000ull;
constexpr uint64_t ImageAddress    = 0x200820000ull;
constexpr uint32_t TextureTexels   = 16u;

constexpr std::array<uint32_t, 6> VertexWords {
    0xe00c2000u, 0x80020100u, 0xbf8c3f70u, 0xf80008cfu, 0x04030201u, 0xbf810000u,
};

constexpr std::array<uint32_t, 8> PixelWords {
    0x7e0402f0u, 0x7e0602f0u, 0xf0800f08u, 0x00610402u, 0xbf8c3f70u, 0xf800180fu, 0x07060504u, 0xbf810000u,
};

int g_failures = 0;

void Check(bool condition, const std::string& what) {
	if (condition) return;
	std::fprintf(stderr, "FAILED: %s\n", what.c_str());
	++g_failures;
}

std::array<uint32_t, 4> MakeVSharp(uint64_t address, uint32_t stride, uint32_t records, uint32_t format,
                                   bool swizzle = false, bool add_tid = false) {
	return {static_cast<uint32_t>(address),
	        static_cast<uint32_t>((address >> 32u) & 0xffffu) | (stride << 16u) | (swizzle ? (1u << 31u) : 0u),
	        records,
	        SwizzleXyzw | (format << 12u) | (swizzle ? (1u << 21u) : 0u) | (add_tid ? (1u << 23u) : 0u) | (1u << 24u)};
}

std::array<uint32_t, 8> MakeTSharp(uint64_t address) {
	const auto base = address >> 8u;
	return {static_cast<uint32_t>(base),
	        static_cast<uint32_t>((base >> 32u) & 0xffu) | (Format8888UNorm << 20u) | (3u << 30u),
	        TextureTexels - 1u,
	        SwizzleXyzw | (9u << 28u),
	        0u,
	        0u,
	        0u,
	        0u};
}

Recompiler::TranslateResult TranslateVertex(std::span<const uint32_t> code, const ShaderVertexInputInfo& info) {
	const std::vector<uint32_t> user_data(16, 0u);
	Recompiler::CompileOptions  options;
	options.stage              = ShaderType::Vertex;
	options.wave_size          = 64;
	options.host_subgroup_size = 64;
	options.user_data_base     = 8;
	options.shader_hash        = 0x71u;
	options.dump_ir            = false;
	options.user_data          = user_data;
	options.input_info.vertex  = &info;
	const auto source          = Recompiler::PrepareShaderSource(code, options);
	return Recompiler::TranslateProgram(source.decoded, options);
}

Recompiler::TranslateResult TranslatePixel(std::span<const uint32_t> code, const ShaderPixelInputInfo& info) {
	const std::vector<uint32_t> user_data(16, 0u);
	Recompiler::CompileOptions  options;
	options.stage              = ShaderType::Pixel;
	options.wave_size          = 64;
	options.host_subgroup_size = 64;
	options.user_data_base     = 0;
	options.shader_hash        = 0x72u;
	options.dump_ir            = false;
	options.user_data          = user_data;
	options.input_info.pixel   = &info;
	const auto source          = Recompiler::PrepareShaderSource(code, options);
	return Recompiler::TranslateProgram(source.decoded, options);
}

bool TryEnterTable(Recompiler::TranslateResult translated, const IR::ResourceSpecialization& spec, std::string& reason) {
	IR::ApplyResourceSpecialization(translated.program, spec, 16u);
	return IR::EnterTableMode(translated.program, reason);
}

}

int main() {
	ShaderVertexInputInfo vertex_info {};
	vertex_info.wave_size = 64;
	const auto vs_base    = TranslateVertex(VertexWords, vertex_info);
	const auto vs_plan    = IR::ExtractResourcePlan(vs_base.program);

	IR::ResourceSpecialization generic_vs;
	const char*                shape_refusal = nullptr;
	Check(IR::GenericGraphicsShape(vs_plan, generic_vs, &shape_refusal), "VS GenericGraphicsShape must succeed");
	Check(generic_vs.buffers.size() == 1u &&
	          (generic_vs.buffers[0].packed_stride & (IR::RuntimeBufferAddressing | IR::RuntimeBufferFormat)) ==
	              (IR::RuntimeBufferAddressing | IR::RuntimeBufferFormat),
	      "VS generic shape must set RuntimeBufferAddressing | RuntimeBufferFormat");
	std::string reason;
	Check(!TryEnterTable(TranslateVertex(VertexWords, vertex_info), generic_vs, reason) &&
	          reason == "an aliased, indirect, swizzled or ADD_TID buffer",
	      "EnterTableMode must refuse unspecialized generic VS buffer");

	std::array<uint32_t, 16> vs_user {};
	const auto               plain_vsharp = MakeVSharp(BufferAddress, 16u, 4u, Format32x4Float);
	std::copy(plain_vsharp.begin(), plain_vsharp.end(), vs_user.begin());
	IR::ResourceSnapshot       plain_snap;
	IR::ResourceSpecialization plain_spec;
	Check(IR::MaterializeDirectResources(vs_plan, {.user_data = vs_user}, plain_snap, plain_spec),
	      "MaterializeDirectResources must succeed for plain generic VS buffer");
	Check(plain_spec.buffers.size() == 1u &&
	          (plain_spec.buffers[0].packed_stride &
	           (IR::RuntimeBufferAddressing | IR::RuntimeBufferFormat | (1u << 14u) | (1u << 20u))) == 0u &&
	          (plain_spec.buffers[0].packed_stride & IR::BufferStrideMask) == 16u &&
	          plain_spec.buffers[0].descriptor_format == Prospero::BufferFormat::k32_32_32_32Float,
	      "MaterializeDirectResources must reconstruct clean exact stride and format");
	reason.clear();
	Check(TryEnterTable(TranslateVertex(VertexWords, vertex_info), plain_spec, reason),
	      "EnterTableMode must accept plain MaterializeDirectResources VS specialization: " + reason);

	const auto swizzled_vsharp = MakeVSharp(BufferAddress, 16u, 4u, Format32x4Float, true, false);
	std::copy(swizzled_vsharp.begin(), swizzled_vsharp.end(), vs_user.begin());
	IR::ResourceSnapshot       swizzle_snap;
	IR::ResourceSpecialization swizzle_spec;
	Check(IR::MaterializeDirectResources(vs_plan, {.user_data = vs_user}, swizzle_snap, swizzle_spec),
	      "MaterializeDirectResources must decode swizzled V#");
	Check((swizzle_spec.buffers[0].packed_stride & (1u << 14u)) != 0u,
	      "MaterializeDirectResources must preserve swizzle bit (1<<14)");
	reason.clear();
	Check(!TryEnterTable(TranslateVertex(VertexWords, vertex_info), swizzle_spec, reason) &&
	          reason == "an aliased, indirect, swizzled or ADD_TID buffer",
	      "EnterTableMode must still refuse live swizzled buffer");

	const auto add_tid_vsharp = MakeVSharp(BufferAddress, 16u, 4u, Format32x4Float, false, true);
	std::copy(add_tid_vsharp.begin(), add_tid_vsharp.end(), vs_user.begin());
	IR::ResourceSnapshot       tid_snap;
	IR::ResourceSpecialization tid_spec;
	Check(IR::MaterializeDirectResources(vs_plan, {.user_data = vs_user}, tid_snap, tid_spec),
	      "MaterializeDirectResources must decode ADD_TID V#");
	Check((tid_spec.buffers[0].packed_stride & (1u << 20u)) != 0u,
	      "MaterializeDirectResources must preserve ADD_TID bit (1<<20)");
	reason.clear();
	Check(!TryEnterTable(TranslateVertex(VertexWords, vertex_info), tid_spec, reason) &&
	          reason == "an aliased, indirect, swizzled or ADD_TID buffer",
	      "EnterTableMode must still refuse live ADD_TID buffer");

	auto indirect_vs_base = TranslateVertex(VertexWords, vertex_info);
	auto indirect_vs_plan = IR::ExtractResourcePlan(indirect_vs_base.program);
	indirect_vs_plan.descriptor_sources[indirect_vs_plan.info.buffers[0].source].indirect_descriptor.emplace();
	IR::ResourceSnapshot       ind_snap;
	IR::ResourceSpecialization ind_spec;
	Check(!IR::MaterializeDirectResources(indirect_vs_plan, {.user_data = vs_user}, ind_snap, ind_spec),
	      "MaterializeDirectResources must refuse indirect buffer source");
	auto indirect_spec                              = plain_spec;
	indirect_spec.buffers[0].indirect_root          = 0u;
	reason.clear();
	Check(!TryEnterTable(TranslateVertex(VertexWords, vertex_info), indirect_spec, reason) &&
	          reason == "an aliased, indirect, swizzled or ADD_TID buffer",
	      "EnterTableMode must still refuse indirect_root buffer");

	ShaderPixelInputInfo pixel_info {};
	pixel_info.wave_size = 64;
	const auto ps_base   = TranslatePixel(PixelWords, pixel_info);
	const auto ps_plan   = IR::ExtractResourcePlan(ps_base.program);

	IR::ResourceSpecialization generic_ps;
	Check(IR::GenericGraphicsShape(ps_plan, generic_ps, &shape_refusal), "PS GenericGraphicsShape must succeed");
	Check(!generic_ps.images.empty() && generic_ps.images[0].heap &&
	          generic_ps.images[0].indirect_root == 0u,
	      "PS generic shape must convert direct image into heap indirect_root");
	reason.clear();
	Check(!TryEnterTable(TranslatePixel(PixelWords, pixel_info), generic_ps, reason) &&
	          reason == "an indirect image or one of dynamic mip levels",
	      "EnterTableMode must refuse unspecialized generic PS heap image");

	std::array<uint32_t, 16> ps_user {};
	const auto               tsharp = MakeTSharp(ImageAddress);
	std::copy(tsharp.begin(), tsharp.end(), ps_user.begin() + 4);
	ps_user[12] = 0x12u;
	ps_user[13] = 0x1000u;
	IR::ResourceSnapshot       ps_snap;
	IR::ResourceSpecialization ps_spec;
	Check(IR::MaterializeDirectResources(ps_plan, {.user_data = ps_user}, ps_snap, ps_spec),
	      "MaterializeDirectResources must succeed for direct PS image and sampler");
	Check(ps_spec.images.size() == 1u &&
	          ps_spec.images[0].indirect_root == IR::ImageResource::NoIndirectImage && !ps_spec.images[0].heap &&
	          ps_spec.images[0].numeric_class == Prospero::TextureNumericClass::Float,
	      "MaterializeDirectResources must reconstruct direct non-heap image specialization");
	reason.clear();
	Check(TryEnterTable(TranslatePixel(PixelWords, pixel_info), ps_spec, reason),
	      "EnterTableMode must accept MaterializeDirectResources PS specialization: " + reason);

	auto indirect_ps_base = TranslatePixel(PixelWords, pixel_info);
	auto indirect_ps_plan = IR::ExtractResourcePlan(indirect_ps_base.program);
	indirect_ps_plan.descriptor_sources[indirect_ps_plan.info.images[0].source].indirect_descriptor.emplace();
	IR::ResourceSnapshot       ind_ps_snap;
	IR::ResourceSpecialization ind_ps_spec;
	Check(!IR::MaterializeDirectResources(indirect_ps_plan, {.user_data = ps_user}, ind_ps_snap, ind_ps_spec),
	      "MaterializeDirectResources must refuse indirect image source");

	if (g_failures != 0) return 1;
	std::printf("kyty_shim_table_generic_specialization_unit: ok\n");
	return 0;
}
