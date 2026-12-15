// SPDX-License-Identifier: GPL-2.0-or-later
#include <array>
#include <cassert>
#include <cstdio>
#include "shader_recompiler/backend/spirv/early_fragment_tests.h"
#include "shader_recompiler/backend/spirv/empty_fragment.h"
#include "video_core/renderer_vulkan/vk_graphics_compat.h"
using namespace Vulkan::GraphicsCompat;
static_assert(MaskSceneColor(0)); // Default for every GPU and driver.
static_assert(!MaskSceneColor(3)); // Explicit original shader comparison.
static_assert(MaskSceneColor(4));
static_assert(MaskSceneColor(1) && MaskSceneColor(2) && MaskSceneColor(5) &&
              MaskSceneColor(6) && MaskSceneColor(7));
static_assert(!RangeBarriers(nullptr, true));
static_assert(RangeBarriers(nullptr, false));
static_assert(RangeBarriers("1", true));
static_assert(!RangeBarriers("0", false));
static_assert(!LocalTextureSets(nullptr, true));
static_assert(LocalTextureSets(nullptr, false));
static_assert(LocalTextureSets("1", true));
static_assert(AndroidMaterialTextureSets(nullptr, "Adreno (TM) 840"));
static_assert(AndroidMaterialTextureSets(nullptr, "Adreno (TM) 830"));
static_assert(!AndroidMaterialTextureSets("0", "Adreno (TM) 840"));
static_assert(IsScaledVrsScene(640, 360, 360, true, true));
static_assert(IsScaledVrsScene(848, 480, 480, true, true));
static_assert(!IsScaledVrsScene(768, 512, 360, true, true));
static_assert(!IsScaledVrsScene(640, 360, 360, true, false));
static_assert(!IsScaledVrsScene(640, 360, 360, false, true));
static_assert(DefaultDrawBatch("Adreno (TM) 840", true) == 256);
static_assert(DefaultDrawBatch("Adreno (TM) 830", true) == 256);
static_assert(DefaultDrawBatch("Adreno (TM) 840", false) == 96);
static_assert(DefaultDrawBatch("Turnip Adreno (TM) 840", true) == 256);
static_assert(DefaultDrawBatch("Other GPU", true) == 256);
static_assert(AndroidMaterialTextureSets(nullptr, "Turnip Adreno (TM) 840"));
static_assert(!ExtendDrawBatch(256, 256, true, true, false)); // GPU starved
static_assert(ExtendDrawBatch(256, 256, true, true, true));
static_assert(ExtendDrawBatch(256, 383, true, true, false));
static_assert(!ExtendDrawBatch(256, 384, true, true, true));
static_assert(HeavyMrtBatch(768, 512, 3));
static_assert(HeavyMrtBatch(640, 360, 3));
static_assert(!HeavyMrtBatch(768, 512, 2));
static_assert(!HeavyMrtBatch(1280, 720, 3));
static_assert(!ExtendDrawBatch(256, 256, true, true, false, true));
static_assert(!ExtendDrawBatch(256, 384, true, true, false, true));
static_assert(ExtendDrawBatch(256, 384, true, true, true, true));
static_assert(ExtendDrawBatch(256, 511, true, true, false, true));
static_assert(!ExtendDrawBatch(256, 512, true, true, true, true));
static_assert(!ExtendDrawBatch(256, 400, true, false, true, true));
static_assert(!ExtendDrawBatch(256, 400, false, true, true, true));
static_assert(!ExtendDrawBatch(256, 256, true, false, true));
static_assert(!ExtendDrawBatch(256, 256, false, true, true));
static_assert(!ExtendDrawBatch(96, 96, true, true, true));
static_assert(ExtendDrawBatch(256, 384, true, true, true, false, true));
static_assert(!ExtendDrawBatch(256, 384, true, true, false, false, true));
static_assert(!ExtendDrawBatch(256, 512, true, true, true, false, true));
static_assert(!ExtendDrawBatch(256, 256, true, false, true, false, true));
static_assert(!ExtendDrawBatch(256, 256, true, true, false, false, true));
static_assert(LimitCompositionViewport(2688, 1216, 1280, 720) == CompositionViewport{1280, 720});
static_assert(LimitCompositionViewport(2688, 1216, 1920, 1080) == CompositionViewport{1920, 1080});
static_assert(LimitCompositionViewport(960, 540, 1280, 720) == CompositionViewport{960, 540});
static_assert(LimitCompositionViewport(2688, 1216, 0, 0) == CompositionViewport{2688, 1216});
static_assert(CubeLodMode(nullptr, true) == 0);
static_assert(CubeLodMode(nullptr, false) == 2);
static_assert(CubeLodMode("1", true) == 1);
static_assert(CubeLodMode("2", true) == 2);
static_assert(!ReducedPass(true, false, true, 1)); // The Order lighting grid
static_assert(ReducedPass(true, true, true, 1));
static_assert(!ReducedPass(true, true, true, 2));
static_assert(!ReducedPass(false, true, true, 1));
static_assert(ReadOnlyGbuffer(true, true, false, true, false, false, false, 3));
static_assert(!ReadOnlyGbuffer(true, true, false, true, true, false, false, 3));
static_assert(!ReadOnlyGbuffer(true, true, false, true, false, true, false, 3));
static_assert(!ReadOnlyGbuffer(true, true, false, true, false, false, true, 3));
static_assert(!ReadOnlyGbuffer(true, true, false, true, false, false, false, 1));
static_assert(!ReadOnlyGbuffer(true, true, false, false, false, false, false, 3));
static_assert(!ReadOnlyGbuffer(false, true, false, true, false, false, false, 3));
static_assert(!StencilFaceWrites(0, false, false, false));
static_assert(!StencilFaceWrites(0xff, true, true, true));
static_assert(StencilFaceWrites(0xff, true, false, true));
static_assert(MirrorSceneExtent(768, 512));
static_assert(AuxiliaryDepthAlias(768, 512, 0x5008000000ull, 0x5008120000ull, 0x180000));
static_assert(!AuxiliaryDepthAlias(640, 360, 0, 0x120000, 0x180000));
static_assert(!AuxiliaryDepthAlias(768, 512, 0, 0x120000, 0x40000));
static_assert(!AuxiliaryDepthAlias(768, 512, 0, 0x180000, 0x180000));
static_assert(!AuxiliaryDepthAlias(768, 512, 0x120000, 0, 0x180000));
static_assert(SmallReflection(768, 512, 999, 1, 7, true));
static_assert(!SmallReflection(768, 512, 1000, 1, 7, true));
static_assert(!SmallReflection(768, 512, 6, 1, 7, true));
static_assert(!SmallReflection(768, 512, 72, 2, 7, true));
static_assert(!SmallReflection(768, 512, 72, 1, 1, true));
static_assert(!SmallReflection(768, 512, 72, 1, 7, false));
static_assert(!SmallReflection(640, 360, 72, 1, 7, true));
static_assert(!SmallReflection(752, 424, 72, 1, 7, true));
static_assert(!MirrorSceneExtent(752, 424)); // Android Balanced at 720p can have a 768-wide pitch.
static_assert(!MirrorSceneExtent(0, 0));

