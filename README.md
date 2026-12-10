# Driveclub — Daedalus Android · Bionic

Android port of **Driveclub (PS4), version 1.28**, featuring a **native Android/Bionic runtime**, **local ARM64 AOT recompilation** and **Vulkan rendering**.

**Version 0.1.0 · build 103 (ARM64 AOT)**

[Downloads / Releases](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/releases) · [Release source](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/tree/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329) · [Android development branch](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/tree/android-balanced-perf) · [Release notes](RELEASE_NOTES.md)

**English** | [Português (Brasil)](README.pt-BR.md)

Maintained by **[erickmendes22](https://github.com/erickmendes22) — [Daedalus Emulator](https://www.youtube.com/@daedalusemulator)**, based on the original [OverkillLabs3/driveclub-recomp](https://github.com/OverkillLabs3/driveclub-recomp) project for Windows and Linux.

## Native Android runtime

The original game's x86-64 code is recompiled locally into ARM64 ahead of time (AOT), replacing FEX as the default CPU backend. The launcher prepares the executable and modules on your device, applies the selected compatible patches, compiles the native code, validates it and reuses compatible compilation cache entries. Large game archives remain in the selected installation. The PS4 system services are reimplemented in the runtime and the shadPS4-based renderer translates graphics commands to Vulkan.

This is an independent Android adaptation, not a remote streaming service or a general PS4 emulator. No game files or precompiled game image are distributed.

## Features

- **Driveclub-themed launcher and in-game menu**, with adjustable screen framing, automatic local preparation and an optional direct-launch setting.
- **Local ARM64 AOT** with compilation progress, resumable compatible cache entries and validation of the generated native code.
- **Vulkan driver selection:** bundled Turnip Gen8 V39-patched for compatible Adreno GPUs, system Vulkan and custom driver ZIP import, with driver validation and removal.
- **FSR 3.1** temporal reconstruction: Native AA, Quality, Balanced and Performance, plus a disabled mode using the manual internal resolution. GSR 2 has been removed.
- **Resolution settings:** manual internal 540p, 720p, 900p or 1080p and game output at 720p or 1080p. Temporal upscale presets calculate their own internal dimensions.
- **Frame timing:** original 30 FPS, fixed 60 FPS, unlocked and variable timing with 40/45/60/90/120 FPS limits. High limits are experimental.
- **Graphics patches:** shadows, reflections (including SSR), post-processing, distant geometry and photo mode; options are applied to the local preparation as appropriate.
- **Performance optimizations:** Vulkan command recording, synchronization, shader and texture-cache handling; optional VRS 2×2 on compatible Adreno devices, ADPF performance hints and recording-thread affinity.
- **Racing controls:** on-screen steering wheel, directional steering or tilt steering; adjustable size, visibility and steering sensitivity, editable wheel position, analog throttle/brake and physical controller support.
- **Performance HUD:** Compact, Detailed or Hidden; measured FPS and frame time, CPU/GPU utilization and RAM usage in Detailed mode. Unavailable readings are marked; GPU utilization may be estimated.
- **Game management:** select an already extracted game folder (including merged updates), install supported PKGs, apply updates, import/export save backups and export persistent logs and graphics captures.
- **One language setting** for the launcher and game, including Automatic and 21 game language selections.

## FSR 3.1 presets

| Preset | Input at 720p output | Input at 1080p output |
| --- | --- | --- |
| Disabled | Manual internal resolution | Manual internal resolution |
| Native AA | Manual internal resolution | Manual internal resolution |
| Quality | 856 × 480 | 1280 × 720 |
| Balanced | 752 × 424 | 1128 × 632 |
| Performance | 640 × 360 | 960 × 544 |

The dimensions above follow the render-size alignment in the [Android FSR tests](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/tests/test_fsr_render_size.py). Native AA reconstructs at the render resolution; it is not a temporal upscale preset. The FSR path preserves the motion-blur/depth-of-field passes needed for temporal reconstruction. The incompatible patch that removes those passes is disabled while FSR is selected. Resolution and patch changes may require preparing the game again.

## Languages

Japanese, English (US and UK), French, Spanish (Spain and Latin America), German, Italian, Dutch, Portuguese (Brazil and Portugal), Russian, Korean, Traditional and Simplified Chinese, Finnish, Swedish, Danish, Norwegian, Polish and Turkish.

**Automatic** follows the Android language, with English as the fallback for unsupported system languages. The same selection applies to the guest game at its next start. Game text availability depends on the installed game data; if the requested language is missing, the runtime tries compatible alternatives. Build 103 expands the main interface translations; some secondary strings still use English or retain their existing translations. Translation coverage is not yet complete in every language.

## Requirements

- **Android 11 or newer** (API 30).
- **ARM64 (arm64-v8a)** device supporting the runtime's ARMv8.2 compilation profile.
- **4 KB system memory pages** for the current Android renderer.
- A compatible Vulkan GPU and driver. The bundled Turnip driver is intended for supported Adreno devices; compatibility depends on the actual GPU, driver and Android version.
- Your own extracted **Driveclub 1.28** game files or compatible local PKGs. The installer supports CUSA00003 and CUSA00093 and supported complete FPKG layouts; not every PKG format or regional executable has been validated.

Performance and stability depend on the device, driver, resolution and game content. FPS options are targets, not guaranteed results. The Android build is experimental; desktop-only features, online modes and other upstream capabilities should not be assumed to work on Android.

## Getting started

1. Download the signed ARM64 APK from the [Releases](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/releases) page when available. CI artifacts in Actions are not necessarily signed with the original release key.
2. Open the launcher and select your extracted game folder or install the game through **Install base game PKG**.
3. Ensure the installed executable is version **1.28**. Use **Update game via PKG** or select the existing update folder if necessary. A folder already containing the updated game can be used directly.
4. Choose a compatible driver, graphics settings and controls under **System**.
5. Tap **Play** and let the app prepare and compile the game locally. Compatible cached native code can be reused on subsequent starts.
6. Use the in-game menu for controls, HUD, screen framing, graphics diagnostics and returning to the garage.

Export saves before uninstalling. To update in place, install a newer APK signed with the same original certificate. Save backups and logs are available in **System**.

## Credits

- **[erickmendes22](https://github.com/erickmendes22) / [Daedalus Emulator](https://www.youtube.com/@daedalusemulator)** — Android fork, integration, launcher, controls, performance work and maintenance.
- **[OverkillLabs3/driveclub-recomp](https://github.com/OverkillLabs3/driveclub-recomp)** and its contributors — original Driveclub native PC port, runtime, game-specific implementation and artwork used by the launcher.
- **[shadPS4](https://github.com/shadps4-emu/shadPS4)** and its contributors — graphics translation, shader recompilation and Vulkan renderer foundations.
- **[ducvd89/Bloodborne-Android](https://github.com/ducvd89/Bloodborne-Android)** — Android/Bionic runtime and ARM64 backend foundations.
- **[ducvd89/Bloodborne-android-rebuild-tool](https://github.com/ducvd89/Bloodborne-android-rebuild-tool/tree/6ebb33b0c729a3942fddaa03965360c699d7d900)** — original ARM64 AOT compiler; this port uses the pinned compiler variant and link inputs adapted in [The Last of Us Remastered Android](https://github.com/erickmendes22/tlou-remastered-android/tree/95e133397cc8efbcbf55ac947dd517f4afe5bd11/android/aot).
- **[Daedalus GoW III](https://github.com/erickmendes22/gow3_android_daedalus_fork)** — reference for the local AOT compilation profile and Bionic PKG integration.
- **[videobitva/orbis](https://github.com/videobitva/orbis/tree/13f1294a87a53d54f82feec56acbfd03f50667a9)** — Orbis PKG/PFS parsers.
- **[bylaws/libadrenotools](https://github.com/bylaws/libadrenotools)** and **[liblinkernsbypass](https://github.com/bylaws/liblinkernsbypass)** — custom Vulkan driver loading.
- **[StevenMXZ / Adreno-Tools-Drivers](https://github.com/StevenMXZ/Adreno-Tools-Drivers/releases/tag/v39)** and **[Mesa / Turnip](https://gitlab.freedesktop.org/mesa/mesa)** — bundled Turnip Gen8 V39-patched and its upstream driver foundations.
- **[AMD FidelityFX](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK)** — FSR technology.
- **Kravickas, TonySSS, ZipperedRain, kalaposfos, squidbus, illusion and u/Charlie_Muggins** — community Driveclub patches, as credited by the original project.
- **[FEX-Emu](https://github.com/FEX-Emu/FEX)** — historical CPU translation backend used by earlier Android development; AOT is the default in this release.
- **[SDL3](https://github.com/libsdl-org/SDL)**, **[FFmpeg](https://ffmpeg.org)**, Vulkan Memory Allocator and other upstream libraries — supporting components.

See the [AOT source provenance](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/docs/android-aot.md), [PKG/PFS provenance](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/android/pkg/vendor/SOURCE.md), [driver source notices](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/android/third_party/turnip-gen8-v39-patched/NOTICE.txt) and [Android Vulkan loader provenance](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/android/third_party/adrenotools/UPSTREAM.md) for the pinned revisions and notices.

## Support and development

**YouTube:** [@daedalusemulator](https://www.youtube.com/@daedalusemulator)  
**Issues:** [GitHub Issues](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/issues)

When reporting an issue, include the Android version, device/GPU, selected driver, game version, build number, graphics settings and exported logs. For a visual defect, also include the graphics diagnostic capture if available.

[Android AOT build documentation](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/docs/android-aot.md) · [Build 103 CI verification](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/48463705531) · [Original desktop documentation](README.pc.md)

## License

**GNU GPL v2 or later** for the original project; see [LICENSE](LICENSE). Components derived from other projects retain their applicable licenses, including the GPL-3.0-or-later AOT compiler and the separately licensed drivers and libraries. See the [third-party notices](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/blob/1d1ab4c541e59cfedd56e2ebd6ac465c98c41329/packaging/release/THIRD_PARTY_NOTICES.txt) and component source/license links above.

No game files are included. Driveclub is a trademark and copyrighted work of its respective owners. This project is not affiliated with or endorsed by Sony Interactive Entertainment or Evolution Studios.
