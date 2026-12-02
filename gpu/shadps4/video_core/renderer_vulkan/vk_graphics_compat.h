// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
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
constexpr bool AndroidMaterialTextureSets(const char* env, std::string_view model) {
    return env ? env[0] != '0' : model == "Adreno (TM) 840";
}
inline constexpr std::uint32_t ReferenceDrawBatch = 96;
constexpr std::uint32_t DefaultDrawBatch(std::string_view model, bool android = AndroidBuild) {
    return android && model == "Adreno (TM) 840" ? 256 : ReferenceDrawBatch;
}
constexpr bool CanComposeAtSourceSize(bool enabled, bool requires_display_size,
                                      std::uint32_t source_width, std::uint32_t source_height,
                                      std::uint32_t fitted_width, std::uint32_t fitted_height) {
    return enabled && !requires_display_size && source_width && source_height &&
           source_width <= fitted_width && source_height <= fitted_height;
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
} // namespace Vulkan::GraphicsCompat
