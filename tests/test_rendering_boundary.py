#!/usr/bin/env python3
"""Exercise the production dynamic-rendering boundary with a command recorder.

The real Scheduler::BeginRendering/EndRendering methods and RenderState types are
compiled unchanged apart from the command-buffer transport type. Vulkan calls
are captured rather than submitted. --source accepts the 0.13 scheduler for a
functional negative control; the Vulkan integration test checks actual hazards.
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile

from test_stencil_plane import function


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--source", type=Path, default=root /
                        "gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp")
    parser.add_argument("--vulkan-headers", type=Path)
    args = parser.parse_args()
    candidates = [args.vulkan_headers, root / "out/android-gpu/prefix/include",
                  root / "out/android-vulkan-sources/Vulkan-Headers/include", Path("/usr/include")]
    headers = next((p for p in candidates if p and (p / "vulkan/vulkan.hpp").is_file()), None)
    if headers is None:
        parser.error("Vulkan headers unavailable; use --vulkan-headers <include directory>")
    source = args.source.read_text()
    header = (root / "gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.h").read_text()
    replacements = {
        "PRODUCTION_TYPES": function(header, "struct RenderAttachment") + ";\n" +
                            function(header, "struct RenderState") + ";",
        "PRODUCTION_BEGIN": function(source, "void Scheduler::BeginRendering(").replace(
            "vk::CommandBuffer", "FakeCommandBuffer"),
        "PRODUCTION_END": function(source, "void Scheduler::EndRendering(").replace(
            "vk::CommandBuffer", "FakeCommandBuffer"),
    }
    harness = r'''
#define VULKAN_HPP_NO_CONSTRUCTORS
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
#include "video_core/renderer_vulkan/rendering_boundary.h"
#define __ANDROID__ 1
using u16=uint16_t; using u32=uint32_t; using u64=uint64_t;
namespace Common { template<size_t N> bool BytesEqual(const void* a,const void* b){return std::memcmp(a,b,N)==0;} }
namespace VideoCore { bool fewer{}; bool FewerBarriers(){return fewer;} }
namespace BbFrame { void NoteRender(u32,u32){} }
namespace BbAndroidPerf {
std::atomic<u64> contiguous_clear_passes, disjoint_render_boundaries;
std::atomic<u64> depth_atlas_area_candidates, depth_atlas_area_passes, depth_atlas_area_reopens;
std::atomic<u64> depth_atlas_pixels_excluded;
std::atomic<u64> color_area_candidates, color_area_passes, color_area_reopens, color_area_pixels_excluded;
std::atomic<u64> gbuffer_inline_clears, gbuffer_boundaries;
}
#define BB_PIPE_CHECK_OBJ(...) ((void)0)
namespace Vulkan {
PRODUCTION_TYPES
struct Event {
    enum Kind {Barrier,Begin,End,Clear} kind;
    vk::MemoryBarrier2 barrier{};
    vk::DependencyFlags flags{};
    std::vector<vk::RenderingAttachmentInfo> colors;
    bool depth{},stencil{};
    vk::RenderingAttachmentInfo db{},sb{};
    vk::Rect2D area{};
    std::vector<vk::ClearAttachment> clears;
};
struct FakeCommandBuffer {
    std::vector<Event>* events{};
    void pipelineBarrier2(const vk::DependencyInfo& info){
        if(info.memoryBarrierCount!=1 || info.imageMemoryBarrierCount || info.bufferMemoryBarrierCount)
            throw std::runtime_error("Expected one attachment memory dependency");
        Event e{Event::Barrier};e.barrier=*info.pMemoryBarriers;e.flags=info.dependencyFlags;
        events->push_back(e);
    }
    void beginRendering(const vk::RenderingInfo& info){
        Event e{Event::Begin};e.colors.assign(info.pColorAttachments,info.pColorAttachments+info.colorAttachmentCount);
        e.depth=bool(info.pDepthAttachment);e.stencil=bool(info.pStencilAttachment);
        if(e.depth)e.db=*info.pDepthAttachment;if(e.stencil)e.sb=*info.pStencilAttachment;
        e.area=info.renderArea;events->push_back(e);
    }
    void endRendering(){events->push_back(Event{Event::End});}
    void clearAttachments(std::span<const vk::ClearAttachment> clears, vk::ClearRect region) {
        CheckLayers(region);
        Event e{Event::Clear};
        e.area = region.rect;
        e.clears.assign(clears.begin(), clears.end());
        events->push_back(std::move(e));
    }
    static void CheckLayers(vk::ClearRect region) {
        if (region.baseArrayLayer || region.layerCount != 1)
            throw std::runtime_error("In-pass MRT clear changed the layer coverage");
    }
};
struct Scheduler {
    bool is_rendering{},recording_threaded{};
    bool is_out_of_band{};
    u64 graphics_binding_epoch{};
    RenderState render_state{};
    struct DepthAreaReopen { vk::ImageView view{}; vk::Rect2D area{}; };
    std::array<DepthAreaReopen, 8> depth_area_reopens{};
    u32 depth_area_reopen_cursor{};
    vk::Rect2D open_depth_area{};
    RenderingAttachmentHistory color_history, depth_stencil_history;
    struct Instance { auto GetDriverID() const { return vk::DriverId::eMesaTurnip; } } instance;
    enum class SampledWork { NoColorPass, ColorPass, MultiColorPass };
    struct QueueTiming {
        struct PassKey { u64 hash; u32 width,height,colors; bool partial; };
        std::optional<u32> BeginSample(Scheduler&, SampledWork, u32) { return std::nullopt; }
        void NamePass(u32, PassKey) {}
        void EndSample(Scheduler&, u32) {}
    }* queue_timing{};
    std::optional<u32> render_timing_slot;
    std::vector<Event> events;
    std::vector<std::function<void(FakeCommandBuffer)>> queue;
    FakeCommandBuffer current_cmdbuf{&events};
    template<class F>void Record(F&& f){if(recording_threaded)queue.emplace_back(std::forward<F>(f));else f(current_cmdbuf);}
    void Drain(){for(auto& f:queue)f(current_cmdbuf);queue.clear();}
    void BeginRendering(const RenderState&, u64 fragment_hash = 0,
                        const vk::Rect2D* draw_scissor = nullptr);
    void EndRendering();
};
PRODUCTION_BEGIN
PRODUCTION_END
}
namespace {
using namespace Vulkan;
unsigned checks{},failures{},scenarios{},helper_cases{};
void Check(bool yes,const char* text){++checks;if(!yes){++failures;if(failures<=16)std::fprintf(stderr,"FAIL: %s\n",text);}}
vk::ImageView View(uintptr_t id){return vk::ImageView{(VkImageView)id};}
struct Case {
    const char* name; bool color,depth,stencil;vk::ImageLayout layout;
    bool depth_readonly{},stencil_readonly{},clear{},null_views{};
};
void VerifyBoundary(const Scheduler& s,const Case& c,bool fewer,size_t start){
    const bool color=c.color&&!c.null_views;
    const bool ds=(c.depth||c.stencil)&&!c.null_views;
    const auto barrier=std::find_if(s.events.begin()+start,s.events.end(),[](const auto& e){return e.kind==Event::Barrier;});
    const auto begin=std::find_if(s.events.begin()+start,s.events.end(),[](const auto& e){return e.kind==Event::Begin;});
    Check(begin!=s.events.end(),"a real rendering instance begins");
    Check((barrier!=s.events.end())==(color||ds),"real attachment use has a boundary dependency, including LOAD");
    if(barrier!=s.events.end()){
        Check(barrier<begin,"the dependency is recorded before beginRendering");
        vk::PipelineStageFlags2 src{},dst{};vk::AccessFlags2 read{},write{};
        if(color){src|=vk::PipelineStageFlagBits2::eColorAttachmentOutput;dst|=vk::PipelineStageFlagBits2::eColorAttachmentOutput;
            read|=vk::AccessFlagBits2::eColorAttachmentRead|vk::AccessFlagBits2::eColorAttachmentWrite;
            write|=vk::AccessFlagBits2::eColorAttachmentWrite;}
        if(ds){src|=vk::PipelineStageFlagBits2::eEarlyFragmentTests|vk::PipelineStageFlagBits2::eLateFragmentTests;
            dst|=vk::PipelineStageFlagBits2::eEarlyFragmentTests|vk::PipelineStageFlagBits2::eLateFragmentTests;
            write|=vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
            read|=vk::AccessFlagBits2::eDepthStencilAttachmentRead;
            const bool writable=!fewer||c.clear||(c.depth&&!c.depth_readonly)||(c.stencil&&!c.stencil_readonly);
            if(writable)read|=vk::AccessFlagBits2::eDepthStencilAttachmentWrite;}
        Check(barrier->barrier.srcStageMask==src&&barrier->barrier.srcAccessMask==write,
              "source scope includes prior color/depth/stencil store operations");
        Check(barrier->barrier.dstStageMask==dst&&barrier->barrier.dstAccessMask==read,
              "destination scope covers actual attachment reads/writes without AllCommands");
        Check(!barrier->flags,"the dependency covers nonlocal attachment memory");
    }
    if(begin!=s.events.end()){
        if(c.depth)Check(begin->db.storeOp==((fewer&&c.depth_readonly&&!c.clear)?vk::AttachmentStoreOp::eNone:vk::AttachmentStoreOp::eStore),
                          "read-only depth, including mixed layouts, avoids a store");
        if(c.stencil)Check(begin->sb.storeOp==((fewer&&c.stencil_readonly&&!c.clear)?vk::AttachmentStoreOp::eNone:vk::AttachmentStoreOp::eStore),
                            "read-only stencil, including mixed layouts, avoids a store");
        if(c.color)Check(begin->colors[1].clearValue.color.uint32[0]==0x55667788,
                          "threaded command retains copied attachment data after the stack returns");
    }
}
void Run(const Case& c,bool threaded,bool fewer){
    ++scenarios;VideoCore::fewer=fewer;Scheduler s;s.recording_threaded=threaded;
    RenderState state{};state.width=64;state.height=32;state.num_layers=1;
    if(c.color){state.num_color_attachments=3;state.color_attachments[1].image_view=c.null_views?vk::ImageView{}:View(1);
        state.color_attachments[1].image_layout=vk::ImageLayout::eColorAttachmentOptimal;
        state.color_attachments[1].is_clear=c.clear;state.color_attachments[1].clear_value[0]=0x55667788;}
    auto& ds=state.depth_stencil_attachment;ds.image_view=c.null_views?vk::ImageView{}:View(2);ds.image_layout=c.layout;
    ds.has_depth=c.depth;ds.has_stencil=c.stencil;ds.depth_clear=c.clear;ds.stencil_clear=c.clear;
    ds.clear_value[0]=std::bit_cast<u32>(0.25f);ds.clear_value[1]=0x33;
    s.BeginRendering(state);if(threaded)Check(s.events.empty(),"threaded recording defers commands");s.Drain();
    VerifyBoundary(s,c,fewer,0);
    auto at=s.events.size();s.BeginRendering(state);s.Drain();Check(s.events.size()==at,"same live pass has no extra barrier or restart");
    s.EndRendering();s.Drain();
    if (s.graphics_binding_epoch) {
        Check(s.graphics_binding_epoch==1,"ending the pass invalidates recorded graphics binds");
        s.EndRendering();
        Check(s.graphics_binding_epoch==1,"ending an idle pass leaves the epoch unchanged");
    }
    at=s.events.size();s.BeginRendering(state);s.Drain();VerifyBoundary(s,c,fewer,at);
    Check(std::count_if(s.events.begin()+at,s.events.end(),[](const auto& e){return e.kind==Event::Begin;})==1,
          "explicit end/reopen creates exactly one new rendering instance");
    at=s.events.size();state.width=48;s.BeginRendering(state);s.Drain();VerifyBoundary(s,c,fewer,at);
    Check(s.events[at].kind==Event::End,"changing render area ends the previous instance before its dependency");
}
void HelperScopes(){
    // These combinations extend beyond the scheduler's current store policy:
    // STORE_OP_NONE still permits draw writes when the layout is writable.
    struct Layout {vk::ImageLayout layout;bool depth_readonly,stencil_readonly;};
    const Layout layouts[]={
        {vk::ImageLayout::eGeneral,false,false},
        {vk::ImageLayout::eAttachmentOptimal,false,false},
        {vk::ImageLayout::eDepthStencilAttachmentOptimal,false,false},
        {vk::ImageLayout::eReadOnlyOptimal,true,true},
        {vk::ImageLayout::eDepthStencilReadOnlyOptimal,true,true},
        {vk::ImageLayout::eDepthReadOnlyStencilAttachmentOptimal,true,false},
        {vk::ImageLayout::eDepthAttachmentStencilReadOnlyOptimal,false,true},
    };
    for(const auto& layout:layouts)for(bool depth:{false,true})
        for(auto store:{vk::AttachmentStoreOp::eNone,vk::AttachmentStoreOp::eStore,vk::AttachmentStoreOp::eDontCare}){
            ++helper_cases;
            const vk::RenderingAttachmentInfo attachment{
                .imageView=View(3),.imageLayout=layout.layout,.loadOp=vk::AttachmentLoadOp::eLoad,.storeOp=store};
            const auto barrier=RenderingBoundaryBarrier({},depth?&attachment:nullptr,depth?nullptr:&attachment);
            const bool readonly=depth?layout.depth_readonly:layout.stencil_readonly;
            const bool writes=!readonly||store!=vk::AttachmentStoreOp::eNone;
            Check(bool(barrier.dstAccessMask&vk::AccessFlagBits2::eDepthStencilAttachmentWrite)==writes,
                  "layout and store operation both determine destination aspect writes");
            Check(bool(barrier.srcStageMask&vk::PipelineStageFlagBits2::eEarlyFragmentTests)&&
                  bool(barrier.srcStageMask&vk::PipelineStageFlagBits2::eLateFragmentTests),
                  "early and late depth/stencil writes precede the next instance");
        }
}
void AttachmentHistoryCases() {
    RenderingAttachmentHistory history;
    const std::array a{vk::Image{(VkImage)1}, vk::Image{(VkImage)2}};
    const std::array b{vk::Image{(VkImage)3}};
    const std::array unknown{vk::Image{}};
    Check(history.NeedsDependency(a), "initial history is conservative");
    history.Record(a, true);
    Check(!history.NeedsDependency(b), "disjoint images need no attachment boundary");
    history.Record(b, false);
    Check(history.NeedsDependency(a), "A -> B -> A retains the unresolved history of A");
    history.Record(a, true);
    Check(!history.NeedsDependency(b), "a full-scope dependency retires the prior history");
    Check(history.NeedsDependency(unknown), "unidentified backings keep the dependency");
    history.Record(unknown, true);
    Check(history.NeedsDependency(b), "unknown earlier targets affect the next pass too");
    history.Record(b, true);
    Check(!history.NeedsDependency(a), "the unknown flag is retired by synchronization");
    history.RecordExternal();
    Check(history.NeedsDependency(a), "external rendering cannot be treated as disjoint");
    Check(!history.NeedsDependency({}), "absent attachments add no dependency");
}
void ClearContinuationCases() {
    RenderState cleared{};
    cleared.width = 1280;
    cleared.height = 720;
    cleared.num_layers = 1;
    cleared.num_color_attachments = 1;
    auto& color = cleared.color_attachments[0];
    color.image_view = View(1);
    color.is_clear = 1;
    color.clear_value[0] = 0x1234;
    auto& ds = cleared.depth_stencil_attachment;
    ds.image_view = View(2);
    ds.has_depth = true;
    ds.has_stencil = true;
    ds.depth_clear = true;
    ds.stencil_clear = true;
    ds.clear_value = {0x3f800000, 7, 0, 0};
    auto load = cleared;
    load.color_attachments[0].is_clear = 0;
    load.color_attachments[0].clear_value = {};
    load.depth_stencil_attachment.depth_clear = false;
    load.depth_stencil_attachment.stencil_clear = false;
    load.depth_stencil_attachment.clear_value = {};
    Check(cleared.CanContinueAfterClear(load), "one clear is followed by loads in the open pass");
    Check(!load.CanContinueAfterClear(cleared), "the next requested clear still happens");
    load.depth_stencil_attachment.image_view = View(5);
    Check(!cleared.CanContinueAfterClear(load), "another depth view needs a new pass");
    load.depth_stencil_attachment.image_view = ds.image_view;
    ++load.height;
    Check(!cleared.CanContinueAfterClear(load), "another render extent needs a new pass");
}
void AttachmentSlotCases() {
    RenderState state{};
    state.num_color_attachments = 3;
    state.color_attachments[0].image_view = View(1);
    state.color_attachments[2].image_view = View(2);
    state.depth_stencil_attachment.image_view = View(3);
    Check(state.MatchesAttachmentSlots(3, 0b101, true), "matching attachment slots keep the pass");
    Check(!state.MatchesAttachmentSlots(3, 0b111, true), "enabling a color slot changes the pass");
    Check(!state.MatchesAttachmentSlots(3, 0b001, true), "disabling a color slot changes the pass");
    Check(!state.MatchesAttachmentSlots(2, 0b101, true), "another slot count changes the pass");
    Check(!state.MatchesAttachmentSlots(3, 0b101, false), "detaching depth/stencil changes the pass");
    Check(RenderState{}.MatchesAttachmentSlots(0, 0, false), "attachmentless draws can continue");
}
void GbufferCases() {
    Scheduler scheduler;
    RenderState state{};
    state.width = 768;
    state.height = 512;
    state.num_layers = 1;
    state.num_color_attachments = 3;
    state.depth_stencil_attachment.has_depth = true;
    state.depth_stencil_attachment.image_view = View(8);
    state.depth_stencil_attachment.image_layout = vk::ImageLayout::eDepthAttachmentOptimal;
    for (u32 i = 0; i < 3; ++i) {
        state.color_attachments[i].image_view = View(1+i);
        state.color_attachments[i].image_layout = vk::ImageLayout::eColorAttachmentOptimal;
    }
    const vk::Rect2D clipped{{0, 0}, {768, 448}};
    const vk::Rect2D full{{0, 0}, {768, 512}};
    scheduler.BeginRendering(state, 0, &clipped);
    Check(scheduler.events.back().area == clipped, "G-buffer only loads and stores the scissor region");
    Check(scheduler.events.back().colors.size() == 3, "all three original attachments stay bound");
    scheduler.BeginRendering(state, 0, &full);
    Check(scheduler.events.back().area == full, "larger G-buffer scissor falls back");
    scheduler.EndRendering();
    scheduler.BeginRendering(state, 0, &clipped);
    Check(scheduler.events.back().area == full, "known crossing is suppressed on a later pass");
    scheduler.EndRendering();
    state.color_attachments[0].image_view = View(19);
    state.color_attachments[0].is_clear = 1;
    scheduler.BeginRendering(state, 0, &clipped);
    Check(scheduler.events.back().area == full, "color clear covers the entire G-buffer");
    scheduler.EndRendering();
    state.color_attachments[0].is_clear = 0;
    state.depth_stencil_attachment = {};
    scheduler.BeginRendering(state, 0, &clipped);
    Check(scheduler.events.back().area == clipped, "color-only MRT loads and stores the scissor region");
    Check(scheduler.events.back().colors.size() == 3, "color-only MRT retains all three attachments");
    scheduler.EndRendering();
    state.color_attachments[2] = {};
    scheduler.BeginRendering(state, 0, &clipped);
    Check(scheduler.events.back().area == full, "an inactive MRT slot keeps the full render area");
}
void GbufferClearWorkload() {
    constexpr u32 draws = 64;
    for (bool threaded : {false, true}) {
        Scheduler scheduler;
        scheduler.recording_threaded = threaded;
        RenderState state{};
        state.width = 640;
        state.height = 360;
        state.num_layers = 1;
        state.num_color_attachments = 3;
        for (u32 i = 0; i < 3; ++i) {
            state.color_attachments[i].image_view = View(i+1);
            state.color_attachments[i].image = vk::Image{(VkImage)(uintptr_t)(i+1)};
            state.color_attachments[i].image_layout = vk::ImageLayout::eColorAttachmentOptimal;
        }
        state.depth_stencil_attachment.image_view = View(8);
        state.depth_stencil_attachment.image = vk::Image{(VkImage)8};
        state.depth_stencil_attachment.image_layout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
        state.depth_stencil_attachment.has_depth = true;
        state.depth_stencil_attachment.has_stencil = true;
        const vk::Rect2D full{{0, 0}, {640, 360}};
        const vk::Rect2D narrow{{0, 0}, {640, 328}};
        const vk::Rect2D aligned{{0, 0}, {640, 336}};
        Check(RestrictedRenderArea(full.extent, narrow, false) == aligned,
              "a partial 640x360 G-buffer keeps 16-pixel row alignment");
        scheduler.BeginRendering(state, 0, &full);
        for (u32 i = 1; i < draws; ++i) {
            auto next = state;
            next.color_attachments[1].is_clear = 1;
            next.color_attachments[1].clear_value[0] = i;
            next.depth_stencil_attachment.depth_clear = true;
            next.depth_stencil_attachment.clear_value[0] = std::bit_cast<u32>(0.3f);
            next.depth_stencil_attachment.stencil_clear = true;
            next.depth_stencil_attachment.clear_value[1] = i;
            scheduler.BeginRendering(next, 0, &full);
            scheduler.BeginRendering(state, 0, &full);
        }
        scheduler.EndRendering();
        scheduler.Drain();
        const auto count = [&](auto type) {
            return std::ranges::count(scheduler.events, type, &Event::kind);
        };
        Check(count(Event::Begin) == 1 && count(Event::End) == 1 && count(Event::Barrier) == 1,
              "clears over identical attachments keep one rendering instance and dependency");
        Check(count(Event::Clear) == draws - 1, "every explicit clear is recorded in order");
        u32 clear_index = 0;
        for (const auto& event : scheduler.events) {
            if (event.kind != Event::Clear) {
                continue;
            }
            ++clear_index;
            Check(event.area == full && event.clears.size() == 2,
                  "in-pass clears cover the full framebuffer and both targets");
            Check(event.clears[0].aspectMask == vk::ImageAspectFlagBits::eColor &&
                  event.clears[0].colorAttachment == 1 &&
                  event.clears[0].clearValue.color.uint32[0] == clear_index,
                  "one color attachment keeps its exact original clear value");
            Check(event.clears[1].aspectMask == (vk::ImageAspectFlagBits::eDepth |
                  vk::ImageAspectFlagBits::eStencil) &&
                  event.clears[1].clearValue.depthStencil.depth == 0.3f &&
                  event.clears[1].clearValue.depthStencil.stencil == clear_index,
                  "the clear preserves depth and stencil values and aspects");
        }
        std::printf("Three-target clear workload (%s): %u to %td rendering instances, %td in-pass clears\n",
                    threaded ? "threaded" : "direct", draws, count(Event::Begin), count(Event::Clear));

        const auto old_clears = count(Event::Clear);
        scheduler.BeginRendering(state, 0, &narrow);
        auto clear = state;
        clear.color_attachments[0].is_clear = 1;
        scheduler.BeginRendering(clear, 0, &narrow);
        scheduler.Drain();
        Check(count(Event::Clear) == old_clears && scheduler.events.back().area == full,
              "a partial area reopens before any full-extent clear");
        scheduler.BeginRendering(state, 0, &full);
        clear.color_attachments[0].image_view = View(19);
        scheduler.BeginRendering(clear, 0, &full);
        scheduler.Drain();
        Check(count(Event::Clear) == old_clears && scheduler.events.back().kind == Event::Begin,
              "a change of color view reopens instead of clearing the previous image");
    }
}
void DepthAtlasCases() {
    Scheduler scheduler;
    RenderState state{};
    state.width = 2048;
    state.height = 4096;
    state.num_layers = 1;
    state.depth_stencil_attachment.has_depth = true;
    state.depth_stencil_attachment.image = vk::Image{(VkImage)1};
    state.depth_stencil_attachment.image_view = View(1);
    state.depth_stencil_attachment.image_layout = vk::ImageLayout::eDepthAttachmentOptimal;
    const vk::Rect2D first{{1027, 2053}, {996, 2016}};
    const vk::Rect2D region{{1024, 2048}, {1024, 2048}};
    const vk::Rect2D full{{0, 0}, {2048, 4096}};
    const vk::Rect2D contained{{1050, 2100}, {880, 1900}};
    const vk::Rect2D elsewhere{{0, 0}, {1024, 1024}};
    const vk::Rect2D negative{{-1, 0}, {9, 9}};
    const vk::Rect2D empty{{0, 0}, {0, 8}};
    Check(DepthAtlasRenderArea(full.extent, negative) == full, "negative scissor uses full atlas");
    Check(DepthAtlasRenderArea(full.extent, empty) == full, "empty scissor uses full atlas");
    Check(DepthAtlasRenderArea(full.extent, full) == full, "full coverage uses full atlas");
    auto cleared = state;
    cleared.depth_stencil_attachment.depth_clear = true;
    scheduler.BeginRendering(cleared, 0, &first);
    Check(scheduler.events.back().area == full, "depth load-op clears still cover the whole atlas");
    scheduler.EndRendering();
    scheduler.BeginRendering(state, 0, &first);
    Check(scheduler.events.back().area == region, "depth LOAD uses the aligned scissor area");
    Check(scheduler.events.back().db.loadOp == vk::AttachmentLoadOp::eLoad &&
          scheduler.events.back().db.storeOp == vk::AttachmentStoreOp::eStore,
          "existing pixels are loaded and stored within the restricted area");
    const size_t before = scheduler.events.size();
    scheduler.BeginRendering(state, 0, &contained);
    Check(scheduler.events.size() == before, "contained draws stay in one Vulkan render pass");
    scheduler.BeginRendering(state, 0, &elsewhere);
    Check(scheduler.events.size() == before + 3 && scheduler.events.back().area == full,
          "draw outside the region reopens the full atlas with an attachment barrier");
    scheduler.EndRendering();
    scheduler.BeginRendering(state, 0, &first);
    Check(scheduler.events.back().area == full, "known crossing does not split subsequent passes");
    scheduler.EndRendering();
    scheduler.BeginRendering(state, 0, &elsewhere);
    Check(scheduler.events.back().area == elsewhere, "a different atlas region can still be restricted");
    scheduler.BeginRendering(state);
    Check(scheduler.events.back().area == full, "draws without proven bounds use the whole atlas");
    Check(BbAndroidPerf::depth_atlas_area_passes == 2 &&
          BbAndroidPerf::depth_atlas_area_reopens == 2,
          "diagnostic distinguishes clipped passes from corrective reopens");
}
}
int main(int argc, char**) {
    if (argc > 1) {
        GbufferClearWorkload();
        return failures ? 1 : 0;
    }
    const Case cases[]={
        {"color LOAD",true,false,false,vk::ImageLayout::eUndefined},
        {"color CLEAR",true,false,false,vk::ImageLayout::eUndefined,false,false,true},
        {"depth LOAD",false,true,false,vk::ImageLayout::eDepthAttachmentOptimal},
        {"depth CLEAR",false,true,false,vk::ImageLayout::eDepthAttachmentOptimal,false,false,true},
        {"stencil LOAD",false,false,true,vk::ImageLayout::eStencilAttachmentOptimal},
        {"stencil CLEAR",false,false,true,vk::ImageLayout::eStencilAttachmentOptimal,false,false,true},
        {"DS LOAD",false,true,true,vk::ImageLayout::eDepthStencilAttachmentOptimal},
        {"DS CLEAR",false,true,true,vk::ImageLayout::eDepthStencilAttachmentOptimal,false,false,true},
        {"all attachments LOAD",true,true,true,vk::ImageLayout::eDepthStencilAttachmentOptimal},
        {"depth read only",false,true,false,vk::ImageLayout::eDepthReadOnlyOptimal,true},
        {"stencil read only",false,false,true,vk::ImageLayout::eStencilReadOnlyOptimal,false,true},
        {"DS read only",false,true,true,vk::ImageLayout::eDepthStencilReadOnlyOptimal,true,true},
        {"depth read-only/stencil write",false,true,true,vk::ImageLayout::eDepthReadOnlyStencilAttachmentOptimal,true,false},
        {"depth write/stencil read-only",false,true,true,vk::ImageLayout::eDepthAttachmentStencilReadOnlyOptimal,false,true},
        {"null attachments",true,true,true,vk::ImageLayout::eDepthStencilAttachmentOptimal,false,false,false,true},
        {"no attachments",false,false,false,vk::ImageLayout::eUndefined},
    };
    for(const auto& c:cases)for(bool threaded:{false,true})for(bool fewer:{false,true})Run(c,threaded,fewer);
    HelperScopes();
    AttachmentHistoryCases();
    ClearContinuationCases();
    AttachmentSlotCases();
    DepthAtlasCases();
    GbufferCases();
    std::printf("Rendering boundaries: %u scheduler scenarios, %u helper cases, %u/%u checks passed\n",
                scenarios,helper_cases,checks-failures,checks);
    return failures?1:0;
}
'''
    for key, value in replacements.items():
        harness = harness.replace(key, value)
    with tempfile.TemporaryDirectory(prefix="driveclub-rendering-boundary-") as tmp:
        tmp = Path(tmp)
        source_file = tmp / "test.cpp"
        source_file.write_text(harness)
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-Wno-missing-field-initializers", "-Wno-misleading-indentation",
                        "-I", str(root / "gpu/shadps4"), "-I", str(headers),
                        str(source_file), "-o", str(tmp / "test")], check=True)
        subprocess.run([str(tmp / "test")], check=True,
                       env={**os.environ, "BB_ANDROID_ATTACHMENT_BOUNDARIES": "0",
                            "BB_ANDROID_DEPTH_ATLAS_AREA": "1"})
        if args.source.resolve() == (root / "gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp").resolve():
            subprocess.run([str(tmp / "test"), "--gbuffer-clears"], check=True,
                           env={**os.environ, "BB_ANDROID_ATTACHMENT_BOUNDARIES": "1",
                                "BB_ANDROID_GBUFFER_AREA": "1"})


if __name__ == "__main__":
    main()
