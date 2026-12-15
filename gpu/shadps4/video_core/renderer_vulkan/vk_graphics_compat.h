// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>
namespace Vulkan::GraphicsCompat {
#ifdef __ANDROID__
inline constexpr bool AndroidBuild = true;
#else
inline constexpr bool AndroidBuild = false;
#endif
// The Order/GOW3/Uncharted don't use DriveClub's subresource barrier elision
// and unprepared descriptor-set memo. Start Android in the conservative path
// while preserving explicit opt-in and the existing PC performance default.
constexpr bool RangeBarriers(const char* env, bool android = AndroidBuild) {
    return env ? env[0] != '0' : !android;
}
constexpr bool LocalTextureSets(const char* env, bool android = AndroidBuild) {
    return env ? env[0] != '0' : !android;
}
constexpr bool AndroidMaterialTextureSets(const char* env, std::string_view) {
    return !env || env[0] != '0';
}
// Pipeline selection separately checks the shader, target address, format,
// attachment mask and vertex count. Mode 3 is the unmodified comparison.
constexpr bool MaskSceneColor(int mode) {
    return mode != 3;
}
inline constexpr std::uint32_t ReferenceDrawBatch = 96;
constexpr bool IsScaledVrsScene(unsigned width, unsigned height, int planned_height,
                                bool upscaling, bool scene_depth) {
    return upscaling && scene_depth && planned_height > 0 &&
           height == static_cast<unsigned>(planned_height) && width >= 640 && height >= 360 &&
           width * 9 + 100 >= height * 16 && height * 16 + 100 >= width * 9;
}

constexpr std::uint32_t DefaultDrawBatch(std::string_view, bool android = AndroidBuild) {
    return android ? 256 : ReferenceDrawBatch;
}
// Extend only the Android default, never the reference or an explicit override.
// The first decision requires outstanding GPU work. For the two expensive
// three-target G-buffers, recheck at 384 before allowing a second extension.
constexpr bool HeavyMrtBatch(unsigned width, unsigned height, unsigned colors) {
    return colors == 3 && ((width == 768 && height == 512) ||
                           (width == 640 && height == 360));
}
constexpr bool ExtendDrawBatch(std::uint32_t soft, std::uint32_t draws, bool enabled,
                               bool open_pass, bool previous_submit_busy,
                               bool heavy_mrt = false, bool costly_submit = false) {
    if (!enabled || !open_pass || soft != 256 || draws < soft) {
        return false;
    }
    if (draws == soft) {
        return previous_submit_busy;
    }
    if (draws < 384) {
        return true;
    }
    // Qualcomm's queue.submit takes several times longer per call than Turnip.
    // Keep recording while previous work is still running; never increase the
    // cap above 512 or postpone a submission at either decision point if the GPU has caught up.
    return (heavy_mrt || costly_submit) && draws < 512 &&
           (draws > 384 || previous_submit_busy);
}
struct CompositionViewport {
    std::uint32_t width, height;
    constexpr bool operator==(const CompositionViewport&) const = default;
};
// The presenter fits the game's aspect ratio into this viewport afterwards.
// Do not resize the swapchain or enlarge a smaller surface.
constexpr CompositionViewport LimitCompositionViewport(std::uint32_t width, std::uint32_t height,
                                                        std::uint32_t output_width,
                                                        std::uint32_t output_height) {
    if (!output_width || !output_height) return {width, height};
    return {std::min(width, output_width), std::min(height, output_height)};
}
constexpr int CubeLodMode(const char* env, bool android = AndroidBuild) {
    return env ? env[0] == '0' ? 0 : env[0] == '1' ? 1 : 2 : android ? 0 : 2;
}
// The Order fix: attachmentless passes render light volumes into GDS/tile
// masks. Scaling just the raster viewport drops rows of the grid.
constexpr bool ReducedPass(bool scene_started, bool has_attachments,
                           bool raster_scaling, std::uint32_t samples) {
    return scene_started && has_attachments && raster_scaling && samples == 1;
}
constexpr bool IsReplaceableTemporalShader(std::uint64_t hash, std::uint32_t output_slot,
                                          std::size_t image_writes, bool other_side_effects) {
    return image_writes == 1 && !other_side_effects &&
           ((hash == 0xfdd72cf1 && output_slot == 3) ||
            (hash == 0x403f86d4 && output_slot == 4));
}

// A read-only pass can still test depth and stencil at full sample coverage.
// Accept meaningful comparisons while keeping stencil writes and special export modes out.
constexpr bool ReadOnlyGbuffer(bool android, bool depth_enabled, bool depth_writes,
                              bool depth_rejects, bool stencil_writes, bool depth_bounds,
                              bool unusual_color_writes, unsigned active_colors) {
    return android && depth_enabled && !depth_writes && depth_rejects &&
           !stencil_writes && !depth_bounds && !unusual_color_writes && active_colors == 3;
}

constexpr bool StencilFaceWrites(std::uint32_t mask, bool fail_keeps, bool pass_keeps,
                                bool depth_fail_keeps) {
    return mask != 0 && !(fail_keeps && pass_keeps && depth_fail_keeps);
}

constexpr bool MirrorSceneExtent(std::uint32_t width, std::uint32_t height) {
    return width == 768 && height == 512;
}

// D32 auxiliary pass: the guest slides a color copy three quarters of
// the way into the live depth allocation. Only this source is retained.
constexpr bool AuxiliaryDepthAlias(unsigned width, unsigned height, std::uint64_t source,
                                   std::uint64_t destination, std::uint64_t bytes) {
    return MirrorSceneExtent(width, height) && bytes == 768ull * 512 * 4 &&
           destination > source && destination - source == 3 * bytes / 4;
}

// The low-detail reflection profile is independent of the frame counter.
// Only small, single-instance, opaque auxiliary geometry qualifies.
constexpr bool SmallReflection(unsigned w, unsigned h, unsigned indices,
                               unsigned instances, unsigned mask, bool opaque) {
    return MirrorSceneExtent(w, h) && indices > 6 && indices < 1000 &&
           instances == 1 && mask == 7 && opaque;
}
} // namespace Vulkan::GraphicsCompat
