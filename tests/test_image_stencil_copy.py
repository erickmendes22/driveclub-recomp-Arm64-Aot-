#!/usr/bin/env python3
"""Exercise production image-copy commands and stencil ownership with byte arrays.

CopyImage, CopyDepthStencil, CopyImageWithBuffer, UploadImage and their helpers
are compiled from vk_runtime.cpp. Only the command-buffer transport and resource
allocation are replaced; the recorder applies the real emitted Vulkan regions
to bounds-checked arrays. --source can run the 0.13 methods as a negative control
(its old CopyImage signature receives an ignored compatibility argument).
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
                        "gpu/shadps4/video_core/renderer_vulkan/vk_runtime.cpp")
    parser.add_argument("--vulkan-headers", type=Path)
    args = parser.parse_args()
    candidates = [args.vulkan_headers, root / "out/android-gpu/prefix/include",
                  root / "out/android-vulkan-sources/Vulkan-Headers/include", Path("/usr/include")]
    headers = next((p for p in candidates if p and (p / "vulkan/vulkan.hpp").is_file()), None)
    if headers is None:
        parser.error("Vulkan headers unavailable; use --vulkan-headers <include directory>")
    source = args.source.read_text()
    copy_image = function(source, "void Runtime::CopyImage(")
    if "bool preserve_stencil" not in copy_image[:copy_image.index("{")]:
        copy_image = copy_image.replace("VideoCore::Image* dst)",
                                        "VideoCore::Image* dst, bool preserve_stencil)", 1)
    copy_signature = ("static u64 BufferImageCopySize("
                      if "static u64 BufferImageCopySize(" in source
                      else "static u32 BufferImageCopySize(")
    functions = "\n".join([
        function(source, "static vk::ImageType ConvertImageType("),
        function(source, "static std::pair<u32, u32> SanitizeCopyLayers("),
        function(source, copy_signature),
        function(source, "void Runtime::UploadImage("),
        copy_image,
        function(source, "void Runtime::CopyImageWithBuffer("),
        function(source, "void Runtime::CopyDepthStencil("),
    ]).replace("vk::CommandBuffer", "FakeCommandBuffer")
    replacements = {
        "PRODUCTION_IMAGE_TYPE": function(
            (root / "gpu/shadps4/video_core/amdgpu/resource.h").read_text(),
            "enum class ImageType") + ";",
        "PRODUCTION_FLAGS": function(
            (root / "gpu/shadps4/video_core/texture_cache/image.h").read_text(),
            "enum ImageFlagBits") + ";",
        "PRODUCTION_FUNCTIONS": functions,
    }
    harness = r'''
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
#include "common/enum.h"
#include "common/types.h"
namespace AmdGpu {PRODUCTION_IMAGE_TYPE}
#include "video_core/texture_cache/image_info.h"
#include "video_core/renderer_vulkan/vk_buffer_copy_policy.h"
#include <vulkan/vulkan_format_traits.hpp>
namespace boost::container {template<class T,size_t>using small_vector=std::vector<T>;}
#define Render_Vulkan 0
template<class... T>void IgnoreLog(const T&...){}
#define LOG_WARNING(...) IgnoreLog(__VA_ARGS__)
#define LOG_DEBUG(...) IgnoreLog(__VA_ARGS__)
#define ASSERT(expr) do{if(!(expr))throw std::runtime_error("Production assertion: " #expr);}while(0)
#define UNREACHABLE_MSG(...) std::abort()
namespace VideoCore {
PRODUCTION_FLAGS
DECLARE_ENUM_FLAG_OPERATORS(ImageFlagBits)
struct Plane {
    u32 width{},height{},layers{};
    std::vector<u32> depth;
    std::vector<u8> stencil;
    size_t At(u32 x,u32 y,u32 layer)const {
        if(x>=width||y>=height||layer>=layers)throw std::runtime_error("Image copy out of bounds");
        return (layer*height+y)*width+x;
    }
};
struct Image {
    ImageInfo info{};
    ImageFlagBits flags=ImageFlagBits::Empty;
    vk::ImageAspectFlags aspect_mask=vk::ImageAspectFlagBits::eDepth|vk::ImageAspectFlagBits::eStencil;
    struct Backing {
        bool stencil_valid{};
        struct {vk::ImageCreateInfo image_ci{};} image;
        std::vector<Plane> planes;
    };
    std::unique_ptr<Backing> storage=std::make_unique<Backing>();
    Backing* backing=storage.get();
    vk::Image GetImage()const{return vk::Image{reinterpret_cast<VkImage>(const_cast<Image*>(this))};}
};
struct Buffer {
    mutable std::vector<u8> bytes=std::vector<u8>(4096,0xbd);
    vk::Buffer Handle()const{return vk::Buffer{reinterpret_cast<VkBuffer>(const_cast<Buffer*>(this))};}
};
}
namespace Vulkan {
using VideoCore::Image;
using VideoCore::Buffer;
struct Recorder {
    unsigned copy_commands{},stencil_regions{},depth_regions{},flushes{},inner_barriers{};
    std::vector<vk::ImageCopy> copies;
    bool ended{},prior_buffer_read=true,checked_reads{},registered_buffer{};
    u64 checked_offset{},checked_size{},tracked_offset{},tracked_size{};
    vk::AccessFlags2 tracked_access{};
    struct Transition {Image* image;vk::ImageLayout layout;vk::PipelineStageFlags2 stage;vk::AccessFlags2 access;};
    std::vector<Transition> transitions;
};
struct FakeCommandBuffer {
    Recorder* record;
    static Image& Decode(vk::Image image){return *reinterpret_cast<Image*>(VkImage(image));}
    static Buffer& Decode(vk::Buffer buffer){return *reinterpret_cast<Buffer*>(VkBuffer(buffer));}
    void Copy(vk::Image source,vk::ImageLayout sl,vk::Image target,vk::ImageLayout dl,const vk::ImageCopy& c){
        ASSERT(record->ended);ASSERT(sl==vk::ImageLayout::eTransferSrcOptimal&&dl==vk::ImageLayout::eTransferDstOptimal);
        auto& src=Decode(source).backing->planes.at(c.srcSubresource.mipLevel);
        auto& dst=Decode(target).backing->planes.at(c.dstSubresource.mipLevel);
        ASSERT(c.srcSubresource.layerCount==c.dstSubresource.layerCount&&c.extent.depth==1);
        ASSERT(c.srcSubresource.aspectMask&&c.dstSubresource.aspectMask);
        record->copies.push_back(c);
        const bool stencil=bool(c.srcSubresource.aspectMask&vk::ImageAspectFlagBits::eStencil);
        const bool depth=bool(c.srcSubresource.aspectMask&~vk::ImageAspectFlagBits::eStencil);
        record->stencil_regions+=stencil;record->depth_regions+=depth;
        for(u32 l=0;l<c.srcSubresource.layerCount;++l)for(u32 y=0;y<c.extent.height;++y)for(u32 x=0;x<c.extent.width;++x){
            const auto a=src.At(c.srcOffset.x+x,c.srcOffset.y+y,c.srcSubresource.baseArrayLayer+l);
            const auto b=dst.At(c.dstOffset.x+x,c.dstOffset.y+y,c.dstSubresource.baseArrayLayer+l);
            if(depth)dst.depth.at(b)=src.depth.at(a);
            if(stencil)dst.stencil.at(b)=src.stencil.at(a);
        }
    }
    void copyImage(vk::Image s,vk::ImageLayout sl,vk::Image d,vk::ImageLayout dl,const vk::ImageCopy& c){
        ++record->copy_commands;Copy(s,sl,d,dl,c);
    }
    template<std::ranges::range R>void copyImage(vk::Image s,vk::ImageLayout sl,vk::Image d,vk::ImageLayout dl,const R& regions){
        ++record->copy_commands;for(const auto& c:regions)Copy(s,sl,d,dl,c);
    }
    void copyImageToBuffer(vk::Image s,vk::ImageLayout layout,vk::Buffer b,const vk::BufferImageCopy& c){
        ASSERT(record->ended&&layout==vk::ImageLayout::eTransferSrcOptimal);
        ASSERT(c.imageSubresource.aspectMask!=vk::ImageAspectFlagBits::eStencil);
        auto& plane=Decode(s).backing->planes.at(c.imageSubresource.mipLevel);auto& bytes=Decode(b).bytes;
        for(u32 l=0;l<c.imageSubresource.layerCount;++l)for(u32 y=0;y<c.imageExtent.height;++y)for(u32 x=0;x<c.imageExtent.width;++x){
            const auto pixel=plane.depth.at(plane.At(x,y,l+c.imageSubresource.baseArrayLayer));
            const u64 at=c.bufferOffset+((l*c.imageExtent.height+y)*c.imageExtent.width+x)*4;
            ASSERT(at+4<=bytes.size());std::memcpy(bytes.data()+at,&pixel,4);
        }
    }
    void copyBufferToImage(vk::Buffer b,vk::Image d,vk::ImageLayout layout,const vk::BufferImageCopy& c){
        ASSERT(layout==vk::ImageLayout::eTransferDstOptimal);
        const bool stencil=c.imageSubresource.aspectMask==vk::ImageAspectFlagBits::eStencil;
        const u64 pixel_size=stencil?1:4;
        const u64 row=c.bufferRowLength?c.bufferRowLength:c.imageExtent.width;
        const u64 height=c.bufferImageHeight?c.bufferImageHeight:c.imageExtent.height;
        auto& plane=Decode(d).backing->planes.at(c.imageSubresource.mipLevel);const auto& bytes=Decode(b).bytes;
        for(u32 l=0;l<c.imageSubresource.layerCount;++l)for(u32 y=0;y<c.imageExtent.height;++y)for(u32 x=0;x<c.imageExtent.width;++x){
            const u64 at=c.bufferOffset+((l*height+y)*row+x)*pixel_size;
            const auto di=plane.At(x+c.imageOffset.x,y+c.imageOffset.y,l+c.imageSubresource.baseArrayLayer);
            ASSERT(at+pixel_size<=bytes.size());
            if(stencil)plane.stencil.at(di)=bytes.at(at);
            else {u32 pixel;std::memcpy(&pixel,bytes.data()+at,4);plane.depth.at(di)=pixel;}
        }
    }
    void copyBufferToImage(vk::Buffer b,vk::Image d,vk::ImageLayout layout,u32 count,const vk::BufferImageCopy* copies){
        for(u32 i=0;i<count;++i)copyBufferToImage(b,d,layout,copies[i]);
    }
    void pipelineBarrier2(const vk::DependencyInfo& info){
        ASSERT(info.memoryBarrierCount==1);const auto& b=*info.pMemoryBarriers;
        ASSERT(bool(b.srcAccessMask&vk::AccessFlagBits2::eTransferWrite));
        ASSERT(bool(b.dstAccessMask&vk::AccessFlagBits2::eTransferRead));++record->inner_barriers;
    }
};
struct Scheduler {
    Recorder* record;bool threaded{};
    std::vector<std::function<void(FakeCommandBuffer)>> queue;
    void EndRendering(){record->ended=true;}
    template<class F>void Record(F&& f){if(threaded)queue.emplace_back(std::forward<F>(f));else f(FakeCommandBuffer{record});}
    auto RecordData(std::span<const vk::BufferImageCopy> copies){return std::vector<vk::BufferImageCopy>(copies.begin(),copies.end());}
    void Drain(){for(auto& f:queue)f(FakeCommandBuffer{record});queue.clear();}
};
struct TransferMark {template<class R>TransferMark(R&,const char*,Image&){} };
struct Runtime {
    Recorder record;
    Scheduler scheduler{&record,false,{}};
    void SetBackingSamples(Image*,u32,bool=true){}
    bool Transit(Image* im,vk::ImageLayout layout,vk::PipelineStageFlags2 stage,vk::AccessFlags2 access){
        ASSERT(record.ended);record.transitions.push_back({im,layout,stage,access});return false;
    }
    bool IsBufferAccessed(const Buffer*,u64 at,u64 n,bool reads=false){
        record.checked_reads=reads;record.checked_offset=at;record.checked_size=n;return reads&&record.prior_buffer_read;
    }
    void AccessBuffer(const Buffer*,u64 at,u64 n,vk::PipelineStageFlags2,vk::AccessFlags2 access){
        record.registered_buffer=true;record.tracked_offset=at;record.tracked_size=n;record.tracked_access=access;
    }
    void FlushBarriers(bool = true){++record.flushes;}
    void FlushImageBarriers(){++record.flushes;}
    void CopyImage(Image*,Image*,bool preserve_stencil=false);
    void CopyImageWithBuffer(Image*,Image*,const Buffer*,u64);
    void CopyDepthStencil(Image*,Image*,vk::ImageAspectFlags,const VideoCore::SubresourceRange&);
    void UploadImage(Image*,const Buffer*,std::span<const vk::BufferImageCopy>);
};
PRODUCTION_FUNCTIONS
}
namespace Test {
using namespace VideoCore;
using Vulkan::Runtime;
unsigned checks{},failures{},scenarios{};
std::string context;
void Check(bool ok,const char* what){++checks;if(!ok){++failures;if(failures<=20)std::fprintf(stderr,"FAIL [%s]: %s\n",context.c_str(),what);}}
Image Make(u32 w=4,u32 h=4,u32 layers=2,u32 levels=2,u32 seed=0x30){
    Image im;im.info.type=AmdGpu::ImageType::Color2DArray;im.info.size={w,h,1};im.info.resources={levels,layers};
    im.info.pixel_format=vk::Format::eD32SfloatS8Uint;im.info.props.is_depth=true;im.info.props.has_stencil=true;
    im.backing->image.image_ci.format=im.info.pixel_format;
    for(u32 mip=0;mip<levels;++mip){
        Plane plane;plane.width=std::max(w>>mip,1u);plane.height=std::max(h>>mip,1u);plane.layers=layers;
        for(u32 n=0;n<plane.width*plane.height*layers;++n){plane.depth.push_back((seed<<24)|(mip<<20)|n);plane.stencil.push_back(u8(seed+mip*11+n));}
        im.backing->planes.push_back(std::move(plane));
    }
    return im;
}
void Transfers(const Runtime& r,Image& src,Image& dst){
    Check(r.record.transitions.size()==2,"both images have explicit transfer transitions");
    if(r.record.transitions.size()==2){const auto& a=r.record.transitions[0];const auto& b=r.record.transitions[1];
        Check(a.image==&src&&a.layout==vk::ImageLayout::eTransferSrcOptimal&&a.stage==vk::PipelineStageFlagBits2::eCopy&&
              a.access==vk::AccessFlagBits2::eTransferRead,"source transition covers copy reads");
        Check(b.image==&dst&&b.layout==vk::ImageLayout::eTransferDstOptimal&&b.stage==vk::PipelineStageFlagBits2::eCopy&&
              b.access==vk::AccessFlagBits2::eTransferWrite,"destination transition covers copy writes");}
}
void Compare(const Image& src,const Image& dst,const std::vector<Plane>& old,bool depth,bool stencil,
             u32 first_layer=0,u32 layer_count=~0u,u32 mip_count=~0u,u32 stencil_mips=~0u){
    for(u32 mip=0;mip<dst.backing->planes.size();++mip){const auto& d=dst.backing->planes[mip];
        for(u32 l=0;l<d.layers;++l)for(u32 y=0;y<d.height;++y)for(u32 x=0;x<d.width;++x){
            const auto di=d.At(x,y,l);const bool in=mip<mip_count&&mip<src.backing->planes.size()&&l>=first_layer&&
                l-first_layer<layer_count&&l<src.backing->planes[mip].layers&&x<src.backing->planes[mip].width&&y<src.backing->planes[mip].height;
            const auto& s=in?src.backing->planes[mip]:old[mip];const auto si=in?s.At(x,y,l):di;
            Check(d.depth[di]==(in&&depth?s.depth[si]:old[mip].depth[di]),"depth pixels match copied region; untouched pixels remain intact");
            Check(d.stencil[di]==(in&&stencil&&mip<stencil_mips?s.stencil[si]:old[mip].stencil[di]),"stencil pixels match actual copied region; unrelated stencil remains intact");
        }
    }
}
void ImageCopy(bool threaded,bool preserve,bool src_valid,bool src_dirty,bool dst_valid,bool dst_dirty,
               u32 dest_width=4,u32 dest_layers=2,u32 dest_levels=2){
    ++scenarios;context="CopyImage preserve="+std::to_string(preserve)+" src_valid="+std::to_string(src_valid)+" src_dirty="+std::to_string(src_dirty);
    auto src=Make();auto dst=Make(dest_width,4,dest_layers,dest_levels,0x80);const auto old=dst.backing->planes;
    src.backing->stencil_valid=src_valid;dst.backing->stencil_valid=dst_valid;
    src.flags=ImageFlagBits::GpuModified|(src_dirty?ImageFlagBits::StencilDirty:ImageFlagBits::Empty);
    dst.flags=ImageFlagBits::Dirty|(dst_dirty?ImageFlagBits::StencilDirty:ImageFlagBits::Empty);
    Runtime r;r.scheduler.threaded=threaded;r.CopyImage(&src,&dst,preserve);
    if(threaded)Check(r.record.copies.empty(),"threaded copy defers commands and owns region storage");r.scheduler.Drain();
    const bool copied=preserve&&src_valid&&!src_dirty;
    const bool complete=dest_width==4&&dest_layers<=2&&dest_levels==1;
    Compare(src,dst,old,true,copied,0,~0u,~0u,1);
    Check(bool(r.record.stencil_regions)==copied,"preserving stencil requires real S8 copy regions");
    Check(std::all_of(r.record.copies.begin(),r.record.copies.end(),[](const auto& c){
        return !(c.srcSubresource.aspectMask&vk::ImageAspectFlagBits::eStencil)||c.srcSubresource.mipLevel==0;
    }),"stencil validity for the guest mip0 plane never authorizes copying uninitialized host mips");
    Check(dst.backing->stencil_valid==(copied&&complete?true:dst_valid),"validity changes only for complete, current stencil copies");
    Check(True(dst.flags&ImageFlagBits::StencilDirty)==(copied&&complete?false:dst_dirty),"partial/depth-only copies preserve pending stencil writes");
    Check(False(dst.flags&ImageFlagBits::Dirty),"a depth copy completes only depth/color dirty state");
    Check(True(dst.flags&ImageFlagBits::GpuModified),"relocation inherits GPU modification");Transfers(r,src,dst);
}
void DirectCopies(){
    for(bool threaded:{false,true})for(bool preserve:{false,true})for(bool src_valid:{false,true})
        for(bool src_dirty:{false,true})for(bool dst_valid:{false,true})for(bool dst_dirty:{false,true})
            ImageCopy(threaded,preserve,src_valid,src_dirty,dst_valid,dst_dirty);
    for(bool threaded:{false,true})for(bool valid:{false,true})for(bool dirty:{false,true}){
        ImageCopy(threaded,true,true,false,valid,dirty,8,2,2);
        ImageCopy(threaded,true,true,false,valid,dirty,4,3,2);
        ImageCopy(threaded,true,true,false,valid,dirty,4,2,3);
        ImageCopy(threaded,true,true,false,valid,dirty,4,1,1);
    }
}
void DepthStencilCopies(){
    const vk::ImageAspectFlags ds=vk::ImageAspectFlagBits::eDepth|vk::ImageAspectFlagBits::eStencil;
    for(auto aspects:{vk::ImageAspectFlags(vk::ImageAspectFlagBits::eDepth),vk::ImageAspectFlags(vk::ImageAspectFlagBits::eStencil),ds})
      for(bool threaded:{false,true})for(bool src_valid:{false,true})for(bool src_dirty:{false,true})
       for(bool dst_valid:{false,true})for(bool dst_dirty:{false,true})for(bool partial:{false,true}){
        ++scenarios;context="CopyDepthStencil aspects="+std::to_string(VkImageAspectFlags(aspects))+" partial="+std::to_string(partial);
        auto src=Make(4,4,2,1);auto dst=Make(4,4,2,1,0x80);const auto old=dst.backing->planes;
        src.backing->stencil_valid=src_valid;dst.backing->stencil_valid=dst_valid;
        src.flags=src_dirty?ImageFlagBits::StencilDirty:ImageFlagBits::Empty;
        dst.flags=ImageFlagBits::Dirty|(dst_dirty?ImageFlagBits::StencilDirty:ImageFlagBits::Empty);
        SubresourceRange range;range.base.layer=partial?1:0;range.extent.layers=partial?1:2;
        Runtime r;r.scheduler.threaded=threaded;r.CopyDepthStencil(&src,&dst,aspects,range);r.scheduler.Drain();
        const bool stencil=bool(aspects&vk::ImageAspectFlagBits::eStencil),depth=bool(aspects&vk::ImageAspectFlagBits::eDepth);
        const bool current=src_valid&&!src_dirty;
        Compare(src,dst,old,depth,stencil,range.base.layer,range.extent.layers,1);
        Check(dst.backing->stencil_valid==(stencil?(!current?false:(!partial?true:dst_valid)):dst_valid),
              "copied stale/invalid stencil cannot be used as a current owner");
        const bool dirty=stencil?(!current?(dst_dirty||src_dirty):(!partial?false:dst_dirty)):dst_dirty;
        Check(True(dst.flags&ImageFlagBits::StencilDirty)==dirty,"explicit stencil copies retain pending source/destination writes unless fully current");
        Check(True(dst.flags&ImageFlagBits::Dirty)==!depth,"stencil-only copy does not consume pending depth upload");Transfers(r,src,dst);
    }
    ++scenarios;context="CopyDepthStencil extra mips";
    auto src=Make();auto dst=Make(4,4,2,2,0x80);const auto old=dst.backing->planes;
    src.backing->stencil_valid=true;dst.flags=ImageFlagBits::StencilDirty;
    SubresourceRange range;range.extent.layers=2;
    Runtime r;r.CopyDepthStencil(&src,&dst,vk::ImageAspectFlagBits::eStencil,range);
    Compare(src,dst,old,false,true,0,2,1);
    Check(!dst.backing->stencil_valid&&True(dst.flags&ImageFlagBits::StencilDirty),"mip0 copy cannot initialize other stencil mip levels");
}
void UploadedPlaneRelocation(){
    ++scenarios;context="mip0 upload followed by multi-mip relocation";
    auto src=Make();auto dst=Make(4,4,2,2,0x80);const auto old=dst.backing->planes;
    Buffer staging;std::fill(staging.bytes.begin(),staging.bytes.end(),0xa7);
    const vk::BufferImageCopy copy{.imageSubresource{.aspectMask=vk::ImageAspectFlagBits::eStencil,.mipLevel=0,
        .baseArrayLayer=0,.layerCount=2},.imageExtent={4,4,1}};
    Runtime upload;upload.UploadImage(&src,&staging,{&copy,1});
    Check(src.backing->stencil_valid,"production mip0 upload initializes the guest stencil plane");
    dst.flags=ImageFlagBits::StencilDirty;
    Runtime r;r.CopyImage(&src,&dst,true);
    Compare(src,dst,old,true,true,0,~0u,~0u,1);
    Check(r.record.stencil_regions==1,"relocation copies only the S8 mip that upload initialized");
    Check(!dst.backing->stencil_valid&&True(dst.flags&ImageFlagBits::StencilDirty),"uncopied S8 mips prevent claiming complete destination initialization");
}
void BufferCopies(){
    for(bool threaded:{false,true})for(bool src_color:{false,true})for(bool dst_valid:{false,true})for(bool dst_dirty:{false,true}){
        ++scenarios;context="CopyImageWithBuffer";
        auto src=Make(4,4,2,1);auto dst=Make(4,4,2,1,0x80);const auto old=dst.backing->planes;
        src.backing->stencil_valid=true;dst.backing->stencil_valid=dst_valid;
        if(src_color){src.aspect_mask=vk::ImageAspectFlagBits::eColor;src.info.pixel_format=vk::Format::eR32Sfloat;}
        src.flags=ImageFlagBits::GpuModified;
        dst.flags=ImageFlagBits::Dirty|(dst_dirty?ImageFlagBits::StencilDirty:ImageFlagBits::Empty);
        Buffer scratch;Runtime r;r.scheduler.threaded=threaded;r.CopyImageWithBuffer(&src,&dst,&scratch,64);r.scheduler.Drain();
        Compare(src,dst,old,true,false);
        Check(dst.backing->stencil_valid==dst_valid&&True(dst.flags&ImageFlagBits::StencilDirty)==dst_dirty,
              "depth/color via scratch leaves the destination stencil bytes and ownership intact");
        Check(False(dst.flags&ImageFlagBits::Dirty),"buffer form copy finishes depth/color upload");
        Check(r.record.checked_reads&&r.record.flushes==1,"scratch write waits for preceding readers");
        Check(r.record.inner_barriers==1,"scratch transfer writes become visible before upload reads");
        Check(r.record.checked_offset==64&&r.record.checked_size==128,"scratch hazard range uses depth aspect size, not combined D32S8 size");
        Check(r.record.registered_buffer&&r.record.tracked_offset==64&&r.record.tracked_size==128&&
              r.record.tracked_access==(vk::AccessFlagBits2::eTransferRead|vk::AccessFlagBits2::eTransferWrite),
              "scratch read/write is tracked for later reuse");
        Check(std::all_of(scratch.bytes.begin(),scratch.bytes.begin()+64,[](u8 b){return b==0xbd;})&&
              std::all_of(scratch.bytes.begin()+192,scratch.bytes.end(),[](u8 b){return b==0xbd;}),"scratch copy preserves canaries");Transfers(r,src,dst);
    }
}
}
int main(){Test::DirectCopies();Test::DepthStencilCopies();Test::UploadedPlaneRelocation();Test::BufferCopies();
    std::printf("Image/stencil copy: %u scenarios, %u/%u checks passed\n",Test::scenarios,Test::checks-Test::failures,Test::checks);
    return Test::failures?1:0;}
'''
    for key, value in replacements.items():
        harness = harness.replace(key, value)
    with tempfile.TemporaryDirectory(prefix="driveclub-image-stencil-copy-") as tmp:
        tmp = Path(tmp)
        (tmp / "common").mkdir()
        (tmp / "common/slot_vector.h").write_text(
            "#pragma once\n#include <compare>\n#include <cstdint>\nnamespace Common {struct SlotId {"
            "std::uint32_t index=~0u;auto operator<=>(const SlotId&)const=default;};}\n")
        (tmp / "test.cpp").write_text(harness)
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unknown-pragmas", "-Wno-unused-value", "-Wno-unused-parameter",
                        "-Wno-misleading-indentation",
                        "-fno-strict-aliasing", "-I", str(tmp),
                        "-I", str(root / "gpu/shadps4"), "-I", str(headers),
                        str(tmp / "test.cpp"), "-o", str(tmp / "test")], check=True)
        subprocess.run([str(tmp / "test")], check=True)


if __name__ == "__main__":
    main()