static_assert(IsReplaceableTemporalShader(0xfdd72cf1, 3, 1, false));
static_assert(IsReplaceableTemporalShader(0x403f86d4, 4, 1, false));
static_assert(!IsReplaceableTemporalShader(0x446ed5af, 4, 2, false));
static_assert(!IsReplaceableTemporalShader(0x430587e6, 5, 2, false));
static_assert(!IsReplaceableTemporalShader(0x403f86d4, 4, 2, false));
static_assert(!IsReplaceableTemporalShader(0x403f86d4, 4, 1, true));
static_assert(!IsReplaceableTemporalShader(0x403f86d4, 3, 1, false));

int main() {
    using Shader::Backend::SPIRV::WithEarlyFragmentTests;
    constexpr auto op = [](spv::Op opcode, u32 count) {
        return (count << 16) | u32(opcode);
    };
    const std::array<u32, 14> shader{
        spv::MagicNumber, 0x00010000, 0, 2, 0,
        op(spv::Op::OpEntryPoint, 5), u32(spv::ExecutionModel::Fragment), 1, 0x6e69616d, 0,
        op(spv::Op::OpExecutionMode, 3), 1, u32(spv::ExecutionMode::OriginUpperLeft),
        op(spv::Op::OpNop, 1),
    };
    const auto early = WithEarlyFragmentTests(shader);
    assert(early.size() == shader.size() + 3);
    assert(std::ranges::equal(std::span{early}.first(10), std::span{shader}.first(10)));
    assert(early[10] == op(spv::Op::OpExecutionMode, 3) && early[11] == 1 &&
           early[12] == u32(spv::ExecutionMode::EarlyFragmentTests));
    assert(std::ranges::equal(std::span{early}.subspan(13), std::span{shader}.subspan(10)));
    assert(WithEarlyFragmentTests(early).empty());

    auto forbidden = shader;
    forbidden[12] = u32(spv::ExecutionMode::DepthReplacing);
    assert(WithEarlyFragmentTests(forbidden).empty());
    forbidden = shader;
    forbidden.back() = op(spv::Op::OpKill, 1);
    assert(WithEarlyFragmentTests(forbidden).empty());
    forbidden.back() = op(spv::Op::OpNop, 0);
    assert(WithEarlyFragmentTests(forbidden).empty());
    forbidden = shader;
    forbidden[6] = u32(spv::ExecutionModel::Vertex);
    assert(WithEarlyFragmentTests(forbidden).empty());
    const auto& empty = Shader::Backend::SPIRV::EmptyFragment;
    assert(empty[0] == spv::MagicNumber && empty[3] == 5);
    assert(empty[10] == op(spv::Op::OpEntryPoint, 5));
    assert(empty[11] == u32(spv::ExecutionModel::Fragment));
    assert(empty[15] == op(spv::Op::OpExecutionMode, 3));
    assert(empty[17] == u32(spv::ExecutionMode::OriginUpperLeft));
    assert(empty[30] == op(spv::Op::OpReturn, 1));
    assert(empty[31] == op(spv::Op::OpFunctionEnd, 1));
    std::puts("PASS: Android Vulkan defaults, Qualcomm batch policy and empty fragment fallback");
}
