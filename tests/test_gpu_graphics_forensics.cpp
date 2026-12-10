// SPDX-License-Identifier: GPL-2.0-or-later
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include "video_core/renderer_vulkan/vk_graphics_forensics.h"
using namespace Vulkan::GraphicsForensics;
static_assert(Names.size() == static_cast<std::size_t>(Event::Count));
int main(){
    setenv("BB_GPU_FORENSICS","1",1);
    assert(Enabled());
    assert(Note(Event::ImageWrongSize)==1);
    assert(Note(Event::ImageWrongSize)==2);
    assert(Read(Event::ImageWrongSize)==2);
    assert(Read(Event::ImageUnreadable)==0);
    assert(Note(Event::AttachmentlessScaleBlocked)==1);
    Snapshot(1);
    Snapshot(240);
    std::puts("PASS: actionable bounded per-session Vulkan forensic counters");
}
