#include "../android/src/main/cpp/performance_options.h"
#include <cassert>
#include <cstdio>

int main() {
    using AndroidPerformance::Options;
    using AndroidPerformance::Parse;
    // Every selectable combination has one canonical generation identity and
    // an explicit pacing cap. No value silently falls back to a different mode.
    for (int mode : {0, 1, 2}) {
        for (int internal : {540, 720, 900, 1080}) {
            for (int output : {720, 1080}) {
                for (bool blur : {false, true}) {
                    const Options selected{mode, internal, output, blur};
                    Options parsed;
                    assert(Parse(selected.Key(), parsed));
                    assert(parsed.Key() == selected.Key());
                    assert(parsed.FixedResolution() == (internal != 1080 || output != 1080));
                    assert(parsed.FrameLimit() == (mode == 2 ? 1000 : mode == 1 ? 60 : 30));
                    assert(parsed.RenderResolution() == std::to_string(internal * 16 / 9) + "x" + std::to_string(internal));
                    assert(parsed.OutputResolution() == std::to_string(output * 16 / 9) + "x" + std::to_string(output));
                    assert(std::string(parsed.PresentMode()) == (mode == 2 ? "Immediate" : "Mailbox"));
                }
            }
        }
    }
    const auto key = Options{}.Key();
    Options parsed{1, 540, 720, true};
    const auto unchanged = parsed.Key();
    for (const auto& bad : {std::string(), key.substr(0, key.size() - 1), key + "frame_mode=2\n",
                           std::string("x") + key, Options{3, 1080, 1080, false}.Key(),
                           Options{-1, 1080, 1080, false}.Key(), Options{0, 800, 1080, false}.Key(),
                           Options{0, 1080, 1440, false}.Key(), std::string(257, '0')}) {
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
    std::string bad = key;
    bad.replace(bad.find("disable_motion_blur=0"), std::string("disable_motion_blur=0").size(),
                "disable_motion_blur=2");
    assert(!Parse(bad, parsed));
    std::puts("PASS: canonical Android patch identity and matching 30/60/unlocked pacing");
}
