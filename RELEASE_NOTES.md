# Driveclub — Daedalus Android v0.1.0

First public release of the Android port of **Driveclub (PS4), version 1.28**, featuring a native Android/Bionic runtime, local ARM64 AOT recompilation and Vulkan rendering.

### Features

- **ARM64 AOT:** Local recompilation of the original game code, automatic game preparation and reusable compilation cache.
- **Graphics:** FSR 3.1 with Native AA, Quality, Balanced and Performance presets, manual internal resolutions from 540p to 1080p, and 720p or 1080p output.
- **Frame Rate:** Original 30 FPS, fixed 60 FPS, unlocked mode and variable frame rate with adjustable limits.
- **Graphics Patches:** Optional adjustments for shadows, reflections, post-processing, distant geometry and photo mode.
- **Performance:** CPU and GPU optimizations, Vulkan shader and texture caching, optional VRS and Android performance hints (ADPF) on compatible devices.
- **Vulkan Drivers:** Bundled Turnip Gen8 V39-patched, system Vulkan driver selection and custom driver ZIP support.
- **Racing Controls:** On-screen steering wheel, directional buttons or tilt steering, adjustable wheel position, size, opacity and sensitivity, analog acceleration and braking, and physical controller support.
- **Performance HUD:** Compact, Detailed and Hidden modes, with FPS, frame time, CPU/GPU utilization and RAM usage.
- **Interface:** Driveclub-themed launcher, in-game menu, adjustable screen framing and optional direct launch.
- **Languages:** Unified app and game language selection with 21 language options and Automatic mode.
- **Game Management:** Local game-folder selection, compatible PKG installation and updates, save backup and restore, persistent logs and graphics diagnostics.

### Requirements

- Android 11 or newer.
- ARM64 device with ARMv8.2 support and 4 KB memory pages.
- Compatible Vulkan GPU and driver.
- Your own Driveclub game files, updated to version 1.28.

**Note:** This is an experimental release. Performance and compatibility depend on your device, driver and settings. High frame rate modes are experimental, GPU utilization may be estimated, and some interface translations are incomplete. No game files are included.

### Credits & References

**Android fork:** [erickmendes22](https://github.com/erickmendes22) / [Daedalus Emulator](https://www.youtube.com/@daedalusemulator).

**Based on:** [OverkillLabs3/driveclub-recomp](https://github.com/OverkillLabs3/driveclub-recomp), with credits to all original contributors.

**Upstream projects:** [shadPS4](https://github.com/shadps4-emu/shadPS4) · [Bloodborne-Android](https://github.com/ducvd89/Bloodborne-Android) · [Bloodborne Android Rebuild Tool](https://github.com/ducvd89/Bloodborne-android-rebuild-tool) · [Daedalus GoW III](https://github.com/erickmendes22/gow3_android_daedalus_fork) · [The Last of Us Remastered Android](https://github.com/erickmendes22/tlou-remastered-android) · [Orbis](https://github.com/videobitva/orbis) · [libadrenotools](https://github.com/bylaws/libadrenotools) · [StevenMXZ / Turnip](https://github.com/StevenMXZ/Adreno-Tools-Drivers/releases/tag/v39) · [AMD FidelityFX](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK).

**Community patches:** Kravickas, TonySSS, ZipperedRain, kalaposfos, squidbus, illusion and u/Charlie_Muggins.

[Release source](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/tree/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329) · [Full credits and documentation](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-#credits)
