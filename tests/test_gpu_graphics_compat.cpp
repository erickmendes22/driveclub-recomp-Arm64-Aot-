// SPDX-License-Identifier: GPL-2.0-or-later
#include <cassert>
#include <cstdio>
#include "video_core/renderer_vulkan/vk_graphics_compat.h"
using namespace Vulkan::GraphicsCompat;
static_assert(!RangeBarriers(nullptr, true));
static_assert(RangeBarriers(nullptr, false));
static_assert(RangeBarriers("1", true));
static_assert(!RangeBarriers("0", false));
static_assert(!LocalTextureSets(nullptr, true));
static_assert(LocalTextureSets(nullptr, false));
static_assert(LocalTextureSets("1", true));
static_assert(AndroidMaterialTextureSets(nullptr, "Adreno (TM) 840"));
static_assert(!AndroidMaterialTextureSets(nullptr, "Adreno (TM) 830"));
static_assert(!AndroidMaterialTextureSets("0", "Adreno (TM) 840"));
static_assert(IsScaledVrsScene(640, 360, 360, true, true));
static_assert(IsScaledVrsScene(848, 480, 480, true, true));
static_assert(!IsScaledVrsScene(768, 512, 360, true, true));
static_assert(!IsScaledVrsScene(640, 360, 360, true, false));
static_assert(!IsScaledVrsScene(640, 360, 360, false, true));
static_assert(DefaultDrawBatch("Adreno (TM) 840", true) == 256);
static_assert(DefaultDrawBatch("Adreno (TM) 830", true) == 96);
static_assert(DefaultDrawBatch("Adreno (TM) 840", false) == 96);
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
static_assert(PrimedGbuffer(true, true, false, true, false, false, false, 3));
static_assert(!PrimedGbuffer(true, true, false, true, true, false, false, 3));
static_assert(!PrimedGbuffer(true, true, false, true, false, true, false, 3));
static_assert(!PrimedGbuffer(true, true, false, true, false, false, true, 3));
static_assert(!PrimedGbuffer(true, true, false, true, false, false, false, 1));
static_assert(!PrimedGbuffer(true, true, false, false, false, false, false, 3));
static_assert(!PrimedGbuffer(false, true, false, true, false, false, false, 3));
static_assert(MirrorSceneExtent(768, 512));
static_assert(!MirrorSceneExtent(752, 424)); // Android Balanced at 720p can have a 768-wide pitch.
static_assert(!MirrorSceneExtent(0, 0));

static_assert(IsReplaceableTemporalShader(0xfdd72cf1, 3, 1, false));
static_assert(IsReplaceableTemporalShader(0x403f86d4, 4, 1, false));
static_assert(!IsReplaceableTemporalShader(0x446ed5af, 4, 2, false));
static_assert(!IsReplaceableTemporalShader(0x430587e6, 5, 2, false));
static_assert(!IsReplaceableTemporalShader(0x403f86d4, 4, 2, false));
static_assert(!IsReplaceableTemporalShader(0x403f86d4, 4, 1, true));
static_assert(!IsReplaceableTemporalShader(0x403f86d4, 3, 1, false));

int main(){assert(!RangeBarriers(nullptr,true));std::puts("PASS: Android Vulkan defaults, attachmentless and mirror extent guards");}
