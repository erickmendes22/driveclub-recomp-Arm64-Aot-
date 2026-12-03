// The canonical marker belongs to the same prepared generation as patches.bin.
// The runtime never guesses options from a different process's preferences.
#pragma once
#include <charconv>
#include <string>
#include <string_view>

namespace AndroidPerformance {
struct Options {
    int frame_mode = 0;
    int internal_height = 1080;
    int output_height = 1080;
    bool disable_motion_blur = false;
    int variable_fps_limit = 60;
    bool disable_photomode_processing = false;
    bool free_photomode_camera = false;
    int graphics_patches = 0;

    int FrameLimit() const {
        return frame_mode == 3 ? variable_fps_limit : frame_mode == 2 ? 1000 : frame_mode == 1 ? 60 : 30;
    }
    const char* PresentMode() const { return frame_mode == 2 || frame_mode == 3 ? "Immediate" : "Mailbox"; }
    bool FixedResolution() const { return internal_height != 1080 || output_height != 1080; }
    std::string RenderResolution() const {
        return std::to_string(internal_height * 16 / 9) + "x" + std::to_string(internal_height);
    }
    std::string OutputResolution() const {
        return std::to_string(output_height * 16 / 9) + "x" + std::to_string(output_height);
    }
    std::string Key() const {
        const char* schema = graphics_patches > 7 ? "android-patches-v4" :
                             graphics_patches ? "android-patches-v3" : "android-patches-v2";
        return std::string(schema) + "\nframe_mode=" + std::to_string(frame_mode) +
               "\ninternal_height=" + std::to_string(internal_height) +
               "\noutput_height=" + std::to_string(output_height) +
               "\ndisable_motion_blur=" + (disable_motion_blur ? "1\n" : "0\n") +
               "variable_fps_limit=" + std::to_string(variable_fps_limit) +
               "\ndisable_photomode_processing=" + (disable_photomode_processing ? "1\n" : "0\n") +
               "free_photomode_camera=" + (free_photomode_camera ? "1\n" : "0\n") +
               (graphics_patches ? "graphics_patches=" + std::to_string(graphics_patches) + "\n" : "");
    }
};

inline bool Parse(std::string_view text, Options& out) {
    constexpr std::string_view header = "android-patches-v2\n";
    constexpr std::string_view graphics_header = "android-patches-v3\n";
    constexpr std::string_view extended_graphics_header = "android-patches-v4\n";
    constexpr std::string_view legacy_header = "android-patches-v1\n";
    const bool legacy = text.starts_with(legacy_header);
    const bool extended_graphics = text.starts_with(extended_graphics_header);
    const bool has_graphics = extended_graphics || text.starts_with(graphics_header);
    if ((!legacy && !has_graphics && !text.starts_with(header)) || text.size() > 256) return false;
    const auto original = text;
    text.remove_prefix(legacy ? legacy_header.size() : extended_graphics ? extended_graphics_header.size() :
                       has_graphics ? graphics_header.size() : header.size());
    const auto field = [&](std::string_view name, int& value) {
        if (!text.starts_with(name)) return false;
        text.remove_prefix(name.size());
        const auto end = text.find('\n');
        if (end == std::string_view::npos || !end) return false;
        const auto result = std::from_chars(text.data(), text.data() + end, value);
        if (result.ec != std::errc{} || result.ptr != text.data() + end) return false;
        text.remove_prefix(end + 1);
        return true;
    };
    Options parsed;
    int blur = 0, photomode_processing = 0, photomode_camera = 0;
    if (!field("frame_mode=", parsed.frame_mode) ||
        !field("internal_height=", parsed.internal_height) ||
        !field("output_height=", parsed.output_height) ||
        !field("disable_motion_blur=", blur)) return false;
    if (!legacy && (!field("variable_fps_limit=", parsed.variable_fps_limit) ||
        !field("disable_photomode_processing=", photomode_processing) ||
        !field("free_photomode_camera=", photomode_camera))) return false;
    if (has_graphics && (!field("graphics_patches=", parsed.graphics_patches) ||
                        parsed.graphics_patches < 1 || parsed.graphics_patches > 31)) return false;
    if (!text.empty() || parsed.frame_mode < 0 || parsed.frame_mode > (legacy ? 2 : 3) ||
        (parsed.variable_fps_limit != 40 && parsed.variable_fps_limit != 45 && parsed.variable_fps_limit != 60 &&
         parsed.variable_fps_limit != 90 && parsed.variable_fps_limit != 120) ||
        (parsed.internal_height != 540 && parsed.internal_height != 720 &&
         parsed.internal_height != 900 && parsed.internal_height != 1080) ||
        (parsed.output_height != 720 && parsed.output_height != 1080) ||
        (blur != 0 && blur != 1) || (photomode_processing != 0 && photomode_processing != 1) ||
        (photomode_camera != 0 && photomode_camera != 1)) return false;
    parsed.disable_motion_blur = blur != 0;
    parsed.disable_photomode_processing = photomode_processing != 0;
    parsed.free_photomode_camera = photomode_camera != 0;
    std::string canonical = parsed.Key();
    if (legacy) {
        canonical.replace(0, header.size(), legacy_header);
        canonical.erase(canonical.find("variable_fps_limit="));
    }
    if (canonical != original) return false;
    out = parsed;
    return true;
}
} // namespace AndroidPerformance
