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
static_assert(DefaultDrawBatch("Adreno (TM) 840", true) == 256);
static_assert(DefaultDrawBatch("Adreno (TM) 830", true) == 96);
static_assert(DefaultDrawBatch("Adreno (TM) 840", false) == 96);
static_assert(CanComposeAtSourceSize(true, false, 1280, 720, 2161, 1216));
static_assert(!CanComposeAtSourceSize(false, false, 1280, 720, 2161, 1216));
static_assert(!CanComposeAtSourceSize(true, true, 1280, 720, 2161, 1216));
static_assert(!CanComposeAtSourceSize(true, false, 1280, 720, 960, 540));
static_assert(!CanComposeAtSourceSize(true, false, 1280, 0, 2161, 1216));
static_assert(CubeLodMode(nullptr, true) == 0);
static_assert(CubeLodMode(nullptr, false) == 2);
static_assert(CubeLodMode("1", true) == 1);
static_assert(CubeLodMode("2", true) == 2);
static_assert(!ReducedPass(true, false, true, 1)); // The Order lighting grid
static_assert(ReducedPass(true, true, true, 1));
static_assert(!ReducedPass(true, true, true, 2));
static_assert(!ReducedPass(false, true, true, 1));
int main(){assert(!RangeBarriers(nullptr,true));std::puts("PASS: Android conservative Vulkan defaults and The Order attachmentless guard");}
