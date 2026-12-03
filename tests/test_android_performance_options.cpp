#include "../android/src/main/cpp/performance_options.h"
#include <cassert>
#include <cstdio>

int main() {
    using AndroidPerformance::Options;
    using AndroidPerformance::Parse;
    // Every selectable combination has one canonical generation identity and
    // an explicit pacing cap. No value silently falls back to a different mode.
    for (int mode : {0, 1, 2, 3}) for (int cap : {40, 45, 60, 90, 120}) {
        for (int internal : {540, 720, 900, 1080}) {
            for (int output : {720, 1080}) {
                for (bool blur : {false, true}) for (bool photo_processing : {false, true})
                    for (bool photo_camera : {false, true}) {
                    const Options selected{mode, internal, output, blur, cap, photo_processing, photo_camera};
                    Options parsed;
                    assert(Parse(selected.Key(), parsed));
                    assert(parsed.Key() == selected.Key());
                    assert(parsed.FixedResolution() == (internal != 1080 || output != 1080));
                    assert(parsed.FrameLimit() == (mode == 3 ? cap : mode == 2 ? 1000 : mode == 1 ? 60 : 30));
                    assert(parsed.disable_photomode_processing == photo_processing);
                    assert(parsed.free_photomode_camera == photo_camera);
                    assert(parsed.RenderResolution() == std::to_string(internal * 16 / 9) + "x" + std::to_string(internal));
                    assert(parsed.OutputResolution() == std::to_string(output * 16 / 9) + "x" + std::to_string(output));
                    assert(std::string(parsed.PresentMode()) == (mode == 2 || mode == 3 ? "Immediate" : "Mailbox"));
                }
            }
        }
    }
    // Old prepared generations retain exactly their old timing and graphics.
    // Their next canonical serialization is v2, with both new patches off.
    for (int mode : {0, 1, 2}) for (int internal : {540, 720, 900, 1080})
        for (int output : {720, 1080}) for (bool blur : {false, true}) {
        const std::string legacy = "android-patches-v1\nframe_mode=" + std::to_string(mode) +
                "\ninternal_height=" + std::to_string(internal) + "\noutput_height=" + std::to_string(output) +
                "\ndisable_motion_blur=" + (blur ? "1\n" : "0\n");
        Options migrated;
        assert(Parse(legacy, migrated));
        assert(migrated.Key() == (Options{mode, internal, output, blur}.Key()));
        assert(migrated.variable_fps_limit == 60 && !migrated.disable_photomode_processing && !migrated.free_photomode_camera);
        assert(migrated.FrameLimit() == (mode == 2 ? 1000 : mode == 1 ? 60 : 30));
        Options roundtrip;
        assert(Parse(migrated.Key(), roundtrip) && migrated.Key() == roundtrip.Key());
    }
    const auto key = Options{}.Key();
    for (int mask = 0; mask <= 31; ++mask) {
        Options selected;
        selected.graphics_patches = mask;
        Options read;
        assert(Parse(selected.Key(), read) && read.graphics_patches == mask);
        assert(selected.Key().starts_with(mask > 7 ? "android-patches-v4\n" :
                                          mask ? "android-patches-v3\n" : "android-patches-v2\n"));
    }
    Options parsed{1, 540, 720, true};
    const auto unchanged = parsed.Key();
    for (const auto& bad : {std::string(), key.substr(0, key.size() - 1), key + "frame_mode=2\n",
                           std::string("x") + key, Options{4, 1080, 1080, false}.Key(),
                           Options{-1, 1080, 1080, false}.Key(), Options{0, 800, 1080, false}.Key(),
                           Options{0, 1080, 1440, false}.Key(), Options{3, 1080, 1080, false, 0}.Key(),
                           Options{3, 1080, 1080, false, 30}.Key(), Options{3, 1080, 1080, false, 1000}.Key(),
                           Options{0, 1080, 1080, false, 60, false, false, 32}.Key(),
                           key + "graphics_patches=7\n",
                           std::string("android-patches-v1\nframe_mode=3\ninternal_height=1080\noutput_height=1080\ndisable_motion_blur=0\n"),
                           std::string(257, '0')}) {
        assert(!Parse(bad, parsed));
        assert(parsed.Key() == unchanged);
    }
    for (const char* wrong : {"frame_mode=+0", "frame_mode=00", "frame_mode=0garbage",
                              "frame_mode=2147483648", "frame_mode="}) {
        std::string bad = key;
        bad.replace(bad.find("frame_mode=0"), std::string("frame_mode=0").size(), wrong);
        assert(!Parse(bad, parsed));
        assert(parsed.Key() == unchanged);
    }
    for (const auto& name : {"disable_motion_blur", "disable_photomode_processing", "free_photomode_camera"}) {
        const std::string field = std::string(name) + "=0";
        for (const auto& value : {"2", "-1", "00", "+0", "1junk"}) {
            std::string bad = key;
            bad.replace(bad.find(field), field.size(), std::string(name) + "=" + value);
            assert(!Parse(bad, parsed) && parsed.Key() == unchanged);
        }
    }
    std::puts("PASS: v1/v2 migration, canonical graphics identities and matching fixed/variable/unlocked caps");
}
