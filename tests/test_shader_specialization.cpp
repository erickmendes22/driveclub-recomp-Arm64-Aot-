// Synthetic resource descriptors only. Exercise the production specialization
// constructor/comparison and binding accounting used by cache hits. The fetch
// parser is irrelevant to these compute/fragment fixtures and is excluded.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "shader_recompiler/specialization.h"
#include "shader_recompiler/specialization_memo.h"

namespace Common::Log {
bool ShouldLog(std::string_view, Level) { return false; }
void Write(std::string_view, Level, const char*, int, const char*, std::string&&) {}
}
void assert_fail_impl() { std::abort(); }
[[noreturn]] void unreachable_impl() { std::abort(); }
static unsigned fetch_views = 0;

namespace Shader::Gcn {
std::optional<FetchShaderData> ParseFetchShader(const Shader::Info& info) {
    assert(!info.has_fetch_shader);
    return std::nullopt;
}
const FetchShaderData* ViewFetchShader(const Shader::Info& info) {
    ++fetch_views;
    assert(!info.has_fetch_shader);
    return nullptr;
}
}

static unsigned failures = 0, checks = 0;
static void Check(bool ok, const char* message) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", message);
    }
}

static Shader::BufferResource Resource(AmdGpu::Buffer sharp, bool written = true) {
    Shader::BufferResource result{};
    std::memcpy(result.sharp_fetch.immediates.data(), &sharp, sizeof(sharp));
    result.is_written = written;
    result.used_types = Shader::IR::Type::U32;
    return result;
}

static Shader::ImageResource Image(u32 levels, Shader::MipStorageFallbackMode mode) {
    auto sharp = AmdGpu::Image::Null(false);
    sharp.base_address = 0x1000;
    sharp.last_level = levels - 1;
    Shader::ImageResource result{};
    std::memcpy(result.sharp_fetch.immediates.data(), &sharp, sizeof(sharp));
    result.mip_fallback_mode = mode;
    result.is_written = true;
    return result;
}

static Shader::StageSpecialization Spec(const Shader::Info& info) {
    Shader::RuntimeInfo runtime{};
    runtime.Initialize(info.hw_stage, info.sw_stage);
    return {info, runtime, Shader::Profile{}, Shader::Backend::Bindings{}};
}

