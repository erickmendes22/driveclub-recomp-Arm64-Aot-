#!/usr/bin/env python3
"""Run production preload and descriptor-layout loops with synthetic metadata.

Only archive I/O and Vulkan object creation are mocked. The functions under test
are extracted unchanged from the renderer, including the early cached-module
return. No game bytes or graphics device are required.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PREFIX = "gpu/shadps4/video_core/renderer_vulkan/"


def body(text, signature):
    start = text.index("{", text.index(signature))
    depth = 1
    end = start + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start + 1:end - 1]


STUBS = r'''
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using u8 = std::uint8_t;
using u16 = std::uint16_t;
#define ASSERT(x) assert(x)
namespace boost::container {
template <typename T, size_t> using small_vector = std::vector<T>;
}
namespace vk {
using ShaderModule = unsigned;
enum class DescriptorType { eStorageBuffer, eUniformBuffer, eStorageImage, eSampledImage, eSampler };
struct ShaderStageFlagBits { static constexpr unsigned eCompute = 32; };
struct DescriptorSetLayoutBinding {
    u32 binding{};
    DescriptorType descriptorType{};
    u32 descriptorCount{};
    unsigned stageFlags{};
    bool operator==(const DescriptorSetLayoutBinding&) const = default;
};
}
namespace AmdGpu { struct Buffer {}; }
namespace Shader {
namespace Backend {
struct Bindings {
    u32 unified{}, buffer{}, user_data{};
    bool operator==(const Bindings&) const = default;
};
}
enum class HwStage { Fragment, Vertex, Compute };
enum class SwStage { Fragment, Vertex, Compute };
struct RuntimeInfo {
    struct { struct { bool motion_vectors{}; } fs, vs; } hw;
};
struct Info;
struct ImageResource {
    u32 count{};
    bool is_written{true};
    u32 NumBindings(const Info&) const { return count; }
};
struct BufferResource { AmdGpu::Buffer GetSharp(const Info&) const { return {}; } };
struct Info {
    struct UserDataMask {
        u32 mask{};
        u32 NumRegs() const noexcept { return std::popcount(mask); }
    } ud_mask;
    HwStage hw_stage{};
    SwStage sw_stage{};
    u64 pgm_hash{};
    std::vector<BufferResource> buffers;
    std::vector<ImageResource> images;
    std::vector<unsigned> samplers;
};
namespace Gcn { struct FetchShaderData {}; }
struct StageSpecialization {
    Info* info{};
    RuntimeInfo runtime_info{};
    struct Image { u32 num_bindings{}; };
    std::vector<Image> images;
};
}
namespace Serialization {
struct Archive { Shader::Info info; };
}
using PipelineImageBindingCounts = std::array<std::vector<u32>, 3>;
namespace Storage {
enum class BlobType { ShaderBinary };
struct DataBase {
    static DataBase& Instance() { static DataBase db; return db; }
    void Load(BlobType, const std::string&, std::vector<u32>& data) { data = {123}; }
};
}
namespace fmt { template <typename... T> std::string format(T&&...) { return {}; } }
u64 XXH3_64bits(const void*, size_t) { return 123; }
unsigned compilations{};
vk::ShaderModule CompileSPV(const std::vector<u32>&, unsigned) { return ++compilations; }
vk::ShaderModule CompileGuestSPV(const std::vector<u32>& code, const auto& instance,
                               const Shader::Info&, const Shader::RuntimeInfo&) {
    return CompileSPV(code, instance.GetDevice());
}
bool LoadShaderMeta(Serialization::Archive& ar, Shader::Info& info,
    std::optional<Shader::Gcn::FetchShaderData>&, Shader::StageSpecialization& spec, u64& hash) {
    info = ar.info;
    for (const auto& image : info.images) spec.images.push_back({image.count});
    hash = 123;
    return true;
}
struct Program {
    struct Module {
        vk::ShaderModule module;
        Shader::StageSpecialization spec;
        u64 cache_hash;
    };
    Shader::Info info;
    std::vector<Module> modules;
    void AddPermut(vk::ShaderModule m, Shader::StageSpecialization s, u64 h) {
        modules.push_back({m, std::move(s), h});
    }
};
struct ProgramMap {
    std::unordered_map<u64, std::unique_ptr<Program>> values;
    struct Iterator {
        decltype(values)::iterator it;
        auto& value() { return it->second; }
    };
    auto try_emplace(u64 hash) {
        auto [it, added] = values.try_emplace(hash);
        return std::pair{Iterator{it}, added};
    }
};
struct PipelineCache {
    struct Selection {
        struct { bool motion_vectors{}; std::array<u64, 3> stage_hashes{}; } graphics_key;
        PipelineImageBindingCounts image_binding_counts;
        std::array<Shader::RuntimeInfo, 3> runtime_infos;
        std::array<const Shader::Info*, 3> infos{};
        std::array<vk::ShaderModule, 3> modules{};
        std::optional<Shader::Gcn::FetchShaderData> owned_fetch_shader;
    } sel;
    struct { u64 value{}; } compute_key;
    struct { unsigned GetDevice() const { return 0; } } instance;
    ProgramMap program_cache;
    bool LoadPipelineStage(Serialization::Archive&, size_t);
};
constexpr unsigned LogicalStageToStageBit[] = {1, 2, 32};
using Layout = std::vector<vk::DescriptorSetLayoutBinding>;
unsigned checks{}, failures{};
void Check(bool ok, const char* label) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL: %s\n", label); }
}
'''

TEST = r'''
int main() {
    for (const bool compute : {false, true}) {
        PipelineCache cache;
        Shader::Info shader;
        shader.hw_stage = compute ? Shader::HwStage::Compute : Shader::HwStage::Fragment;
        shader.sw_stage = compute ? Shader::SwStage::Compute : Shader::SwStage::Fragment;
        shader.pgm_hash = 0x12345678;
        shader.ud_mask.mask = 0b101101;
        shader.buffers.resize(2);
        shader.samplers.resize(1);
        shader.images = {{2, true}, {1, false}};
        for (const u32 levels : {2u, 10u, 2u}) {
            shader.images[0].count = levels;
            Serialization::Archive metadata{shader};
            cache.compute_key.value = levels;
            cache.sel.graphics_key.stage_hashes[0] = levels;
            Check(cache.LoadPipelineStage(metadata, 0), "shader metadata loads");
            Check(cache.sel.image_binding_counts[0] == std::vector<u32>{levels, 1},
                  "selected permutation retains its descriptor array counts");
            const auto* shared_info = cache.sel.infos[0];
            Check(shared_info->images[0].count == 2,
                  "fixture actually reuses first Info for a different permutation");
            Layout cold, warm;
            if (compute) {
                cold = ComputeLayout(&shader, false, {});
                warm = ComputeLayout(shared_info, true, cache.sel.image_binding_counts[0]);
            } else {
                Shader::Info vertex;
                vertex.hw_stage = Shader::HwStage::Vertex;
                vertex.sw_stage = Shader::SwStage::Vertex;
                vertex.buffers.resize(1);
                Shader::Backend::Bindings cold_fragment_end{}, warm_fragment_end{};
                cold = GraphicsLayout({&shader, &vertex, nullptr}, false, nullptr,
                                      cold_fragment_end);
                warm = GraphicsLayout({shared_info, &vertex, nullptr}, true,
                                      &cache.sel.image_binding_counts, warm_fragment_end);
                if (test_fragment_binding_end) {
                    Check(cold_fragment_end == Shader::Backend::Bindings{levels + 4, 2, 4},
                          "fragment offsets preserve descriptor, buffer and user-data slots");
                    Check(warm_fragment_end == cold_fragment_end,
                          "preload preserves selected fragment offsets for omitted stages");
                }
                Check(warm.back().binding == levels + 4,
                      "later graphics stage starts after selected mip-array binding range");
                if (test_uniform_buffer) {
                    Check(warm.back().descriptorType == vk::DescriptorType::eUniformBuffer,
                          "selected uniform buffer type survives preloading");
                }
            }
            Check(warm == cold, "preloaded layout equals cold layout of selected permutation");
            Check(warm[2].descriptorCount == levels && warm[3].binding == levels + 2,
                  "image array and following image use the selected permutation's range");
        }
        Check(cache.program_cache.values.size() == 1 &&
                  cache.program_cache.values.begin()->second->modules.size() == 2,
              "warm module reuse does not duplicate program or permutation");
    }
    Check(compilations == 4, "revisited permutations reuse their compiled module");
    std::printf("%s: %u preload/layout checks, %u failures\n",
                failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--baseline-ref")
    parser.add_argument("--expect-failure", action="store_true")
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()

    def read(name):
        if args.baseline_ref:
            return subprocess.check_output(
                ["git", "show", f"{args.baseline_ref}:{PREFIX}{name}"], cwd=ROOT, text=True)
        return (ROOT / PREFIX / name).read_text()

    loader = body(read("vk_pipeline_serialization.cpp"),
                  "bool PipelineCache::LoadPipelineStage(")
    graphics = body(read("vk_graphics_pipeline.cpp"),
                    "GraphicsPipeline::BuildDescSetLayout(").split("uses_push_descriptors")[0]
    # Locate the binding loop directly, ending before Vulkan object creation.
    compute_src = read("vk_compute_pipeline.cpp")
    compute = compute_src[compute_src.index("    u32 binding{};"):
                          compute_src.index("    const vk::PushConstantRange push_constants")]
    generated = STUBS + "\nbool PipelineCache::LoadPipelineStage(Serialization::Archive& ar, size_t stage) {" + loader + "}\n"
    generated += "constexpr bool test_fragment_binding_end = " + ("true" if "fragment_binding_end." in graphics else "false") + ";\n"
    generated += "constexpr bool test_uniform_buffer = " + (
        "true" if "UniformBufferMask" in graphics else "false") + ";\n"
    generated += "Layout GraphicsLayout(std::array<const Shader::Info*, 3> stages, bool preloading, const PipelineImageBindingCounts* image_binding_counts, Shader::Backend::Bindings& fragment_binding_end) {"
    if "UniformBufferMask" in graphics:
        generated += "const auto UniformBufferMask = [](Shader::SwStage stage) -> u16 { return stage == Shader::SwStage::Vertex; };"
    generated += graphics + "return bindings;}\n"
    generated += "Layout ComputeLayout(const Shader::Info* info, bool preloading, std::span<const u32> image_binding_counts) {" + compute + "return bindings;}\n"
    generated += TEST
    with tempfile.TemporaryDirectory(prefix="driveclub-preload-") as directory:
        source, executable = Path(directory) / "probe.cpp", Path(directory) / "probe"
        source.write_text(generated)
        subprocess.run([args.cxx, "-std=c++20", "-O1", str(source), "-o", str(executable)], check=True)
        result = subprocess.run([str(executable)], check=False)
    if args.expect_failure:
        if result.returncode != 1:
            raise SystemExit("baseline did not reproduce the expected layout failures")
    else:
        raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()
