# Driveclub — Daedalus Android v0.1.0 (Build 103)

This release introduces the Android/Bionic port of Driveclub 1.28 with local ARM64 AOT recompilation and native Vulkan rendering.

### What's New

- **Native ARM64 AOT:** On-device recompilation, automatic game preparation and reuse of compatible compiled code, replacing FEX as the default backend.
- **Graphics & Performance:** FSR 3.1 with Native AA, Quality, Balanced and Performance presets, manual resolution without upscaling, 720p/1080p output, configurable frame timing and optional graphics patches.
- **Rendering:** Removed GSR 2 and migrated previous selections to equivalent FSR 3.1 presets. Preserved the required temporal effects passes.
- **Vulkan Drivers:** Bundled Turnip Gen8 V39-patched, system Vulkan and validated custom driver ZIP import.
- **Controls:** Driveclub-themed racing controls with steering wheel, arrows or tilt, adjustable wheel position, sensitivity, visibility and physical controller support.
- **Interface & HUD:** Themed launcher and in-game menu, configurable performance HUD with FPS, frame time, CPU/GPU utilization and RAM usage.
- **Languages:** Unified app and game language selection, 21 language options plus Automatic, and expanded interface translations.
- **Game Management:** Game-folder selection, compatible PKG installation and updates, save backup/restore, persistent logs and graphics diagnostics.

### Requirements

Android 11+, ARM64 (ARMv8.2-compatible), 4 KB memory pages, compatible Vulkan GPU and your own Driveclub 1.28 game files.

**Note:** This is an experimental Android release. Performance and game compatibility vary by device and driver. Some translations are still incomplete. GPU utilization may be estimated when a direct measurement is unavailable. Build 103 reuses the verified native libraries and assets from build 102 without rebuilding the runtime; on-device validation remains necessary.

### Credits & References

**Android fork:** [erickmendes22](https://github.com/erickmendes22) / [Daedalus Emulator](https://www.youtube.com/@daedalusemulator).

**Based on:** [OverkillLabs3/driveclub-recomp](https://github.com/OverkillLabs3/driveclub-recomp), with credits to all original contributors.

**Upstream projects:** [shadPS4](https://github.com/shadps4-emu/shadPS4) · [Bloodborne-Android](https://github.com/ducvd89/Bloodborne-Android) · [Bloodborne Android Rebuild Tool](https://github.com/ducvd89/Bloodborne-android-rebuild-tool) · [Daedalus GoW III](https://github.com/erickmendes22/gow3_android_daedalus_fork) · [The Last of Us Remastered Android](https://github.com/erickmendes22/tlou-remastered-android) · [Orbis](https://github.com/videobitva/orbis) · [libadrenotools](https://github.com/bylaws/libadrenotools) · [StevenMXZ / Turnip](https://github.com/StevenMXZ/Adreno-Tools-Drivers/releases/tag/v39) · [AMD FidelityFX](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK).

**Community patches:** Kravickas, TonySSS, ZipperedRain, kalaposfos, squidbus, illusion and u/Charlie_Muggins.

[Release source](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/tree/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329) · [Full credits and documentation](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-#credits)