int main() {
    // The same bytecode can have V# descriptors with/without lane addressing.
    // CalculateBufferAddress bakes this choice into IR, so it needs a distinct
    // specialization even though stride and all formats are unchanged.
    auto sharp = AmdGpu::Buffer::Placeholder(256);
    sharp.stride = 4;
    Shader::Info ordinary{}, lane{}, coherent{};
    for (auto* info : {&ordinary, &lane, &coherent}) {
        info->hw_stage = Shader::HwStage::Compute;
        info->sw_stage = Shader::SwStage::Compute;
    }
    ordinary.buffers.push_back(Resource(sharp));
    sharp.add_tid_enable = 1;
    lane.buffers.push_back(Resource(sharp));
    sharp.add_tid_enable = 0;
    sharp.mtype = 3;
    coherent.buffers.push_back(Resource(sharp));
    const auto base = Spec(ordinary), tid = Spec(lane), shared = Spec(coherent);
    Check(!(base == tid), "lane-addressed buffer must not reuse ordinary module");
    Check(!(tid == base), "ordinary buffer must not reuse lane-addressed module");
    Check(!(base == shared), "coherent storage buffer must not reuse noncoherent module");
    Check(base == Spec(ordinary), "identical descriptors still reuse their module");
    // Base addresses and record counts are runtime data. Do not turn these
    // ordinary buffer rebindings into redundant shader compilations.
    auto rebound = ordinary;
    sharp = ordinary.buffers[0].GetSharp(ordinary);
    sharp.base_address = 0x400000;
    sharp.num_records = 1024;
    rebound.buffers[0] = Resource(sharp);
    Check(base == Spec(rebound), "runtime address/size changes retain compatible shader");
    Shader::RuntimeInfo runtime{};
    runtime.Initialize(ordinary.hw_stage, ordinary.sw_stage);
    Shader::StageSpecializationKey saved;
    saved.Build(ordinary, runtime, {});
    Check(saved.Matches(ordinary, runtime, {}), "streamed memo matches the saved descriptor key");
    Check(saved.Matches(rebound, runtime, {}), "streamed memo ignores rebinding address and nonzero count");
    Check(!saved.Matches(lane, runtime, {}) && !saved.Matches(coherent, runtime, {}),
          "streamed memo rejects descriptor differences required by shader code");
    Shader::StageSpecializationKey::FetchView fetch;
    const unsigned before_fetch = fetch_views;
    Check(!saved.Matches(ordinary, runtime, {.unified = 1}, &fetch) &&
              !fetch.has_value() && fetch_views == before_fetch,
          "a mismatched binding is rejected before accessing the fetch shader");
    Check(!saved.Matches(lane, runtime, {}, &fetch) &&
              saved.Matches(ordinary, runtime, {}, &fetch) && fetch_views == before_fetch + 1,
          "alternate keys share one fetch lookup, including a missing fetch shader");
    Shader::Info uniforms{};
    uniforms.hw_stage = Shader::HwStage::Fragment;
    uniforms.sw_stage = Shader::SwStage::Fragment;
    Shader::RuntimeInfo fragment_runtime{};
    fragment_runtime.Initialize(uniforms.hw_stage, uniforms.sw_stage);
    Shader::Profile qualcomm{};
    qualcomm.uniform_buffer_max_range = 16384;
    qualcomm.uniform_buffer_alignment = 64;
    qualcomm.uniform_buffer_slots = 8;
    sharp = AmdGpu::Buffer::Placeholder(128);
    sharp.base_address = 0x400000;
    sharp.stride = 4;
    uniforms.buffers.push_back(Resource(sharp, false));
    const Shader::StageSpecialization ubo{uniforms, fragment_runtime, qualcomm, {}};
    Check(ubo.buffers[0].uniform_buffer_size_log2 != 0, "bounded read-only FS buffer uses a UBO");
    auto large_uniform = uniforms;
    sharp.num_records = 8192;
    large_uniform.buffers[0] = Resource(sharp, false);
    Check(!(ubo == Shader::StageSpecialization{large_uniform, fragment_runtime, qualcomm, {}}),
          "UBO cannot be reused for an oversized storage binding");
    saved.Build(uniforms, fragment_runtime, {}, qualcomm);
    Check(saved.Matches(uniforms, fragment_runtime, {}) &&
          !saved.Matches(large_uniform, fragment_runtime, {}),
          "the exact memo sees UBO-to-storage transitions");
    auto same_bucket = uniforms;
    sharp.num_records = 129;
    same_bucket.buffers[0] = Resource(sharp, false);
    Check(saved.Matches(same_bucket, fragment_runtime, {}) &&
          ubo == Shader::StageSpecialization{same_bucket, fragment_runtime, qualcomm, {}},
          "changing the real range within a UBO class reuses the shader");
    auto smaller_bucket = uniforms;
    sharp.num_records = 64;
    smaller_bucket.buffers[0] = Resource(sharp, false);
    Check(!saved.Matches(smaller_bucket, fragment_runtime, {}),
          "changing the compiled UBO array class requires another shader");
    for (const u32 alignment : {4u, 16u, 64u, 128u, 256u}) {
        auto p = qualcomm;
        p.uniform_buffer_alignment = alignment;
        for (u32 size = 4; size <= 16384; size += 4) {
            auto candidate = AmdGpu::Buffer::Placeholder(size);
            const auto cls = Shader::UniformBufferSizeLog2(p, uniforms, uniforms.buffers[0], candidate, 0);
            if (!cls) continue;
            const u32 safe = Shader::UniformWideVectors(1u << cls, alignment);
            Check(safe * 16 <= size, "wide UBO loads fit the actual descriptor even without alignment padding");
        }
    }
    auto overflowing = AmdGpu::Buffer::Placeholder(0x40000080u);
    overflowing.stride = 4;
    Check(!Shader::UniformBufferSizeLog2(qualcomm, uniforms, uniforms.buffers[0], overflowing, 0),
          "overflowing guest range cannot masquerade as a small uniform buffer");
    auto writable_uniform = uniforms;
    writable_uniform.buffers[0].is_written = true;
    Check(Shader::StageSpecialization{writable_uniform, fragment_runtime, qualcomm, {}}
              .buffers[0].uniform_buffer_size_log2 == 0,
          "a writable resource stays in storage");

    auto changed_runtime = runtime;
    changed_runtime.hw.cs.workgroup_size[0] = 16;
    Check(!saved.Matches(ordinary, changed_runtime, {}),
          "streamed memo rejects different shader runtime state");
    auto extra_buffer = ordinary;
    extra_buffer.buffers.push_back(ordinary.buffers.front());
    Check(!saved.Matches(extra_buffer, runtime, {}) && !saved.Matches({}, runtime, {}),
          "streamed memo rejects longer and shorter descriptor layouts");
    auto from_table = ordinary;
    auto& table_sharp = from_table.buffers.front().sharp_fetch;
    table_sharp.offsets = {0, 1, 2, 3};
    table_sharp.load_mask = 0xf;
    from_table.flattened_ud_buf.resize(4);
    const auto base_sharp = ordinary.buffers[0].GetSharp(ordinary);
    std::memcpy(from_table.flattened_ud_buf.data(), &base_sharp, sizeof(base_sharp));
    saved.Build(from_table, runtime, {});
    bool reused_inline_data = false;
    const unsigned before_inline = fetch_views;
    Check(saved.Matches(from_table, runtime, {}, nullptr, &reused_inline_data) &&
              reused_inline_data && fetch_views == before_inline,
          "unchanged inline words skip the specialization resource walk");
    reused_inline_data = false;
    auto other_program = from_table;
    other_program.buffers.clear();
    Check(!saved.Matches(other_program, runtime, {}, nullptr, &reused_inline_data) &&
              !reused_inline_data,
          "an unrelated program with identical data cannot use the inline shortcut");
    std::array<u32, 4> recorded{};
    const auto lane_sharp = lane.buffers[0].GetSharp(lane);
    std::memcpy(recorded.data(), &lane_sharp, sizeof(lane_sharp));
    Shader::Info::UdSnapshots()[0] = {
        .info = &from_table, .flat = recorded.data(), .flat_size = u32(recorded.size()),
    };
    Shader::Info::NumUdSnapshots() = 1;
    Check(!saved.Matches(from_table, runtime, {}, nullptr, &reused_inline_data) &&
              !reused_inline_data,
          "shader key resolves descriptors from the recorded draw's resource table");
    Shader::Info::NumUdSnapshots() = 0;
    Check(saved.Matches(from_table, runtime, {}),
          "shader key uses the current table again after the draw snapshot");
    table_sharp.offsets = {3, 2, 1, 0};
    std::reverse(from_table.flattened_ud_buf.begin(), from_table.flattened_ud_buf.end());
    Check(saved.Matches(from_table, runtime, {}), "noncontiguous descriptor fetch preserves word order");
    table_sharp.offsets[2] = Shader::UNKNOWN_LOCATION;
    Check(!saved.Matches(from_table, runtime, {}), "unknown descriptor word invalidates memo hit");
    sharp.mtype = 2;
    rebound.buffers[0] = Resource(sharp);
    Check(base == Spec(rebound), "noncoherent memory classes remain equivalent");
    auto readonly = ordinary, readonly_coherent = coherent;
    readonly.buffers[0].is_written = false;
    readonly_coherent.buffers[0].is_written = false;
    Check(Spec(readonly) == Spec(readonly_coherent),
          "readonly buffers do not need write-coherence permutations");

    // CompileModule advances one binding for each mip descriptor. A warmed
    // fragment stage must leave the next stage at the identical binding index.
    Shader::Info fragment{};
    fragment.hw_stage = Shader::HwStage::Fragment;
    fragment.sw_stage = Shader::SwStage::Fragment;
    fragment.buffers.resize(2);
    fragment.samplers.resize(1);
    fragment.ud_mask.mask = 0b1001;
    for (const u32 levels : {1u, 2u, 4u, 10u, 16u}) {
        fragment.images.clear();
        fragment.images.push_back(Image(levels, Shader::MipStorageFallbackMode::DynamicIndex));
        fragment.images.push_back(Image(4, Shader::MipStorageFallbackMode::None));
        Shader::Backend::Bindings binding{.unified = 7, .buffer = 3, .user_data = 2};
        fragment.AddBindings(binding);
        Check(binding.unified == 7 + 2 + levels + 1 + 1,
              "cached mip-array stage must preserve next-stage descriptor bindings");
        Check(binding.buffer == 5 && binding.user_data == 4,
              "mip descriptor count must not shift buffer/push-constant indexes");
    }

    using Probe = Shader::SpecializationMemoProbe;
    Shader::SpecializationMemoValidation sampled;
    unsigned comparisons = 0;
    bool accepted = true;
    for (unsigned i = 0; i < 2048; ++i) {
        const auto result = sampled.Probe(3, [&] { ++comparisons; return true; });
        accepted &= result == Probe::Checked || result == Probe::Unchecked;
    }
    Check(accepted, "correct sampled memo remains usable");
    Check(comparisons == 3, "sampling checks first hit and exact 1024-hit intervals");
    Shader::SpecializationMemoValidation exhaustive;
    bool checked_all = true;
    for (unsigned i = 0; i < 5; ++i) {
        checked_all &= exhaustive.Probe(2, [] { return true; }) == Probe::Checked;
    }
    Check(checked_all, "check-all validates every hit");
    Check(exhaustive.Probe(2, [] { return false; }) == Probe::Mismatch,
          "first wrong memo is rejected before returning the cached module");
    Check(exhaustive.disabled, "mismatching program's memo remains disabled");
    comparisons = 0;
    Check(exhaustive.Probe(2, [&] { ++comparisons; return true; }) == Probe::Disabled &&
              comparisons == 0,
          "disabled memo always falls back without repeated expensive comparisons");
    Shader::SpecializationMemoValidation unchecked, off;
    Check(unchecked.Probe(1, [&] { ++comparisons; return false; }) == Probe::Unchecked &&
              comparisons == 0,
          "reuse mode keeps specialization construction lazy");
    Check(off.Probe(0, [&] { ++comparisons; return false; }) == Probe::Disabled &&
              comparisons == 0 && off.candidates == 0,
          "disabled mode never accepts a memo candidate");
    std::printf("%s: %u shader specialization/binding checks, %u failures\n",
                failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
