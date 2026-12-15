#!/usr/bin/env python3
"""Run production stencil lookup and invalidation against controlled cache state.

The production functions and ImageInfo::StencilPlane are compiled unchanged.
Slot/page registries and the Vulkan transfer sink are fakes: the tests verify
which current image/aspect/range gets selected and when a CPU/GPU write makes
that selection invalid. Byte conversion is covered by test_stencil_plane.py.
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
                        "gpu/shadps4/video_core/texture_cache/texture_cache.cpp")
    parser.add_argument("--swap-source", type=Path, help="Alternative production SwapDepthForm for negative controls")
    parser.add_argument("--associate-source", type=Path, help="Alternative production AssociateStencil for negative controls")
    parser.add_argument("--header-source", type=Path, help="Alternative UpdateImage implementation for negative controls")
    parser.add_argument("--runtime-source", type=Path, default=root /
                        "gpu/shadps4/video_core/renderer_vulkan/vk_runtime.cpp")
    parser.add_argument("--vulkan-headers", type=Path)
    args = parser.parse_args()
    candidates = [args.vulkan_headers, root / "out/android-gpu/prefix/include",
                  root / "out/android-vulkan-sources/Vulkan-Headers/include", Path("/usr/include")]
    headers = next((p for p in candidates if p and (p / "vulkan/vulkan.hpp").is_file()), None)
    if headers is None:
        parser.error("Vulkan headers unavailable; pass --vulkan-headers <include directory>")
    source = args.source.read_text()
    image_header = (root / "gpu/shadps4/video_core/texture_cache/image.h").read_text()
    cache_header = (root / "gpu/shadps4/video_core/texture_cache/texture_cache.h").read_text()
    image_source = (root / "gpu/shadps4/video_core/texture_cache/image_info.cpp").read_text()
    runtime_source = args.runtime_source.read_text()
    signatures = [
        "void TextureCache::MarkAsMaybeDirty(", "void TextureCache::InvalidateMemory(",
        "void TextureCache::InvalidateMemoryFromGPU(", "void TextureCache::MarkStencilDirty(",
        "bool TextureCache::ReadStencilMemory(", "void TextureCache::AssociateStencil(",
        "void TextureCache::RefreshStencil(", "bool TextureCache::MaterializeStencil(",
        "void TextureCache::CopyStencilToBuffer(", "void TextureCache::SwapDepthForm(",
        "void TextureCache::PreserveStencilForRetirement(", "void TextureCache::FreeDepthTwin("]
    functions = []
    for signature in signatures:
        selected = source
        if args.swap_source and "::SwapDepthForm(" in signature:
            selected = args.swap_source.read_text()
        if args.associate_source and "::AssociateStencil(" in signature:
            selected = args.associate_source.read_text()
        functions.append(function(selected, signature))
    functions = "\n".join(functions)
    replacements = {
        "PRODUCTION_FLAGS": function(image_header, "enum ImageFlagBits") + ";",
        "PRODUCTION_SAFE": function(image_header, "bool SafeToDownload() const"),
        "PRODUCTION_ASSOCIATED": function(cache_header, "ImageId GetAssociatedDepth("),
        "PRODUCTION_UPDATE": function(args.header_source.read_text() if args.header_source else cache_header,
                                      "void UpdateImage("),
        "PRODUCTION_PLANE": function(image_source, "ImageInfo ImageInfo::StencilPlane() const"),
        "PRODUCTION_SAME_FORM": function(source, "bool SameDepthForm("),
        "PRODUCTION_COPY_SIZE": function(
            runtime_source,
            "static u64 BufferImageCopySize("
            if "static u64 BufferImageCopySize(" in runtime_source
            else "static u32 BufferImageCopySize("),
        "PRODUCTION_UPLOAD": function(runtime_source, "void Runtime::UploadImage(").replace(
            "Runtime::UploadImage(", "Runtime::UploadImagePolicy("),
        "PRODUCTION_FUNCTIONS": functions,
    }
    harness = r'''
#include "bbport_android_perf.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <vector>
#include "common/enum.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/image_alias_policy.h"
#include "video_core/renderer_vulkan/vk_buffer_copy_policy.h"
#include <vulkan/vulkan_format_traits.hpp>
#define Render_Vulkan 0
template<class... T>void IgnoreLog(const T&...){}
#define LOG_WARNING(...) IgnoreLog(__VA_ARGS__)
#define BB_DIAGNOSTICS 0
namespace BbStats {std::array<std::atomic<u64>,4> image_creates{};}
namespace BbToggle {enum {UpdateImageFastPath};bool Disabled(int){return false;}}
namespace BbCmaskMetadata {template<class... T>void Erase(T&&...) {}}
namespace Vulkan::LiverpoolToVK {
bool IsFormatStencilCompatible(vk::Format f){return f==vk::Format::eS8Uint||f==vk::Format::eR8Uint;}
}
namespace VideoCore {
PRODUCTION_FLAGS
DECLARE_ENUM_FLAG_OPERATORS(ImageFlagBits)
PRODUCTION_PLANE
PRODUCTION_SAME_FORM
std::mutex metadata_mutex;
struct Traits { static constexpr u32 PageBits=12; };
struct PageManager {
    static VAddr GetPageAddr(VAddr a) {return a & ~VAddr(4095);}
    static VAddr GetNextPageAddr(VAddr a) {return (a & ~VAddr(4095))+4096;}
};
u64 HashGuestMemory(VAddr, u64) {return 1;}
struct Buffer {
    u64 size_bytes=4*1024*1024; mutable std::vector<u8> pixels=std::vector<u8>(size_bytes,0x11);
    vk::Buffer Handle()const{return {};}
};
struct Image {
    ImageInfo info{};
    ImageFlagBits flags=ImageFlagBits::Registered;
    vk::ImageAspectFlags aspect_mask=vk::ImageAspectFlagBits::eDepth|vk::ImageAspectFlagBits::eStencil;
    u64 image_uid=0, depth_uid=0, hash=0;
    ImageId depth_id{};
    ImageId registered_parent_id{};
    struct BackingImage {bool stencil_valid=false;u8 depth_pixel=0x66;std::vector<u8> pixels;};
    std::vector<std::shared_ptr<BackingImage>> backing_images{std::make_shared<BackingImage>()};
    BackingImage* backing=backing_images[0].get();
    u32 supported_samples=1,usage_flags=0,format_features=0;
    std::array<u64,16> mip_hashes{};
    struct {bool is_bound=false;} binding;
    unsigned touched=0;
    VAddr track_addr=0,track_addr_end=0,guest_begin=1,guest_end=2;
    u64 lru_touched_tick=0;
    vk::Image GetImage()const{return {};}
    PRODUCTION_SAFE
    bool Overlaps(VAddr a,size_t n) const {return a<info.guest_address+info.guest_size && info.guest_address<a+n;}
    void DisassociateDepth(){depth_id={};depth_uid=0;}
    void AssociateDepth(ImageId id,u64 uid){depth_id=id;depth_uid=uid;}
};
struct Slots {
    std::map<ImageId,Image> data;
    bool is_allocated(ImageId id)const{return data.contains(id);}
    Image& operator[](ImageId id){return data.at(id);}
    auto begin(){return std::views::values(data).begin();}
    auto end(){return std::views::values(data).end();}
    template<class R>ImageId insert(int,R&,int,const ImageInfo& info){
        ImageId id{100};while(data.contains(id))++id.index;
        Image image;image.info=info;image.flags=ImageFlagBits::Dirty;image.image_uid=1000+id.index;
        image.aspect_mask=info.props.has_stencil?
            vk::ImageAspectFlagBits::eDepth|vk::ImageAspectFlagBits::eStencil:vk::ImageAspectFlagBits::eColor;
        image.backing->pixels.assign(info.size.width*info.size.height*info.resources.layers,0);
        data.emplace(id,std::move(image));return id;
    }
};
struct Pages {
    std::map<u64,std::vector<ImageId>> data;
    const std::vector<ImageId>* find(u64 p)const{
        auto i=data.find(p);return i==data.end()?nullptr:&i->second;
    }
};
struct Scheduler {
    void EndRendering(){}
    template<class F>void Record(F){}
    auto RecordData(std::span<const vk::BufferImageCopy> copies){return copies;}
};
struct TransferMark {
    template<class R>TransferMark(R&,const char*,Image&){}
    ~TransferMark(){}
};
PRODUCTION_COPY_SIZE
struct Runtime {
    Scheduler scheduler;
    unsigned drains=0,uploads=0;void BeforeImageAccess(){++drains;}
    void SetBackingSamples(Image*,u32,bool){}
    bool Transit(Image*,vk::ImageLayout,vk::PipelineStageFlags2,vk::AccessFlags2){return false;}
    bool IsBufferAccessed(const Buffer*,u64,u32){return false;}
    void AccessBuffer(const Buffer*,u64,u32,vk::PipelineStageFlags2,vk::AccessFlags2){}
    void FlushBarriers(bool = true){}
    void UploadImagePolicy(Image*,const Buffer*,std::span<const vk::BufferImageCopy>);
    void UploadImage(Image* image,const Buffer* source,std::span<const vk::BufferImageCopy> copies){
        ++uploads;assert(copies.size()==1);const auto& c=copies[0];
        assert(c.imageSubresource.aspectMask==vk::ImageAspectFlagBits::eStencil);
        auto& pixels=image->backing->pixels;
        pixels.resize(image->info.size.width*image->info.size.height*image->info.resources.layers);
        for(u32 layer=0;layer<c.imageSubresource.layerCount;++layer)
            for(u32 y=0;y<c.imageExtent.height;++y)for(u32 x=0;x<c.imageExtent.width;++x)
                pixels.at((layer*image->info.size.height+y)*image->info.size.width+x)=
                    source->pixels.at(c.bufferOffset+(layer*c.bufferImageHeight+y)*c.bufferRowLength+x);
        UploadImagePolicy(image,source,copies);
    }
    bool CopyColorAndDepth(Image* src,Image* dst){
        // Real depth<->R32 conversions copy only depth. A retained D32S8 twin
        // keeps its own stencil plane; a freshly allocated one is uninitialized.
        dst->backing->depth_pixel=src->backing->depth_pixel;
        dst->flags|=src->flags&ImageFlagBits::GpuModified;dst->flags&=~ImageFlagBits::Dirty;return true;
    }
};
PRODUCTION_UPLOAD
struct BufferCache {
    Buffer arena,ram;bool gpu_written=false;
    std::pair<const Buffer*,u64> ObtainBuffer(VAddr,u32,bool written){gpu_written|=written;return {&arena,0};}
    std::pair<const Buffer*,u64> ObtainBufferForImage(VAddr,u32){return {gpu_written?&arena:&ram,0};}
};
struct Tiler {
    unsigned calls=0;u64 source_uid=0,offset=0;
    ImageInfo plane{};vk::BufferImageCopy region{};
    void TileImage(Image& source,std::span<vk::BufferImageCopy> copies,const Buffer* target,u64 at,const ImageInfo* layout){
        assert(copies.size()==1 && layout);++calls;source_uid=source.image_uid;offset=at;
        plane=*layout;region=copies[0];
        for(u32 layer=0;layer<region.imageSubresource.layerCount;++layer)
            for(u32 y=0;y<region.imageExtent.height;++y)for(u32 x=0;x<region.imageExtent.width;++x)
                const_cast<Buffer*>(target)->pixels.at(at+(layer*region.bufferImageHeight+y)*region.bufferRowLength+x)=
                    source.backing->pixels.at((layer*source.info.size.height+y)*source.info.size.width+x);
    }
    std::pair<const Buffer*,u64> DetileImage(const Buffer* buffer,u64 offset,const ImageInfo&){return {buffer,offset};}
};
struct TextureCache {
    std::mutex mutex;
    Slots slot_images;
    Pages page_table;
    Runtime runtime;
    Tiler tile_manager;
    Scheduler scheduler;BufferCache buffer_cache;
    std::map<u32,ImageId> depth_twins;
    int instance=0,slot_image_views=0,surface_metas=0;
    u64 registry_generation=0,membership_generation=0;
    u64 gc_tick=1;
    unsigned untracked=0,refresh_calls=0;
    PRODUCTION_ASSOCIATED
    template<class F>void ForEachImageInRegion(VAddr a,size_t n,F callback){
        for(auto& [id,image]:slot_images.data)if(image.Overlaps(a,n))callback(id,image);
    }
    void TouchImage(Image& image){++image.touched;}
    void TrackImage(ImageId){}
    void RegisterImage(ImageId id){slot_images[id].flags|=ImageFlagBits::Registered;}
    void DeleteImage(ImageId id){slot_images.data.erase(id);}
    PRODUCTION_UPDATE
    void RefreshImage(Image& image){
        ++refresh_calls;
        if(True(image.flags&ImageFlagBits::Dirty)){
            // Simulate the destructive depth upload the real generic path
            // would perform from obsolete guest RAM while color owns depth.
            image.backing->depth_pixel=0x11;image.flags&=~ImageFlagBits::Dirty;
        }
    }
    void UntrackImage(ImageId){++untracked;}
    void UntrackImageHead(ImageId){++untracked;}
    void UntrackImageTail(ImageId){++untracked;}
    void MarkAsMaybeDirty(ImageId,Image&);
    void InvalidateMemory(VAddr,size_t);
    void InvalidateMemoryFromGPU(VAddr,size_t,const Image* = nullptr);
    void MarkStencilDirty(Image&);
    bool ReadStencilMemory(VAddr,u32,const Buffer*,u64);
    void AssociateStencil(ImageId,const ImageInfo&);
    void RefreshStencil(Image&);
    bool MaterializeStencil(Image&);
    void CopyStencilToBuffer(Image&,const ImageInfo&,const Buffer*,u64);
    void SwapDepthForm(ImageId,const ImageInfo&);
    void PreserveStencilForRetirement(ImageId);
    void FreeDepthTwin(ImageId,bool=true);
};
PRODUCTION_FUNCTIONS
}
namespace Test {
using namespace VideoCore;
constexpr VAddr address=0x4001e50000ull;
constexpr u32 bytes=0xf0000;
unsigned cases=0,failures=0;
void Check(bool b,const char* why){++cases;if(!b){++failures;std::fprintf(stderr,"FAIL: %s\n",why);}}
void AddPair(TextureCache& cache,ImageId depth_id,ImageId stencil_id,u64 uid,u32 plane_bytes=bytes){
    Image depth{};
    depth.flags=ImageFlagBits::GpuModified|ImageFlagBits::Registered;
    depth.image_uid=uid;
    depth.info.guest_address=0x5000000000ull+u64(depth_id.index)*0x1000000;
    depth.info.guest_size=plane_bytes*4;
    depth.info.size={1280,720,1};depth.info.pitch=1280;
    depth.info.props.has_stencil=true;depth.info.props.is_depth=true;
    depth.info.pixel_format=vk::Format::eD32SfloatS8Uint;
    depth.info.num_bits=32;depth.info.num_samples=1;
    depth.info.stencil_addr=address;depth.info.stencil_size=plane_bytes;
    depth.info.stencil_mip={plane_bytes,1280,768,0};
    depth.info.resources={1,1};
    depth.backing->stencil_valid=true;
    depth.backing->pixels.assign(1280*720,0x77);
    Image stencil{};stencil.info=depth.info.StencilPlane();
    stencil.info.pixel_format=vk::Format::eUndefined;
    stencil.depth_id=depth_id;stencil.depth_uid=uid;
    cache.slot_images.data.emplace(depth_id,depth);cache.slot_images.data.emplace(stencil_id,stencil);
    cache.page_table.data[address>>Traits::PageBits].push_back(stencil_id);
}
template<class F>void Reject(F change,const char* why){
    TextureCache cache;AddPair(cache,1,2,10);Buffer buffer;
    change(cache,buffer);
    Check(!cache.ReadStencilMemory(address,bytes,&buffer,0)&&cache.tile_manager.calls==0,why);
}
void Selection(){
    {TextureCache cache;AddPair(cache,0,1,10);Buffer b;
     Check(cache.ReadStencilMemory(address,bytes,&b,0),"slot zero is a valid stencil owner");}
    {TextureCache cache;AddPair(cache,1,2,10);Buffer b;
     Check(cache.ReadStencilMemory(address,bytes,&b,64),"current full stencil plane is readable");
     const auto& t=cache.tile_manager;
     Check(t.calls==1&&t.source_uid==10&&t.offset==64&&t.plane.guest_size==bytes&&
           t.region.imageSubresource.aspectMask==vk::ImageAspectFlagBits::eStencil&&
           t.region.bufferRowLength==1280&&t.region.bufferImageHeight==768&&
           t.region.imageExtent.width==1280&&t.region.imageExtent.height==720,
           "readback selects the linked image stencil aspect and padded layout");}
    for(const auto dirty:{ImageFlagBits::CpuDirty,ImageFlagBits::GpuDirty,ImageFlagBits::MaybeCpuDirty})
        Reject([&](auto& c,auto&){c.slot_images[2].flags|=dirty;},"dirty stencil never overwrites newer guest/buffer data");
    Reject([](auto& c,auto&){c.slot_images[1].flags|=ImageFlagBits::StencilDirty;},"pending stencil upload cannot be read as current GPU pixels");
    Reject([](auto& c,auto&){c.slot_images[1].backing->stencil_valid=false;},"uninitialized host stencil is not a readback source");
    {TextureCache c;AddPair(c,1,2,10);Buffer b;c.slot_images[1].flags|=ImageFlagBits::GpuDirty;
     Check(c.ReadStencilMemory(address,bytes,&b,0),"depth-only buffer writes do not invalidate the independent stencil plane");}
    Reject([](auto& c,auto&){c.slot_images[1].image_uid++;},"reused slot with another UID is rejected");
    Reject([](auto& c,auto&){c.slot_images[1].flags&=~ImageFlagBits::Registered;},"unregistered owner is rejected");
    Reject([](auto& c,auto&){c.slot_images[1].info.props.has_stencil=false;},"depth-only owner is rejected");
    Reject([](auto& c,auto&){c.slot_images[1].aspect_mask=vk::ImageAspectFlagBits::eDepth;},"absent Vulkan stencil aspect is rejected");
    Reject([](auto& c,auto&){c.slot_images[1].info.num_samples=2;},"multisample image is not copied with single-sample buffer commands");
    Reject([](auto& c,auto&){c.slot_images[1].info.stencil_addr+=4096;},"owner moved to another stencil allocation");
    Reject([](auto& c,auto&){c.slot_images[2].info.guest_size-=4096;},"old placeholder geometry is rejected");
    Reject([](auto& c,auto&){c.slot_images[2].info.mips_layout[0].pitch=1024;},"different stencil pitch is rejected");
    Reject([](auto&,auto& b){b.size_bytes=bytes-1;},"destination must contain every stencil byte");
    {TextureCache c;AddPair(c,1,2,10);Buffer b;
     Check(!c.ReadStencilMemory(address,bytes+4096,&b,0),"larger descriptor cannot silently choose a smaller old alias");
     Check(!c.ReadStencilMemory(address,bytes-4096,&b,0),"partial descriptor cannot trigger an unbounded full-plane write");
     Check(!c.ReadStencilMemory(address,bytes,&b,b.size_bytes+1),"offset overflow is rejected before subtraction");
     Check(!c.ReadStencilMemory(address,bytes,&b,b.size_bytes-bytes+1),"last-byte overflow is rejected");}
    {TextureCache c;AddPair(c,1,2,10,0x40000);AddPair(c,3,4,20);Buffer b;
     Check(c.ReadStencilMemory(address,bytes,&b,0)&&c.tile_manager.source_uid==20,
           "smaller old alias preceding exact live plane is skipped");}
    {TextureCache c;AddPair(c,1,2,10);AddPair(c,3,4,20);Buffer b;
     Check(!c.ReadStencilMemory(address,bytes,&b,0)&&c.tile_manager.calls==0,
           "two distinct readable owners are ambiguous, never first-match");}
}
void Writes(){
    {TextureCache c;AddPair(c,1,2,10);AddPair(c,3,4,20);
     auto& src=c.slot_images[1];auto& alias=c.slot_images[3];
     alias.info.guest_address=src.info.guest_address;
     const auto at=src.info.guest_address+src.info.guest_size*3/4;
     c.InvalidateMemoryFromGPU(at,src.info.guest_size,&src);
     Check(src.SafeToDownload(),"overlap resolve keeps the source depth");
     Check(True(alias.flags&ImageFlagBits::GpuDirty),"other aliases are still invalidated");
     c.InvalidateMemoryFromGPU(at,1);
     Check(True(src.flags&ImageFlagBits::GpuDirty),"a later ordinary write invalidates depth");}

    for(bool gpu:{false,true})for(u32 at:{0u,1u,4095u,bytes/2,bytes-1}){
        TextureCache c;AddPair(c,1,2,10);Buffer b;
        if(gpu)c.InvalidateMemoryFromGPU(address+at,1);else c.InvalidateMemory(address+at,1);
        Check(True(c.slot_images[1].flags&ImageFlagBits::StencilDirty)&&
              True(c.slot_images[2].flags&ImageFlagBits::Dirty),"interior CPU/GPU writes dirty the linked stencil owner");
        Check(!c.ReadStencilMemory(address,bytes,&b,0),"readback cannot reverse a newer partial guest write");
    }
    for(bool gpu:{false,true}){
        TextureCache c;AddPair(c,1,2,10);
        if(gpu)c.InvalidateMemoryFromGPU(address+bytes,4096);else c.InvalidateMemory(address+bytes,4096);
        Check(False(c.slot_images[1].flags&ImageFlagBits::StencilDirty),"adjacent allocation write does not dirty stencil");
    }
    {TextureCache c;AddPair(c,1,2,10);c.MarkAsMaybeDirty(2,c.slot_images[2]);
     Check(True(c.slot_images[1].flags&ImageFlagBits::StencilDirty),"uncertain page write reaches the stencil owner");}
}
void Lifecycle(){
    {TextureCache c;AddPair(c,1,2,10);AddPair(c,3,4,20);
     c.slot_images.data.erase(4);c.page_table.data[address>>Traits::PageBits]={2};
     c.slot_images[3].backing->stencil_valid=false;
     std::fill(c.slot_images[3].backing->pixels.begin(),c.slot_images[3].backing->pixels.end(),0);
     c.AssociateStencil(3,c.slot_images[3].info);
     Check(c.buffer_cache.gpu_written&&std::all_of(c.slot_images[3].backing->pixels.begin(),
           c.slot_images[3].backing->pixels.end(),[](u8 x){return x==0x77;}),
           "reassociation publishes old GPU stencil before the new owner reads guest memory");
     Check(c.GetAssociatedDepth(c.slot_images[2])==ImageId{3},"reassociation targets the new owner after preservation");}
    for(const bool cpu_write:{false,true}){
        TextureCache c;AddPair(c,1,2,10);const auto depth_info=c.slot_images[1].info;
        auto color_info=depth_info;color_info.props.is_depth=false;color_info.props.has_stencil=false;
        color_info.pixel_format=vk::Format::eR32Sfloat;color_info.stencil_addr=0;color_info.stencil_size=0;
        color_info.stencil_mip={};
        c.SwapDepthForm(1,color_info);
        const auto owner=c.GetAssociatedDepth(c.slot_images[2]);
        Check(owner&&owner!=ImageId{1}&&c.slot_images[owner].image_uid==10,
              "stencil association follows its actual backing into the retained depth twin");
        Buffer out;
        Check(c.ReadStencilMemory(address,bytes,&out,0)&&out.pixels.at(0)==0x77,
              "stencil is readable while its registered parent has color form");
        if(cpu_write){
            std::fill(c.buffer_cache.ram.pixels.begin(),c.buffer_cache.ram.pixels.end(),0x99);
            c.InvalidateMemory(address+3,1);
            Check(owner&&True(c.slot_images[owner].flags&ImageFlagBits::StencilDirty),
                  "guest write during color form marks the retained depth twin");
        }
        if(owner){
            c.slot_images[owner].flags|=ImageFlagBits::CpuDirty;
            const auto before=c.refresh_calls;
            c.UpdateImage(owner);
            Check(c.refresh_calls==before&&c.slot_images[owner].backing->depth_pixel==0x66&&
                  True(c.slot_images[owner].flags&ImageFlagBits::CpuDirty),
                  "stencil access to retained twin does not refresh or clear independently dirty depth");
            if(cpu_write)Check(c.slot_images[owner].backing->pixels.at(0)==0x99&&
                  False(c.slot_images[owner].flags&ImageFlagBits::StencilDirty),
                  "stencil-only refresh of retained twin applies newer bytes without generic depth upload");
        }
        c.SwapDepthForm(1,depth_info);c.AssociateStencil(1,depth_info);
        const u8 expected=cpu_write?0x99:0x77;
        Check(c.GetAssociatedDepth(c.slot_images[2])==ImageId{1}&&
              std::all_of(c.slot_images[1].backing->pixels.begin(),c.slot_images[1].backing->pixels.end(),
                          [=](u8 x){return x==expected;}),
              "depth-color-depth round trip retains GPU stencil or applies the newer guest write");
    }
}
void Retirement(){
    {TextureCache c;AddPair(c,1,2,10);
     c.PreserveStencilForRetirement(1);
     Check(c.buffer_cache.gpu_written&&c.buffer_cache.arena.pixels.at(0)==0x77&&
           c.buffer_cache.ram.pixels.at(0)==0x11&&True(c.slot_images[2].flags&ImageFlagBits::GpuDirty)&&
           !c.GetAssociatedDepth(c.slot_images[2]),
           "retiring owner publishes GPU stencil, invalidates alias and leaves stale RAM untouched");
     c.slot_images.data.erase(1);AddPair(c,3,4,20);c.slot_images.data.erase(4);
     c.page_table.data[address>>Traits::PageBits]={2};c.slot_images[3].backing->stencil_valid=false;
     std::fill(c.slot_images[3].backing->pixels.begin(),c.slot_images[3].backing->pixels.end(),0);
     c.AssociateStencil(3,c.slot_images[3].info);
     Check(c.slot_images[3].backing->pixels.at(0)==0x77&&c.GetAssociatedDepth(c.slot_images[2])==ImageId{3},
           "new owner after retirement consumes preserved GPU bytes instead of poisoned RAM");}
    {TextureCache c;AddPair(c,1,2,10);c.PreserveStencilForRetirement(2);
     Check(c.buffer_cache.gpu_written&&c.buffer_cache.arena.pixels.at(0)==0x77&&
           !c.GetAssociatedDepth(c.slot_images[2]),
           "collecting the placeholder also preserves its independently resident GPU stencil");}
    {TextureCache c;AddPair(c,1,2,10);c.InvalidateMemory(address+1,1);
     c.PreserveStencilForRetirement(1);
     Check(!c.buffer_cache.gpu_written&&c.tile_manager.calls==0,
           "retirement never reverses a newer CPU write with older GPU stencil");}
    for(const bool preserve:{false,true}){
        TextureCache c;AddPair(c,1,2,10);auto color=c.slot_images[1].info;
        color.props.is_depth=false;color.props.has_stencil=false;color.pixel_format=vk::Format::eR32Sfloat;
        color.stencil_addr=0;color.stencil_size=0;color.stencil_mip={};
        c.SwapDepthForm(1,color);c.FreeDepthTwin(1,preserve);
        Check(c.depth_twins.empty()&&c.buffer_cache.gpu_written==preserve&&
              c.tile_manager.calls==(preserve?1u:0u)&&
              (!preserve||c.buffer_cache.arena.pixels.at(0)==0x77),
              "freeing retained twin preserves bytes except explicit unmap path");
    }
}
void RuntimeFlags(){
    for(const auto format:{vk::Format::eD32SfloatS8Uint,vk::Format::eD16UnormS8Uint,vk::Format::eS8Uint})
        for(const bool partial:{false,true}){
            Runtime runtime;Image image;Buffer buffer;
            image.info.pixel_format=format;image.info.num_samples=1;
            image.info.resources={1,1};image.info.size={16,8,1};
            image.aspect_mask=format==vk::Format::eS8Uint?vk::ImageAspectFlags(vk::ImageAspectFlagBits::eStencil):
                vk::ImageAspectFlagBits::eDepth|vk::ImageAspectFlagBits::eStencil;
            image.flags=ImageFlagBits::CpuDirty|ImageFlagBits::GpuDirty|ImageFlagBits::Registered;
            vk::BufferImageCopy copy{.bufferRowLength=16,.bufferImageHeight=8,
                .imageSubresource{.aspectMask=vk::ImageAspectFlagBits::eStencil,.mipLevel=0,
                    .baseArrayLayer=0,.layerCount=1},.imageOffset={0,0,0},
                .imageExtent={partial?8u:16u,8,1}};
            runtime.UploadImagePolicy(&image,&buffer,{&copy,1});
            Check(True(image.flags&ImageFlagBits::Dirty)==(format!=vk::Format::eS8Uint),
                  "actual stencil upload preserves DS depth dirty bits, clears standalone S8 dirty bits");
            Check(image.backing->stencil_valid==!partial,
                  "actual upload marks host stencil valid only after full plane initialization");
            copy.imageSubresource.aspectMask=vk::ImageAspectFlagBits::eDepth;
            if(format!=vk::Format::eS8Uint){
                runtime.UploadImagePolicy(&image,&buffer,{&copy,1});
                Check(False(image.flags&ImageFlagBits::Dirty),"actual depth upload clears depth dirty bits");
            }
        }
}
}
int main(){Test::Selection();Test::Writes();Test::Lifecycle();Test::Retirement();Test::RuntimeFlags();std::printf("Stencil cache selection/invalidation/lifecycle: %u/%u cases passed\n",
    Test::cases-Test::failures,Test::cases);return Test::failures?1:0;}
'''
    for key, value in replacements.items():
        harness = harness.replace(key, value)
    with tempfile.TemporaryDirectory(prefix="driveclub-stencil-cache-") as tmp:
        tmp = Path(tmp)
        (tmp / "common").mkdir()
        (tmp / "common/slot_vector.h").write_text("#pragma once\n#include <compare>\n#include <cstdint>\n"
            "namespace Common { struct SlotId {std::uint32_t index=~0u; SlotId()=default; "
            "SlotId(std::uint32_t i):index(i){} explicit operator bool()const{return index!=~0u;} "
            "auto operator<=>(const SlotId&)const=default;};}\n")
        (tmp / "test.cpp").write_text(harness)
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unknown-pragmas", "-Wno-unused-value", "-Wno-unused-parameter",
                        "-fno-strict-aliasing",
                        "-I", str(root / "gpu/shim"), "-I", str(tmp),
                        "-I", str(root / "gpu/shadps4"), "-I", str(headers),
                        str(tmp / "test.cpp"), "-o", str(tmp / "test")], check=True)
        subprocess.run([str(tmp / "test")], check=True)


if __name__ == "__main__":
    main()
