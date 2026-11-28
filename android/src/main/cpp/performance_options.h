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

    int FrameLimit() const { return frame_mode == 2 ? 1000 : frame_mode == 1 ? 60 : 30; }
    const char* PresentMode() const { return frame_mode == 2 ? "Immediate" : "Mailbox"; }
    bool FixedResolution() const { return internal_height != 1080 || output_height != 1080; }
    std::string RenderResolution() const {
        return std::to_string(internal_height * 16 / 9) + "x" + std::to_string(internal_height);
    }
    std::string OutputResolution() const {
        return std::to_string(output_height * 16 / 9) + "x" + std::to_string(output_height);
    }
    std::string Key() const {
        return "android-patches-v1\nframe_mode=" + std::to_string(frame_mode) +
               "\ninternal_height=" + std::to_string(internal_height) +
               "\noutput_height=" + std::to_string(output_height) +
               "\ndisable_motion_blur=" + (disable_motion_blur ? "1\n" : "0\n");
    }
};

inline bool Parse(std::string_view text, Options& out) {
    constexpr std::string_view header = "android-patches-v1\n";
    if (!text.starts_with(header) || text.size() > 256) return false;
    const auto original = text;
    text.remove_prefix(header.size());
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
    int blur = 0;
    if (!field("frame_mode=", parsed.frame_mode) ||
        !field("internal_height=", parsed.internal_height) ||
        !field("output_height=", parsed.output_height) ||
        !field("disable_motion_blur=", blur) || !text.empty()) return false;
    if (parsed.frame_mode < 0 || parsed.frame_mode > 2 ||
        (parsed.internal_height != 540 && parsed.internal_height != 720 &&
         parsed.internal_height != 900 && parsed.internal_height != 1080) ||
        (parsed.output_height != 720 && parsed.output_height != 1080) ||
        (blur != 0 && blur != 1)) return false;
    parsed.disable_motion_blur = blur != 0;
    if (parsed.Key() != original) return false;
    out = parsed;
    return true;
}
} // namespace AndroidPerformance
