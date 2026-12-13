# Building

The game runtime and the launcher are built on Windows with the MSYS2 CLANG64 toolchain. Everything else
the code needs is in this repository (`gpu/third_party/`, `third_party/`).

## Toolchain

Install MSYS2 and, from the CLANG64 shell, the build packages once:

    pacman -S --needed mingw-w64-clang-x86_64-{clang,cmake,ninja,pkgconf,vulkan-headers,vulkan-loader,\
    vulkan-memory-allocator,fmt,boost,robin-map,xxhash,sdl3,zydis,ffmpeg,protobuf,nlohmann-json,\
    openssl,zlib,miniupnpc}

## Game runtime

    bash build.sh

This produces `out/DriveClubGame.exe` without diagnostic capture/profiling code.
For a separate diagnostic executable, use `BB_DIAGNOSTICS=ON bash build.sh`; see
[Runtime diagnostics builds](docs/runtime-diagnostics.md).

## Release

    bash packaging/package.sh 1.0

This builds the runtime and the launcher, copies the runtime libraries next to them and writes
`release/driveclub-recomp-1.0-win64.zip`. The zip needs nothing installed on the player's machine.

## CI

The Linux workflow needs no MSYS2 on the developer's machine and can be started with
**Run workflow** (`workflow_dispatch`).

- `.github/workflows/appimage.yml` (`ubuntu-24.04`) builds the native Linux runtime with
  `build-linux.sh` (which compiles `src/runtime*.c`) and runs `tools/font_cjk_fallback_test.c`.
  This is the fast compile/regression gate for the HLE sources.

`DriveClubGame.exe` is a WIN32-only CMake target that links `onecore`, `bcrypt` and `ws2_32`,
so a native Linux runner cannot produce it; build it locally with `bash build.sh` as described
in [Game runtime](#game-runtime).

### CJK font fallback

`src/runtime_font_fallback.inc` resolves a glyph missing from the game's primary font against a
shared CJK face. The face is loaded once, on the first missing glyph, from the first of:

1. `BB_FONT_CJK_FALLBACK` — an absolute host path or a `/app0/...` guest path; `0` or `off`
   disables the fallback.
2. `/app0/newui/fonts/tradchinese-dfheistdw7-gb.ttf` and the other CJK faces in `newui/fonts`,
   resolved through the game's path translator (so a `mods/` copy is picked up).
3. `mods/newui/fonts/...` or `newui/fonts/...` relative to the working directory, for when the
   guest-side miss cache has already marked `/app0/newui/fonts` as absent.

Run the regression test from the repository root (no game files needed):

    cc -O2 -pthread -I. -Isrc tools/font_cjk_fallback_test.c -lm -o out/font_cjk_fallback_test
    out/font_cjk_fallback_test
    BB_TEST_CJK_FONT=/path/to/a-cjk.ttf out/font_cjk_fallback_test

## Linux (x86_64)

The Linux support comes from the upstream ARM Linux branch
([seregasmith/ARM_linux_driveclub-recomp](https://github.com/seregasmith/ARM_linux_driveclub-recomp),
branch `arm_linux`), which runs the game natively on ARM64 through FEXCore. On x86_64 the game's
code runs on the host CPU: `src/guest_cpu.h` resolves to plain calls in `src/runtime_cpu.c`, and
no FEX library is built. CMake builds `libbbgpu.so`; the loader/HLE runtime is compiled from
`src/` (`src/compat_win.c` is Windows-only). The Win32/WPF launcher is not part of the Linux
build; `driveclub-prepare` (from `tools/prepare_cli.cpp`, using the portable
`launcher/prepare.cpp`) prepares the game dumps, and the AppImage's `AppRun` starts the runtime
with the prepared files.

### Dependencies

Ubuntu 24.04 or newer:

    sudo apt install build-essential clang cmake ninja-build pkg-config curl ca-certificates \
      libvulkan-dev libfmt-dev libboost-dev libxxhash-dev libzydis-dev \
      libprotobuf-dev protobuf-compiler nlohmann-json3-dev \
      libssl-dev zlib1g-dev libpng-dev libminiupnpc-dev \
      glslang-tools libx11-dev libxext-dev libxrandr-dev libxi-dev \
      libxcursor-dev libxfixes-dev libxinerama-dev libxss-dev libxtst-dev \
      libasound2-dev libpulse-dev libpipewire-0.3-dev \
      libxkbcommon-dev libudev-dev libdrm-dev \
      nasm squashfs-tools

Ubuntu 24.04 has no `libsdl3-dev` or `libtsl-robin-map-dev`, and its Vulkan headers are older
than the video core (`VK_KHR_maintenance8`, `VK_EXT_robustness2`). The AppImage dependency
script builds SDL3 (with ALSA/PulseAudio/PipeWire) and a minimal FFmpeg, and installs the
Vulkan headers, robin-map and the Vulkan Memory Allocator header under `out/deps`:

    bash packaging/appimage/fetch-deps.sh

On a distribution that packages SDL3, FFmpeg, the newer Vulkan headers, robin-map and the
Vulkan Memory Allocator header, that step can be skipped; `build-linux.sh` and CMake pick up
whatever `pkg-config` and the CMake package registry find.

### Runtime

    bash build-linux.sh

This produces `out/driveclub-probe`, `out/gpu/libbbgpu.so`, `out/driveclub-prepare` and
`out/driveclub-launcher`. The launcher is the native Linux equivalent of the Windows launcher
(SDL3 + the ImGui already in `gpu/third_party`): it picks the game folders, edits the recomp
settings and patches, prepares the game and starts it. For the AppImage it is the default
entry point; run it directly with `out/driveclub-launcher`, or prepare the dumps headlessly
and start the runtime from a directory that holds `trophies.tsv` (the runtime reads it from
the working directory):

    mkdir -p data
    cp packaging/release/trophies.tsv .
    out/driveclub-prepare --update /path/to/update --base /path/to/base \
      --work data --patches patches/DriveClub.xml
    out/driveclub-probe data/prep/boot-linked.bin --content-profile data/prep/content.bin \
      --patches data/prep/patches.bin --app0 /path/to/update --app0-base /path/to/base \
      --user data/user --mods data/mods --stub-unresolved --timeout 0

The launcher writes the runtime's `BB_*` environment variables (and `camera.ini`,
`picture.ini`, `driveclub.ini`, `patches_enabled.txt`) from its settings and saves them in
`DRIVECLUB_DATA_DIR` (the AppImage uses `data/` beside itself when that folder is writable,
otherwise `~/.local/share/driveclub-recomp`); they are the same options documented in the
README.
`BB_RESTART_COMMAND` lets the in-game settings restart the runtime (the AppImage sets it to
the AppImage itself with `--play`).

### AppImage

    bash packaging/appimage/build-appimage.sh 0.4.0

This builds the runtime and the native Linux launcher (unless `SKIP_BUILD=1`), stages an
AppDir and writes `release/driveclub-recomp-0.4.0-x86_64.AppImage` and its `.sha256`. Running
the AppImage without arguments opens the launcher; `--play` skips it. The launcher keeps its
data in `data/` beside the AppImage when that folder is writable, like the Windows build, and
otherwise in `~/.local/share/driveclub-recomp`. DATA FOLDER > Change... selects another
folder (moving or copying the existing data); the choice is saved in `data-path` beside the
AppImage (or in the XDG config directory for a read-only install). `DRIVECLUB_DATA_DIR`
overrides it; `DRIVECLUB_PORTABLE=1` or a `portable` marker selects `data/` when no folder has
been chosen. It needs
`squashfs-tools` and network access once for the AppImage type-2 runtime (kept in
`out/appimage/`). Useful variables:
`APPIMAGE_COMP` (default `zstd`), `APPIMAGE_ZSTD_LEVEL` (15), `APPIMAGE_BLOCK` (128K) and
`APPIMAGE_RUNTIME` for an already downloaded runtime.

The package bundles SDL3, the minimal FFmpeg, fmt, protobuf, zydis, libpng, the launcher's
ImGui code, its bundled interface font and the C++ runtime. glibc, the Vulkan
loader/ICD/driver, the X11 stack (through XWayland on Wayland desktops), the font stack and the
audio backends stay the host's (bundling them breaks the driver and the desktop). It is built on
Ubuntu 24.04, so it needs glibc 2.39 or newer on the player's machine.

`.github/workflows/appimage.yml` builds the AppImage on `ubuntu-24.04` for tag pushes
(`v*`), manual runs and pull requests that touch the pipeline, extracts the built AppImage and
smoke-tests it (`--version`, `--selftest`, `--help`), failing on unresolved shared libraries,
and uploads it as an artifact.

## Finding a stall

These switches show where the frame time goes. They are off unless set, and cost nothing when off. Set them
in the environment of `DriveClub.exe --play`; with `BB_BENCHMARK` (see the README) the race is the same every
time.

- `BB_FRAME_STATS=1`: every 5 seconds the log gets the flip rate and frame-time spread, where the GPU command
  thread waited, the guest reads of GPU-written data (offloaded, early copies made and used), the faults
  emulated and declined, and the label waits.
- `BB_FRAME_LOG=<file>`: one line per flip, the wall-clock time and the interval since the previous flip (ms).
  For the 1% and 0.1% lows and the spikes.
- `BB_FRAME_TRACE=<file>`: one line per flip with where that frame's time went. The columns are named in the
  first line: the PrepareFrame and frames-ahead waits, GPU thread idle time, the submission lock, read faults
  (count, total, the worst thread), write faults, the present, shader compiles, texture evictions, uploads and
  draws.
- `BB_READBACK_LOG=<file>`: one line per guest read that downloads GPU-written data: the faulting instruction
  and address, how long the read waited for the GPU thread, for the submission that wrote the data and for
  the copy, and the shader or copy that wrote it.

A frame that misses its slot shows in the frame log as a long interval. Its line in the frame trace says whether
the time went to read faults (the readback log then names the instruction and the writer), shader compiles,
evictions or the GPU.

## Seamless cubemap filtering

Native Vulkan cube-array sampling is enabled automatically for eligible read-only,
floating-point cubemap resources. This corrects reflection seams caused by filtering each
cube face independently as a 2D-array layer. No environment variable or launch option is
required.

The initial implementation handles normalized explicit-LOD samples (including level 0).
Storage, depth, integer, offset, gather, derivative and mixed/raw uses retain the array path,
as do samplers that disable cube wrapping. The GPU must support `imageCubeArray`; eligible
views must contain complete aligned cube faces. The shader/pipeline cache versions invalidate
older translated shaders and resource layouts, including the earlier opt-in variants.

### Regression checks (MSYS2 CLANG64, from the repository root)

Build the runtime normally with `bash build.sh`, then run:

```sh
clang++ -O2 -std=c++20 tools/native_cube_coords_test.cpp -o out/native_cube_coords_test.exe
out/native_cube_coords_test.exe
clang++ -O2 -std=c++20 -Igpu/third_party/sirit/include \
  -Igpu/third_party/sirit/externals/SPIRV-Headers/include \
  tools/native_cube_shader_test.cpp out/gpu/third_party/sirit/src/libsirit.a \
  -lfmt -o out/native_cube_shader_test.exe
out/native_cube_shader_test.exe out/native_cube_test.spv
spirv-val --target-env vulkan1.1 out/native_cube_test.spv
```

The coordinate test evaluates the production emitter helper against independent cube-face
bases at centers, edges, corners and multiple array indices (2,430 cases). The shader test
uses the same helper in a compute shader with both 2D-array and cube-array sampling, then
validates the generated SPIR-V. These checks require no game files or captured resources.

## Faster release build (profile-guided)

The player release is built with link-time optimization and a recorded profile (`pgo/default.profdata`): `packaging/package.sh` does this by itself when the profile is there. To build it by hand: `BB_PGO=use BB_LTO=ON bash build.sh`. The default `bash build.sh` stays the quick build.

To record a new profile after the code has changed a lot: build with `BB_PGO=generate BB_LTO=ON`, run the game's benchmark and a race or two with your usual settings (the profile is written every 30 seconds into `pgo/`), then merge the `.profraw` files with `llvm-profdata merge -output=pgo/default.profdata pgo/*.profraw`.

## Android ARM64 (Bionic and FEX)

The Android 0.14 target integrates the local preparer, Driveclub loader/HLE, FEXCore,
the existing shadPS4-based renderer, local FPKG installation, Vulkan driver selection
and ZIP import, and analogue touch controls. It targets `arm64-v8a`, Android 11/API 30
or later, using Bionic throughout. It includes the bundled Turnip v27.0.0-R3
driver, performance settings and a HUD driven by real Vulkan presentation events.
Per-version package audits, native execution and Android integration results are
recorded below.

The supplied 0.9 screenshot confirms an actual race on Android 16 / Adreno 840,
with rectangular rendering corruption and a reported non-updating Android FPS HUD.
The subsequent 0.10 log confirms that game-frame samples reach the FPS counter;
the user reports that scene/texture corruption still persists through 0.13. The
latest diagnostic confirms successful import and use of the experimental GameHub
Turnip 26.3 driver after the 0.13 RUNPATH compatibility change. The user reports
fewer artifacts with that driver, but the scene is still corrupted. Version 0.14
addresses separately reproduced rendering-boundary dependencies and stencil-copy
validity defects, and adds optional variable-FPS and photomode patches. Verification
is recorded below; the visual result during a race still requires a run on the
user's device.

The supplied 0.5 device log confirms local preparation of update 1.28, loading
Turnip Gen8 V39-patched on Adreno 840, creation of the native Vulkan swapchain,
initialization of all seven boot modules and entry into the original game code.
The subsequent 0.6 device log confirms that both displaced heaps now map and
the game continues through resource, physics, audio and UI initialization and
archive reads. It stops at the unresolved `sceKernelSetPrtAperture` import.
Those two device runs did not establish menu or gameplay rendering. The subsequent
0.8 user report confirms entering the game, but not reaching a race. Its log shows
AAudio output and race-resource requests before a fatal AvPlayer thread teardown
exception; the 0.9 work below addresses that observed blocker.

### Build

Use a Linux x86_64 build host with JDK 17 or 21, Android SDK 35, Build Tools 35.0.0,
NDK **29.0.14206865**, and CMake **3.31.6**. The scripts also need Git, a host C/C++
compiler, Ninja, pkg-config, Python 3, curl, tar, make, Perl, unzip and Rustup. The
PKG helper installs and explicitly selects **Rust 1.85.0** with the locked Cargo
dependencies, independently of the host's default Rust version. Install the
Android packages through Android Studio or `sdkmanager`:

    sdkmanager "platforms;android-35" "build-tools;35.0.0" "ndk;29.0.14206865" "cmake;3.31.6"

From the repository root:

    export ANDROID_HOME=/path/to/android-sdk
    export ANDROID_NDK_HOME="$ANDROID_HOME/ndk/29.0.14206865"
    export PATH="$ANDROID_HOME/cmake/3.31.6/bin:$PATH"
    export CMAKE_BUILD_PARALLEL_LEVEL=3
    android/tools/build-fex.sh
    android/tools/fetch-gpu-deps.sh
    bash android/tools/build-pkg.sh --abi arm64-v8a
    python3 android/tools/fetch-turnip.py
    (cd android && ./gradlew assembleDebug)
    python3 android/tools/verify-apk.py android/build/outputs/apk/debug/driveclub-android-debug.apk

`build-fex.sh` builds `out/android-fex/build/libbbcpu.so`. Despite its name,
`fetch-gpu-deps.sh` also cross-compiles the renderer, media and network dependencies
under `out/android-gpu/`; it keeps host shader/protobuf tools separate from Android
libraries. `build-pkg.sh` creates
`out/android-pkg/aarch64-linux-android/release/libdriveclub_pkg_core.a`; CMake links
it into `libdriveclub_pkg.so` through JNI. No extractor executable is launched on
Android. `fetch-turnip.py` verifies the exact upstream ZIP and stages it under
`out/android-driver/assets/`; an offline copy can be supplied with
`--archive /path/to/Turnip_v27.0.0-R3.zip` and undergoes the same checks.
Gradle compiles and packages the launcher, runtime, FEX, installer and driver
loader. No game files are needed to build the APK. Install it with
`cd android && ./gradlew installDebug` or `adb install -r` using the APK path above.

The **Android Bionic FEX runtime** GitHub Actions workflow
(`.github/workflows/android-bootstrap.yml`) can also be started with **Run workflow**.
It builds and audits the APK and archives it as
`driveclub-android-bionic-fex-arm64-debug`.

### Signing APKs for updates

GitHub Actions debug builds use a temporary runner's signing key. Distributed
builds from 0.5 onward are re-signed with one retained private key so later APK
updates can preserve the app's installed packages, saves and settings. Keep the
private `Driveclub-Android-private-signing.zip` backup outside the repository and
reuse that key; never publish its keystore or password in source or CI artifacts.
Its public certificate SHA-256 is
`46068ca7ce4ba21906c06b1b65cbf28ca0dcbbfd16406e67a83c66ecc943eb5b`.

With the backup extracted in a private directory, use the SDK signing tool:

    "$ANDROID_HOME/build-tools/35.0.0/apksigner" sign \
      --ks /private/driveclub-android-release.p12 \
      --ks-key-alias driveclub-android \
      --ks-pass file:/private/store-password.txt \
      --v4-signing-enabled false \
      --out /output/Driveclub-Android-signed.apk /input/driveclub-android-debug.apk
    "$ANDROID_HOME/build-tools/35.0.0/apksigner" verify --verbose --print-certs \
      /output/Driveclub-Android-signed.apk
    python3 android/tools/verify-apk.py /output/Driveclub-Android-signed.apk

The previously distributed 0.4 APK used a different, unavailable debug key. It
cannot be upgraded in place with this key: replacing that version requires a
one-time uninstall, which removes its private app data. Export any needed logs
first. Game folders selected outside the app's private storage are not removed
by that uninstall. Subsequent distributed APKs must retain the new signing key.

### Local preparation and runtime

In **Biblioteca**, select **Pasta do jogo** containing `game000.dat`. A folder
already merged with update 1.28 needs no second selection: the effective update
source is the game folder itself. **Atualização separada (opcional)** supplies
an update-first overlay only when the update lives elsewhere. Folder sources and
locally installed PKGs share the same read-only runtime file API.

The app retains read-only Storage Access Framework (SAF) grants and runs the
shared `launcher/prepare.cpp` preparer on the device. The executable and modules
are staged in a private generation; boot, content and patch files are created
there. No prepared boot image is downloaded or distributed with the APK.
`game000.dat` stays in its selected folder: preparation uses an open descriptor,
and runtime reads/seeks use native descriptors opened through SAF. The provider
must support seekable files; use a local device folder rather than a provider
that exposes only streams.

The last complete generation remains available if preparation fails. Saves and user
data live in the separate private `driveclub/user` directory, outside `local-*`
generations, so replacing a prepared generation does not remove saves.

### Local PKG installation and recovery

Use **Instalar / atualizar por PKG** to inspect a local package and confirm its
title, version, type and required extraction space. The installer accepts
Driveclub **CUSA00093**; the launcher requires update **1.28** for this runtime.
A base PKG may be installed first, followed by its update. The input descriptor
is read directly, and the package is not copied into private storage before
extraction.

Extraction writes a new `.pkg-staging-*` directory under the app's private
`driveclub/installed` root. Cancellation and extraction errors remove only that
staging; the next installation also cleans staging left by a terminated process.
Completed extraction is renamed atomically to a `base-*` or `update-*` generation
before the library selection is published. An update remains a separate overlay
and does not copy the base `game000.dat`.

The previous selection and installed files remain available until the new local
preparation succeeds. **Restaurar seleção anterior** restores that selection if
preparation fails; after success, unused old package generations can be reclaimed.
Cleanup failures are logged and do not turn a published success into a failure.
Saves remain in `driveclub/user` throughout.

The backend parses real FPKG key envelopes, AES-encrypted PFS and PFSC/zlib data
using the vendored `orbis-pkg`/`orbis-pfs` libraries. It supports the public fake
package keysets; it does not supply console-specific retail keys. Unsupported
encryption, delta patches needing a base filesystem, multiple PFS images and
64-bit PFS inode layouts are rejected. Package paths and parser allocation sizes
are bounded, and special files/path traversal are rejected. PFS signature/hash
verification is not provided by this parser; a successful metadata inspection
is not a full-package integrity proof. Files and package offsets above 4 GiB
are supported within the integration's size limits.

### Graphics selection and controls

The ARM64 build defaults to **Turnip v27.0.0-R3**. In **Sistema → Processador
gráfico → Selecionar driver**, select the bundled Turnip, **Driver do sistema** or
an imported driver. **Adicionar driver (.zip)** opens Android's file picker for a
local driver package. After import, inspect the driver details and use **Usar
driver** to validate and save the choice. Importing a package alone does not
activate it. The saved choice applies to the next game launch. **Remover** is
available for imported drivers; removing the selected one restores the default
choice. Files used by a loaded driver remain available until the processes that
loaded it exit. The x86_64 launcher test build uses the system driver and cannot
activate ARM64 custom drivers.

The app bundles the exact `Turnip_v27.0.0-R3.zip` release asset as
`assets/drivers/turnip-27-r3/driver.zip`, verifies its SHA-256, and loads
the `libvulkan_freedreno.so` HAL through the pinned AdrenoTools integration. The
launcher probe and game renderer use the selected loader, including direct Vulkan
calls. A failed activation reports the error and preserves the saved selection,
with an attempted restore of the previous loader. Bundling or importing a driver
does not establish compatibility with a particular GPU or Android version; the
exact bundled asset's ABI note and release metadata remain recorded in its
`NOTICE.txt`.

On-screen racing controls provide analogue steering, separately adjustable
accelerator/brake pedals and simultaneous multitouch. The menu toggle exposes
the controller buttons and menu/navigation controls; switching layouts, losing
focus or cancelling a touch stream releases held inputs. Physical Android
gamepads also feed the pad backend. **Sistema → Controles do jogo → Testar
controle na tela** opens the same controls with live values without starting
the game.

`GameActivity` runs in the dedicated `:runtime` process. Its JNI library enters the
loader, FEX executes the original x86-64 code, and the renderer presents through
`ANativeWindow` and Vulkan. Audio uses AAudio. A native exit or crash is contained in that
process so the garage can be reopened. Android IME dialogs, steering-wheel support,
force feedback and controller vibration are not implemented in this backend.

In **Sistema → Diagnóstico**, **Ver logs** displays the history and **Exportar logs**
saves `driveclub-diagnostico.txt`. The export includes launcher history and the current
and previous native runtime logs. Reopen the app after a crash to export them; Android's
previous-exit reason is included when the OS supplies it.

### Device requirements and limits

Game execution currently requires **4 KiB host pages**. The runtime rejects other
page sizes before entering the loader because renderer memory tracking still uses
4 KiB pages. The native ELF libraries use 16 KiB load alignment, and the downstream
FEX guard-page patch uses the actual host page size; neither establishes renderer
support for a 16 KiB Android kernel.

The real renderer requires **Vulkan 1.3**, an Android presentation surface, and its
required device extensions: `VK_KHR_swapchain`, `VK_KHR_push_descriptor`,
`VK_EXT_vertex_attribute_divisor` and `VK_EXT_robustness2`. The latter must expose
`robustBufferAccess2`, `robustImageAccess2` and `nullDescriptor`. A successful launcher
Vulkan probe alone does not prove that those renderer requirements are satisfied.

### Verification

#### Android 0.15 sparse aliases, shader permutations and scene diagnostics

The supplied 0.14 diagnostic still reports visible corruption on the user's
Android 16 / Adreno 840 device. Both retained native sessions use the imported
GameHub Turnip 26.3 driver. D32/D32S8 and CubeLOD synthetic tests pass in both
the 0.13 and 0.14 logs; these are not new evidence of a visually correct race.
The old specialization memo report did not count how many hits were checked,
and the first eight rendering-boundary messages were all consumed by boot's
color-only passes.

Version code 15 / version name 0.15 addresses additional reproducible defects:

- **Sparse buffer dependencies:** migrated arenas retain different `VkBuffer`
  handles backed by the same guest bytes. Hazard tracking now uses their shared
  guest address range. Independent ordinary buffers keep separate identities.
- **Overlapping copies:** the renderer detects intersection of any source and
  any destination, including different sparse aliases and different copy
  regions. It snapshots all sources before writing destinations. Temporary
  storage holds only the packed copy bytes, not the gaps between distant ranges.
  Overlapping destinations are ordered, and the HLE multicopy optimization uses
  the same safe path when necessary. Vulkan forbids source/destination memory
  overlap within one [buffer-copy command](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdCopyBuffer.html).
- **Raw address reads:** BDA page-table reads, fault bitmap atomics and shader
  reads of resident guest ranges now participate in dependency tracking. Later
  uploads wait for prior shader reads. Resident ranges are split at arena and
  `u32` boundaries, including a range of exactly 4 GiB.
- **Shader permutations:** buffer lane addressing and coherent writes are part
  of specialization identity. Cache hits advance past every descriptor consumed
  by dynamic mip arrays. Preloaded pipeline layouts retain the mip counts of
  the selected permutation instead of consulting a different permutation's
  shared metadata. Shader generation 87 / metadata version 11 invalidate the
  older cache automatically.
- **Defensive memo checks:** Android samples the first hit and one in 1,024 per
  program. A mismatch uses the full lookup immediately and disables only that
  program's memo. Logs report the actual checks and mismatch count.
- **Scene evidence:** depth/stencil rendering boundaries have their own bounded
  log allowance. Lighting-list writer/reader records identify actual bindings,
  dimensions and sizes. Up to two completed GPU samples per scene-sized
  dimension (12 dimensions maximum, 1 MiB maximum per sample) report hashes and
  tile counts. Copies read the effective buffer, including a host replacement;
  deferred callbacks own their staging memory and do not retain the rasterizer.
  `BB_LIGHTING_DIAGNOSTICS=0` disables these optional samples.

The local regressions execute the production methods with controlled command
transport: buffer tracking/copies pass 143 cases; specialization and memo policy
pass 25 checks; actual memo lookup blocks pass seven cases in each checked mode;
preload/layout loops pass 36 checks. The 0.14 methods fail the corresponding
negative controls. DMA range preparation and bounded lighting readback ownership
also pass. Existing rendering-boundary and image/stencil regressions remain at
1,652/1,652 and 23,988/23,988 checks.

`tests/test_buffer_aliasing_vulkan.cpp` runs the extracted production methods
against real Vulkan buffers bound to shared `VkDeviceMemory`, checking bytes,
untouched padding and emitted dependencies. It models sparse-arena metadata
with ordinary aliases because a software driver need not support sparse
residency. It does not claim to test `vkQueueBindSparse`. Syncval's documented
aliasing/sparse limitations mean a clean validation log alone is insufficient;
the test also asserts the production tracker's decisions and GPU output.
Its invalid overlap controls are recorded for validation and never submitted.
The CI workflow runs this test with Lavapipe and the pinned validation layer.

Full ARM64, Vulkan, launcher and Bionic/FEX CI results must be checked before
delivery. These regressions establish the specific defects above; they do not
establish that all reported race artifacts are eliminated on the physical device.

#### Android 0.14 rendering dependencies, stencil copies and optional patches

The supplied 0.13 diagnostic confirms that **GameHub Turnip 26.3 + DD GMEM +
PWR_MAX (Experimental)** is imported, activated and reused after restarting the
app. The actual game process reports Adreno 840 and Vulkan 1.4.359. Its profile
is fixed 60 FPS, internal/output 1280x720, with motion blur/DOF disabled. The
previous bundled-driver run and this run have different lengths, and the log
does not establish identical workloads. Their isolated FPS samples are not a
controlled driver benchmark.

Both recorded sessions pass the D32/D32S8 transfer probes. Each contains eight
sampled generic source-lookup fallbacks followed by eight stencil GPU readbacks.
Those fallback warnings do not establish a failed stencil transfer: the generic
path rejects the placeholder and the specialized stencil path supplies its bytes.
The new work corrects additional defects reproduced from the production code.

APK source: `ded741574bb4536f13bd32bbf0ca9777909f1133`, `versionCode 14`,
tree `a8e0e5d101964a9f5a7c1d1c9bf332d4c4effbaa`.

- **Rendering boundaries:** `Scheduler::BeginRendering` emits an attachment
  dependency before a new dynamic-rendering instance, including color and
  depth/stencil LOAD/CLEAR. The same-state continuation still returns before
  this dependency, so consecutive draws within an instance do not acquire
  extra barriers. The scope uses color output and early/late fragment tests,
  handles readonly aspects independently, and works with direct/threaded
  recording and either `FewerBarriers` setting. Vulkan does not implicitly order
  separate instances; see [vkCmdEndRendering](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdEndRendering.html).
  The first eight dependencies are recorded in the device log.
- **Stencil bytes and validity:** the old `CopyImage` omitted S8 from its copy
  regions but could mark the destination stencil valid and clear its pending
  upload. Raw depth/color copies now leave the separate stencil allocation's
  bytes and state alone. Cache relocation explicitly requests preservation and
  emits an S8 copy when the source is current and host formats match. This is
  limited to mip 0, which is the plane certified by the existing upload path.
  Partial copies do not certify uncopied layers/mips. `CopyDepthStencil` also
  accounts for an invalid or pending source instead of certifying stale data.
- **Intermediate buffer:** depth/color copies through scratch storage wait for
  prior reads as well as writes and register their own transfer read/write
  accesses before that storage can be reused.

In **Sistema → Gráficos e desempenho → Ajustar FPS, resolução e patches**, the
new optional choices are:

| Option | Behavior |
| --- | --- |
| Variable FPS with a cap | Reuses the existing deltatime patch with a runtime limit of 40, 45, 60, 90 or 120 FPS. The new mode initially selects 60; existing original/fixed/unlocked preferences are preserved. |
| Disable extra photomode processing | Applies the existing 1.28 photomode patch, with the original executable bytes now checked before the write. |
| Remove photomode camera limits | Applies the three distance/collision/height writes from the [primary patch catalogue](https://github.com/illusionyy/PS-Game-Patch/blob/65914503123d4e643aa5aa0e8c720de8e99ef7e8/patches/xml/Driveclub-Orbis.xml), each guarded by its original-byte hash. |

The two photomode choices start disabled and affect that mode only. Variable
90/120 FPS is explicitly experimental; the Windows camera-response hook is not
implemented by the Android/FEX path. The existing deltatime patch caps each
simulation step at about 33 ms and carries bounded timing debt, so sustained
performance below 30 FPS can still slow the game. A selected cap is not a
performance guarantee. SSAO/reflection/shadow offsets from an unverified preset
are not included.

The identity is now `android-patches-v2`, including the variable cap and both
photomode flags. Java and the runtime still read v1 profiles with the new fields
at `60 / off / off`; all previous choices keep their meaning. A changed option
produces a new local preparation identity. The original game files are not
patched in place. The four photomode writes and the combined selected catalogue
were also checked privately against the supplied 1.28 executable recognized by
the preparer; no game bytes or executable were added to the repository.

| Local regression | Result |
| --- | --- |
| Production rendering scheduler and barrier policy | **1,652/1,652 checks**, covering 64 scheduler scenarios and 42 helper combinations. The extracted 0.13 methods fail 156 checks. |
| Production copy/upload methods with region-based byte storage | **23,988/23,988 checks** across 306 scenarios. The 0.13 methods fail 1,427 checks, including stale validity, missing S8 bytes and scratch access tracking. |
| Existing stencil and copy regressions | **787/787** geometry/tiling checks, **81/81** cache cases and the Android/desktop depth-copy guard policies pass without changing their fixtures. |
| Real Vulkan, local software driver | **6/6** missing-dependency controls report `SYNC-HAZARD`; **6/6** production-helper cases preserve attachment bytes and readback padding with zero validation errors. VVL 1.4.335, Mesa/Lavapipe 25.0.7, llvmpipe with LLVM 19.1.7. |
| Patch compilation and profile parsing | **128 timing/resolution/blur profiles**, optional photomode writes, signature rejection, v1 migration, canonical v2 identities and atomic generation behavior pass. |
| Android Java sources | Launcher and instrumentation sources compile against SDK 35; the suite contains 24 test methods. Device execution is recorded below. |

The negative controls compile the actual old methods in the current harness;
the old `CopyImage` receives an ignored compatibility argument for its previous
signature. Command transport and storage are controlled in these host tests.
They do not execute the complete old APK or a game race.

The independent `rendering-sync` CI job builds Vulkan-ValidationLayers SDK
1.4.335.0 and its dependencies at pinned commits in `out/validation-layer/prefix`.
The inspected VVL 1.3.275 code assumes ordering between these rendering instances
and cannot validate this particular regression. The test explicitly enables synchronization
validation and `syncval_load_op_after_store_op_validation`; missing support is a
failure. Six negative cases must report `SYNC-HAZARD` and are never submitted.
Their positive counterparts use the production helper, submit color/D32S8
operations, and compare the resulting depth/stencil/color bytes and padding.
This host-only layer is not packaged in the Android APK.

| Final source CI gate | Result |
| --- | --- |
| [Android ARM64 build and package audit](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46208163001/job/141175539352) | **Passed:** native regressions, ARM64 package, nine Bionic libraries, CPU/JNI exports, dependency closure and the exact bundled Turnip. |
| [Real Vulkan synchronization validation](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46208163001/job/141175539588) | **Passed:** 6/6 negative controls and 6/6 positive cases, with attachment bytes/padding correct and zero errors in the positive cases. VVL 1.4.335, llvmpipe/LLVM 20.1.2. |
| [Android 15 launcher, controls and export](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46208163001/job/141175539574) | **Passed:** all 24 instrumentation tests, folder/PKG/driver pickers, patch form, HUD and controls, plus export of session/Vulkan diagnostic records. |
| [Actual Bionic/FEX ARM64 execution](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46208163001/job/141177794582) | **Passed:** all nine Bionic ARM64 test executables exit 0, including 61 FEX checks; 2,072/2,072 public providers resolve from the packaged libraries, with zero registration failures. |
| [Linux AppImage build and smoke](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46208168630/job/141175624548) | **Passed:** native runtime, font regression, AppImage packaging and smoke. Actual checkout `63ae99c4722bc3dc323e6f002dfc9f898d3f514c` has the exact source tree recorded above. |

The final instrumented suite preserves all 24 test methods. Two test-harness
issues found in earlier attempts were corrected without changing production
behavior: the settings test now selects the actual form ScrollView, and the
controls test waits for a focused landscape frame before dispatching a synthetic
gesture. Bounds, MotionEvents and gesture assertions execute on one UI task so
the Activity's startup rotation cannot release an in-progress simulated touch.
The explicit cancellation/focus-loss and independent pointer-release checks remain.

The signed delivery, `Driveclub-Android-0.14-Turnip-FEX-arm64.apk`, is
**17389929 bytes**, SHA-256
`47affdc3e06cbf7778c9b1a683f285ebab349f44927037fae12774ee90ce4e69`. Its manifest is `org.driveclub.port`, version code 14 / version
name 0.14. APK Signature Scheme v3 verification confirms the same signing
certificate as 0.13. All **28 non-signature entries** match the
verified CI artifact, including the nine AArch64/Bionic libraries and pinned
Turnip driver. The elimination of the reported race artifacts on the physical
Adreno remains a separate device check.

#### Android 0.13 stencil preservation and driver RUNPATH compatibility

The supplied 0.12 diagnostic is from Android 16 / Adreno 840 with 4 KiB host
pages. It records two imports rejected by the previous RPATH/RUNPATH restriction.
The bundled Turnip still loads, the game runs, and the HUD receives actual game
frame samples. D32/D32S8 transfer probes pass, but these probes do not cover the
separate stencil allocation that the game's formatted-buffer copies read.

The alias diagnostics identify `Undefined` registration placeholders for that
separate allocation, with no downloadable Vulkan backing of their own. Their
current bytes reside in the stencil aspect of the associated depth image.
The old raw-buffer lookup did not follow this association. It also registered
some planes using visible height instead of physical slice height: a 1280x720
plane requires `0xf0000` bytes with 768 physical rows, and a 384x136 plane with
pitch 512 requires `0x20000` bytes. These are concrete cache and layout defects;
they do not establish that every visible artifact has the same cause.

The 0.13 APK source is `22aeeafa6a967f768d828794d1afc12c10b021b9`
(`versionCode 13`, tree `774629d127193f46c1517d947c57035500ec10bb`). It changes:

- Driver import prepares only the private staging copy of a valid ARM64 HAL.
  Nontrivial RPATH/RUNPATH entries have their dynamic string indices changed to
  the empty string; the existing private namespace supplies the driver directory.
  Dynamic strings, machine code, dependencies and ELF offsets stay intact. This
  avoids corrupting a shared SONAME/NEEDED string. Empty and plain ORIGIN paths
  accepted by 0.12 remain byte-identical. The original ZIP stays unchanged, and
  diagnostics record original and installed ELF hashes when preparation occurs.
- Import/probe errors appear in a selectable dialog with a Copy error action,
  instead of a toast that truncates the reason. The existing selection remains
  intact after a rejected import.
- Stencil uses its own 8-bit plane description, physical pitch/height and layer
  stride. Guest/buffer writes mark that plane dirty independently from depth.
  Upload and readback copy the stencil aspect, and retiling preserves padding.
- Raw-buffer reads require a matching size/layout and one live depth owner.
  Associated R8 placeholders cannot substitute a stale backing. A temporary
  dirty or ambiguous stencil does not become a cached absence.
- A depth/color form switch preserves the stencil owner, validity and pending
  writes with the actual Vulkan backing, including an unregistered retained
  twin. Accessing that twin refreshes stencil without uploading stale depth RAM.
- Reassociation and cache retirement materialize the current GPU stencil in the
  persistent buffer arena before its owner, placeholder or twin is discarded.
  Newer guest writes take precedence. Explicit guest unmapping skips writeback
  and does not recreate buffers for memory being removed.
- Buffer/image hazard sizes use the transferred aspect: one byte for stencil,
  two for D16 depth and four for D24/D32 depth. Stencil-only transfers preserve
  depth dirty flags. Bounded diagnostics report the first eight stencil uploads
  and readbacks without exporting image pixels or guest memory.

Local regression results on this source:

| Check | Result and scope |
| --- | --- |
| Driver RUNPATH compatibility | **22/22**: controlled ELF cases plus the pinned Turnip ZIP; no ARM64 driver execution on the host. The same suite against the 0.12 parser fails 11 cases. |
| Stencil geometry/aspect/tiling | **787/787**: production layout and shader functions, the logged dimensions, physical padding, layers, bounds and independent GCN address expectations. |
| Stencil cache lifecycle | **81/81**: production cache/update/upload policy functions with controlled memory and Vulkan command sinks; GPU bytes `0x77` remain current despite stale RAM `0x11`. |
| Image-readback memo | **PASS**: registered dirty/unreadable images are retried when valid, including stencil. |
| Existing copy roles, texel streams and depth guards | **PASS**: 12 copy-role cases, 21 stream/ring cases and the existing Android/desktop depth-copy failure policies. |
| Android Java compilation | **PASS** for launcher and 23 instrumentation test methods against SDK 35; device execution is reported separately below. |

Negative controls compile old compatible production functions inside the current
harness; they are not executions of the entire old app. Substituting the 0.12
geometry/copy-size code fails 148/499 checks; old `SwapDepthForm` fails 6/78;
old `UpdateImage` fails 6/81; old `UploadImage` fails 8/81. An intermediate
reassociation implementation without GPU materialization fails 1/81 by replacing
current GPU bytes with stale RAM. Three dependent swap checks do not run after
the old association has already failed.

Final-source Actions results:

| Gate | Result |
| --- | --- |
| [ARM64 build and APK audit](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46202743389/job/141158417078) | **PASS**, including 22 RUNPATH cases, 787 stencil layout cases and 81 cache cases. |
| Vulkan software integration in the ARM64 build job | **PASS** on llvmpipe/lavapipe (LLVM 20.1.2): three D32S8 layouts, two patterns each, independent depth preserved, and row/slice/layer padding unchanged. Optional D16S8 was explicitly skipped because that format was unsupported. |
| [Android 15 launcher and instrumentation](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46202743389/job/141158417235) | **OK (23 tests)**; import/reinstall, complete error dialog/copy, selection rollback and diagnostic export passed. This x86_64 emulator does not execute an imported ARM64 driver. |
| [Packaged ARM64 Bionic/FEX execution](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46202743389/job/141160578039) | **PASS**: nine executables exit 0; the central FEX test records 61 passes. Public providers resolve 2,072/2,072 with zero registration failures; all 101 native threads finish and clean up exactly once. FPS/presentation, tiling and codec regressions also pass. |
| [Linux/AppImage](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46202747872/job/141158431869) | **PASS**: native build, font fallback, package and smoke. Synthetic merge `40e79ebb0bfac90bc857291839aa2ec9fa599af8` has exactly the same tree as the APK source. |

The signed delivery is `Driveclub-Android-0.13-Turnip-FEX-arm64.apk`,
**17,381,737 bytes**, package `org.driveclub.port`, version `13` / `0.13`.
Its SHA-256 is
`4c0a5ead229a568d97c183afa3079ee5827c339367fb1595471590ddc826c70b`.
`apksigner` verifies its v3 signature and the same certificate as the delivered
0.12 APK: `46068ca7ce4ba21906c06b1b65cbf28ca0dcbbfd16406e67a83c66ecc943eb5b`.
All **28 non-signature ZIP entries** match the tested CI APK. The final audit
confirms nine AArch64/Bionic libraries and the exact pinned Turnip asset hashes.
The CI archive is artifact `15285987952`, SHA-256
`ae9f901195b76f781600162364d230338ba51249ab574e643642d3d1850f7916`.

The new stencil synchronization path supports single-sample planes, matching the
observed log; it does not add MSAA stencil synchronization or 16 KiB host-page
support. The software Vulkan transfer test does not execute the renderer's
tiling shader or cache. Its results complement the production-function tests,
but cannot prove that the race renders correctly on Adreno. The exact ZIP that
the user unsuccessfully imported was not supplied, so compatibility with that
particular driver's full Vulkan workload remains unverified.

#### Android 0.12 buffer synchronization, BDA residency and imported drivers

The user reports that the rectangular scene/texture corruption remains in 0.11.
The supplied diagnostic log (8) contains successful `BB_FORM_COPY_CHECK` results
for both D32 and D32S8 in both native sessions: each test checks 4,096 synthetic
texels, with zero upload changes and zero draw/transfer mismatches. These results
validate the tested depth-copy operation on the selected Turnip driver; they do
not validate every image layout, shader or rendering pass used by the game.

That log does not establish that BDA page faults occurred in the affected scene.
The previous fault manager logged individual requests at INFO level, so their
absence from the exported log is not proof that the path was unused. The BDA
changes below fix reproduced defects; they are not a confirmed explanation of
the screenshot. The observed source-copy fallback ranges also exceed 16 KiB,
so the small-buffer regression alone does not explain those warnings.

The 0.12 APK source is `94a3659bf6ab7bc3b3fe532950ac6174f6aad17c`
(`versionCode 12`). Its changes cover these concrete paths:

- Small read-only formatted buffers no longer use the ordinary guest-RAM stream
  shortcut in either `BufferCache::ObtainBuffer` or the draw-preparation ring.
  Image writes are not represented by the buffer tracker's GPU-write flag, so
  that shortcut could read stale RAM instead of synchronizing GPU-owned texels
  or expanding image metadata. These buffers now reach the existing image and
  metadata synchronization path. Ordinary constant-buffer streams and pending
  GPU-write tracking remain covered by the regression.
- BDA fault resolution explicitly requests persistent arena residency through
  `BufferRequest::RequireResident`. A single 16 KiB cache page could previously
  take the read-only stream path, which does not update the BDA page table.
  Resolution now reaches `GetArena`, `EnsureResident` and read synchronization
  without pretending the buffer was written or formatted. These are GPU-cache
  page sizes; this change does not add support for Android kernels with 16 KiB
  host pages.
- Shader-side BDA fault recording uses an atomic OR. Concurrent invocations
  setting different bits in the same bitmap word can no longer lose requests
  through an intervening load/OR/store. The bitmap is explicitly zeroed before
  use. The parser retains requests that exceed a batch, and CPU readback clamps
  the count to the 1,023 payload slots following the counter. Counter resets are
  flushed, shader accesses are ordered, and GPU results receive a HostRead
  barrier and mapped-memory invalidation after completion of their submission.
- Bounded diagnostics report small texel reads synchronized from GPU images,
  distinct image ranges without a readable candidate, copy roles and shader/
  dispatch metadata. BDA diagnostics report page size, queued requests and batch
  overflow. They do not dump image pixels or guest-memory contents, and the new
  alias diagnostics do not change image-selection or invalidation heuristics.
- The driver manager imports local ZIP packages, lists installed choices,
  validates a choice before saving it and removes imported entries. Import
  checks package metadata, bounds, paths, ELF architecture, API compatibility,
  packaged dependencies and hashes. Installations are published atomically;
  identical reimports preserve files that an existing native loader may use.
  Driver work is queued off the UI thread. A document-picker result received
  while local preparation is running is queued rather than discarded.

Driver activation configures and validates Vulkan before publishing the selected
ID. A failed activation preserves the saved selection and attempts to restore
the previous loader; a restoration failure is logged separately. Removing a
selected imported driver restores the default selection. Removal hides the
entry immediately, while process-held file leases preserve libraries and their
dependencies until the processes that loaded them exit. Switching to another
driver does not release those retained loaders. Deferred cleanup can then remove
the marked installation. The bundled Turnip and system choices are not removable.

Shader cache generation **86** separates newly translated shaders from cached
code using the non-atomic BDA recorder. The three new regressions passed locally
and again in the final ARM64-build CI job:

| Regression | Observed result |
| --- | --- |
| `tests/test_texel_buffer_stream.py` | **21 cases passed, 0 failures.** Compiles the production buffer and ring functions against controlled dependencies. Covers current GPU-image texels, expanded metadata, ordinary stream preservation, writable tracking and explicit residency of an isolated 16 KiB page in synchronous/deferred modes. The local 0.11 negative control fails 12 of the same 21 cases; the intermediate change without explicit residency still fails the 2 isolated-page cases. |
| `tests/test_bda_fault_drain.py` | **84 cases passed.** Executes the production integer parser and extracted CPU readback/resolution code, including the actual callback's `RequireResident` request. Covers 4/16/64 KiB cache pages, coherent and separated host/device views, both invocation orders and capacity boundaries. Across **72 overflow batches**, every unqueued page remains pending, with no lost or duplicated request. |
| `tests/test_bda_fault_atomic.cpp` | **16 emitted-SPIR-V cases passed.** Adversarial instruction interleaving checks the production atomic fault recorder; the previous non-atomic recorder loses page bits in 15 of the 16 cases. |

These are host regressions with controlled dependencies and synthetic inputs.
The drain harness executes integer GLSL as C++; the SPIR-V harness models emitted
instructions. They do not execute a physical Adreno driver or reproduce the
game's whole rendering workload. No game code or assets are required by them.

The final Android run used the APK source commit above. The Linux job tested PR
merge commit `38e8217f206f08fe64b202bf2558f740bdc99b46`, whose tree is identical to
the APK source tree, `fee698c2e228425b67c2687ea846b87391d80e39`.

| Final gate | Result |
| --- | --- |
| [ARM64 build and APK audit](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46186653818/job/141107983061) | Passed, including the 21 cache/ring, 84 BDA drain and 16 BDA SPIR-V cases, the existing 49 LDS cases, depth-copy guards, package tests and runtime checks. |
| [ARM64 Bionic execution](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46186653818/job/141110325321) | Passed using the packaged ARM64 libraries: FEX ABI, 39-bit heaps, PRT, controls, shutdown, libunwind, codecs, offline services, presentation counters and tiling bounds. Public bindings: **2,072/2,072** resolved, zero registration failures. **101 native threads** joined and cleaned exactly once. |
| [Android 15 interface and smoke](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46186653818/job/141107983178) | **OK (21 tests)**, followed by successful launcher smoke checks, including the driver catalogue/ZIP picker and session/Vulkan records in the exported diagnostic document. |
| [Linux/AppImage](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46186657807/job/141107995515) | Native compilation, font regression, AppImage packaging and smoke checks passed on the identical source tree. |

The Android instrumentation suite includes the previous 15 checks, five new
driver-manager checks and one launcher driver-selection/picker-cancellation
check. The manager checks exercise valid imports and dependencies,
malformed/oversized packages, API/ELF/dependency rejections,
leases/removal/reinstallation and activation rollback. They also import the
actual bundled Turnip ZIP and check its hashes, metadata and catalogue entry.
The x86_64 emulator uses the system Vulkan loader; it does not activate the
ARM64 Turnip library, and the rollback check uses controlled configuration
operations. These tests do not prove that an arbitrary imported ARM64 driver
works on a physical GPU.

The signed **Driveclub-Android-0.12-Turnip-FEX-arm64.apk** is **17,373,744 bytes**,
SHA-256 `abd7ec316a6f5ca02d8f2f853d2da5bbd85a954cd237ac18f0db506604886952`.
Its package is `org.driveclub.port`, versionName is **0.12**, and versionCode is
**12**. Signing verification passed with `apksigner`; certificate SHA-256:
`46068ca7ce4ba21906c06b1b65cbf28ca0dcbbfd16406e67a83c66ecc943eb5b`.
The certificate is identical to the delivered 0.11 certificate. The signed APK
passed the package audit again: all **28 non-signature entries** match the tested
CI APK, including the exact bundled Turnip driver. Its **nine packaged runtime
libraries** are AArch64 ELF files with 16 KiB load alignment; the runtime's
4 KiB host-page requirement remains unchanged.

The fixes address reproducible code-level failures and improve the next log's
ability to distinguish image synchronization from BDA residency problems.
Visual validation of a 0.12 race on the user's device is still outstanding; the
CI checks and signed-package audit do not establish that the reported corruption
has been removed.

#### Android 0.11 shared-memory synchronization and image-copy correctness

The new device log from 0.10 records the HUD receiving real game-frame samples and
accepted `VK_SUBOPTIMAL_KHR` presentations reaching the FPS counter. The user still
reports the same texture/scene corruption. Those observations confirm the logged FPS
path and keep the rendering issue open; they are not evidence of a corrected 0.11 race.

The 0.11 APK source is `1e620524598cf163d2c483b2f2e1fe17aaf69b60` (`versionCode 11`). The patch addresses four
specific renderer hazards:

- The LDS/shared-memory barrier pass now handles partially occupied GCN waves, including
  groups of 16 and 32 invocations. A barrier at a block's end follows its final shared
  store. Divergence analysis accounts for lane/global/local IDs, atomic results, subgroup
  operations, selecting conditions of Phi values and divergent loops. Broadcasts/votes
  are treated as uniform only within the relevant host subgroup. A divergent early
  `Return` prevents this pass from synthesizing barriers that exited invocations cannot
  reach; existing shader barriers are preserved. This guard does not claim full emulation
  of every shader with an early return.
- Compute image-copy recognition now derives source/destination validity from each
  descriptor's writable flag. A source must contain readable GPU data; a destination may
  be new or dirty because the copy replaces it. Descriptor order no longer allows stale
  source pixels into the shortcut. A lookup without an eligible image leaves the original
  compute path in use, with bounded diagnostics identifying the descriptor's role.
- The image-to-buffer readback miss cache now remembers only the absence of a registered
  image. A registered image that is dirty, not yet GPU-written or ambiguous is checked
  again: rendering or copying can make it readable without changing registry generation.
- On Android, the depth-to-R32 draw shortcut first validates the actual D32 or D32S8
  backing format against a synthetic 64×64 transfer readback. The comparison is bit for
  bit against the depth plane after upload, and the result is cached per Runtime and
  format. A mismatch, unsupported test configuration or nested validation uses the
  existing buffer-copy path. The fallback checks its 128 MiB scratch limit with `u64`
  arithmetic before reserving or copying, and rejects oversized copies without wrapping
  their size. `BB_FORM_COPY_CHECK` records the result and chosen path once per tested
  format. Desktop defaults remain unchanged; `BB_FORM_COPY_VERIFY` still provides the
  optional diagnostic comparison without dumping game pixel values.

Shader cache generation **85** prevents translated shaders from the previous LDS pass
from being reused. The workflow runs the four new regression programs in addition to its
existing build, native and Android gates.

Local regression results were recorded before publication:

| Local check | Result |
| --- | --- |
| `tests/test_shared_memory_barrier.cpp` | Passed: **49** cases using production IR and the production LDS pass, including **3** unsynchronized negative controls, with **0** failures. Covers partial/full waves, subgroup differences, divergence, Phi-selected conditions and the early-Return guard. |
| `tests/test_compute_image_copy_roles.py` | Passed: **12** cases exercise the production recognizer with both descriptor orders, three source-validity states and two destination-availability states. |
| `tests/test_image_readback_memo.py` | Passed: the production cache observes dirty-to-GPU-readable transitions without a registry-generation change, while retaining the stable absent-image cache. |
| `tests/test_depth_form_copy_guard.py` | Passed in Android and desktop configurations: transfer-reference comparison, upload canonicalization, bitwise mismatch, per-format/Runtime reuse, unsupported configurations, nested fallback and oversized-copy rejection. The 8192×8192 and 2³¹×2³¹ cases use small backing allocations with synthetic dimensions. |

The LDS test executes transformed IR under adversarial invocation scheduling. The copy
and cache tests execute production code with controlled dependency interfaces; the depth
probe uses Vulkan-Hpp with simulated command dispatch. These host checks require no game
files and do not exercise a physical Adreno driver. The actual Turnip depth-copy probe
runs on the device when each format is first used.

The final verification used the APK source commit above:

| Final gate | Result |
| --- | --- |
| [ARM64 build and APK audit](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46177586421/job/141079681237) | Passed, including the four new renderer regressions and the existing package, shader and runtime checks. |
| [ARM64 Bionic execution](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46177586421/job/141081760118) | Passed using the packaged ARM64 libraries: FEX, presentation counters, mip ranges, codecs, 101 HLE workers and offline-service contracts. Public bindings: 2,072/2,072 resolved, zero registration failures. |
| [Android 15 interface and smoke](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46177586421/job/141079681047) | OK (15 tests), followed by successful launcher smoke checks. |
| [Linux/AppImage](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46177592103/job/141079698500) | Native compilation, font regression, AppImage packaging and smoke checks passed. |

The signed **Driveclub-Android-0.11-Turnip-FEX-arm64.apk** is **17,316,400 bytes**,
SHA-256 `77ec7b09ec574f7384ca2e025cee8805203a817388132bbdc8f084d6bea632ad`. Its package is `org.driveclub.port` and versionCode is **11**.
Signing verification: **Passed with apksigner**; certificate SHA-256:
`46068ca7ce4ba21906c06b1b65cbf28ca0dcbbfd16406e67a83c66ecc943eb5b`; comparison with the delivered 0.10 certificate:
**Identical**. Signed-APK audit and comparison of non-signature
entries with the tested CI APK: **Passed; all 28 non-signature entries match the tested CI APK, including the exact bundled Turnip driver**.

At 0.11 publication, no corrected-race screenshot or physical-device result was
available in this workspace. The subsequent user report confirms that scene/texture
corruption persists in 0.11. Its diagnostic log (8) passes the D32/D32S8 probes;
the 0.12 investigation and corrections are recorded above.

The image-copy recognizer remains a heuristic rather than an IR proof of a pure copy.
The LDS control analysis covers Phi selection by If merges; Phi dependencies introduced
by loop exits are not fully modeled. The regression suite does not establish these
paths as the cause of the reported scene corruption.

#### Android 0.10 racing controls, FPS and rendering

The supplied Android 16 / Adreno 840 screenshot confirms that 0.9 reached an actual
race. The 43 FPS badge in that image belongs to the external device overlay, not this
application HUD. The second session used fixed 60 FPS, internal/output 1280×720 and
disabled motion blur/DOF; its native status windows report 41.2–45.3 game FPS. The
screenshot still contains rectangular scene corruption, and the user reports that the
Android HUD did not show FPS.

The implementation is in `99fc49dd0f1b1930bb324f0bcbcf32a0a372bb3f`. The final APK
source is `a2d397ec8a2390a836307084039a6b90718ee62e`, which also fixes the compact
toolbar label clipping found during screenshot review:

- Racing controls now use a compact steering wheel, separate pedal shapes and small
  handbrake/camera/look controls. Steering is relative to the initial touch and only
  horizontal in racing mode; the full two-axis pad remains available for menus.
  Independent multitouch and fractional L2/R2 values are preserved.
- The compact FPS display follows the single white FPS/frametime row with a translucent
  dark background used by the user's GoW3, TLOU and Uncharted ports. Large controller
  labels, the permanent right stick and the dashboard-style HUD graph are removed. Touch
  targets remain larger than their painted icons. The Voltar/HUD buttons explicitly
  center single-line labels without theme padding or shared baseline displacement;
  instrumentation checks the label bounds and alignment.
- `Swapchain::Present` now separates an accepted image from a requested swapchain
  recreation. `VK_SUBOPTIMAL_KHR` is a successful presentation and now reaches the
  counter for game frames. A suboptimal acquisition is consumed before recreation. Failed,
  generated and repeated presentations remain excluded.
- The delivered 0.9 native binary was checked: its old boolean gate excluded suboptimal
  frames, and the JNI reader and presenter writer referenced the same tracker. The
  existing device log did not record the Vulkan return code, so the exact cause on this
  device is still an inference. The new code logs this condition and the HUD's first
  real sample; JNI failures become explicit, rate-limited diagnostics.
- Tiler/detiler source and parameter reads now participate in dependency tracking.
  Partial mip conversions use only the copied mip prefix for dispatches, staging and
  descriptor ranges; the shader checks excess invocations before reading a nonexistent
  mip descriptor.
- The floating-point atomic min/max fallback executes one integer atomic branch instead
  of eagerly executing both sides of an `OpSelect`. The shader cache generation is
  incremented to 84 so stale translated code cannot bypass the fix. This preserves the
  existing non-NaN ordering fallback; it does not add a general NaN emulation strategy.
- Ambiguous image-copy candidates now produce bounded descriptor/state diagnostics
  instead of an uninformative repeated warning. No arbitrary cache candidate is
  substituted and no game bytes are logged.

The host regressions exercise the integer mip walker extracted from the production GLSL,
compiled as C++ with checked descriptor accesses, and the emitted SPIR-V control flow:
the old shader fails its descriptor bounds check, and the old atomic fallback fails 80
of the 242 tested value pairs. The presentation regression covers a complete session of
accepted suboptimal frames, pending recreation after acquisition, and failed/repeated
presentations. Android instrumentation adds real Handler scheduling, hide/show,
detach/attach, stall and restart coverage.

Phone validation remains required to determine whether the scene corruption has been
fully removed. The APK contains fixes for demonstrable hazards; no screenshot of a
corrected race has been produced in this workspace. ARM64/Bionic/FEX, Turnip Gen8
V39-patched, local preparation/FPKG installation and persistent diagnostics remain the
same architecture.

The compact HUD design was compared with the user's existing
[GoW3](https://github.com/erickmendes22/gow3_android_daedalus_fork/blob/b3a7c3d5e916cf8f4622192c0faa9383ebd77c00/gpu/shim/gow3_overlay.cpp),
[TLOU](https://github.com/erickmendes22/tlou-remastered-android/blob/315670272b319ca1e77ed417d5839f64fcf049a5/gow3_pc/gpu/shim/gow3_overlay.cpp)
and [Uncharted](https://github.com/erickmendes22/uncharted-android/blob/148656bc7ae1b8b482d95e33d49f0729421ff477/gpu/shim/bbport_overlay.cpp)
implementations. The Android compact mode adopts their white FPS/frame-interval
row on a translucent dark strip; its data still comes from Driveclub's own
accepted game presentations.

The final verification uses the APK source commit above:

| Final gate | Result |
| --- | --- |
| [ARM64 build and APK audit](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46155614831/job/141011483977) | Passed, including texture bounds, presentation counting, emitted atomic-shader regression, Vulkan 1.3 SPIR-V validation and the existing contracts. |
| [ARM64 Bionic execution](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46155614831/job/141013367208) | Passed: accepted/suboptimal presentations, mip prefixes, frame stalls, packaged FEX, 101 HLE workers, codecs and offline services. Public bindings: 2,072/2,072 resolved, zero registration failures. |
| [Android 15 interface and smoke](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46155614831/job/141011483702) | **OK (15 tests)**, including actual Handler scheduling, source errors/recovery, toolbar label bounds and racing multitouch. |
| [Linux/AppImage](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46155619178/job/141011563606) | Native compilation, font regression, packaging and smoke passed. |

The final controls and compact/detailed HUD preview screenshots were inspected:
Voltar/HUD labels are complete and aligned; the panels are legible and do not
overlap the Pause/Menu controls. No emulator dialog covers those captures.
The separate synthetic-sample screenshot was a solid gray frame in this run
and is not used as visual evidence; the instrumentation checks of numeric
values and periodic HUD updates passed. None of these previews is gameplay.

The signed **Driveclub-Android-0.10-Turnip-FEX-arm64.apk** is **17,312,304 bytes**,
SHA-256 `89611bb7747592ab1153210762c2c91fd12fb4ea11e6a4869967e0f52c45dc1d`.
Its certificate matches the delivered 0.9 APK, its package is
`org.driveclub.port`, and its versionCode is **10**. All **28** non-signature
ZIP entries match the tested CI APK. The full audit passed again after signing,
including the native/JNI exports and the exact bundled Turnip driver.

#### Android 0.9 video shutdown and performance controls

The supplied 0.8 device log ends with `thread::detach failed: Invalid argument`
during the transition from the attract video toward a race. AvPlayer decoder and
demuxer functions call `Join()` on themselves; the previous shim detached the
same `std::jthread` that an external demuxer/owner could concurrently join. Its
error handler attempted another detach, allowing the second exception to escape.

The HLE thread wrapper now gives each run a single native-handle owner. A worker's
self-Join leaves that handle for the external owner; concurrent Join/Stop calls
share one real join. Captured guest resources, guest TLS and the FEX context are
cleaned before completion is published, and the owner waits for native thread
exit. There is no timeout followed by a detach of a still-running worker. The
host regression covers self-Join, concurrent Join/Stop, stop-callback reentry,
restart, destruction order and 32 decoder/demuxer shutdown races: 101 workers in
total. The same regression fails against the previous implementation. The CI
also builds it with NDK 29 and runs it using the APK's libc++ on ARM64 Bionic.

`Sistema` → `Ajustar FPS e resolução` provides these local preparation profiles:

| Setting | Values | Implementation |
| --- | --- | --- |
| Frame rate | Original 30, fixed 60, experimental unlocked | Exactly one existing public game timing patch, paired with caps 30/60/1000 |
| Internal scene | 960×540, 1280×720, 1600×900, 1920×1080 | Existing 16:9 resolution patch locations |
| Game output/UI | 1280×720 or 1920×1080 | Existing 16:9 output patch |
| Motion blur / depth of field | Original or disabled | Existing combined effect patch |
| Android HUD | Compact, detailed, hidden | A native presentation snapshot, polled at 250 ms |

The unlocked mode uses the existing deltatime patch and requests Immediate
presentation; the Vulkan renderer reports and uses its supported fallback if
Immediate is unavailable. It is experimental: the Windows camera/replay
workaround is not implemented on Android, and high frame rates can affect game
timing. The fixed 60 mode uses the engine's fixed-tick path. Attract-video pacing
stays at 30 while that video is active and restores the configured cap afterward.
Selecting a resolution does not implicitly enable FSR, AA or frame generation.

All patch choices form the canonical `work/prep/android-options.txt` identity.
The native preparer validates the title/version, selected patch metadata,
original-byte signatures when supplied, address bounds and conflicting writes.
Only a new private staging generation can receive an Android profile, and its
identity is published after the patch file is complete. Java checks that identity
before cache reuse/publication; the runtime reads it before initializing the GPU.
The original game folders remain read-only. A failed preparation leaves the
previous generation available. Forty-eight profile combinations were also
compiled privately against the supplied 1.28 executable, with no signature,
address or overlap failures; no game image or game-derived fixture was published.

The HUD counts distinct game images only after a successful Vulkan swapchain
presentation. Generated and reused frames are excluded. Its rolling FPS includes
time spent waiting for another frame; after one second without a new one it shows
zero and the elapsed stall. The detailed HUD reports the measured inter-frame
interval, actual submitted image and surface dimensions, selected internal/output
resolutions, configured cap and current resident process memory (RSS). These are
not CPU/GPU execution timings, nor a guess at the scene resolution. The panel
passes touches through to the controls. Its mode is persisted with an atomic file
so the launcher and isolated runtime process see the same choice.

The delivered 0.9 APK was built from commit
`593f6ea12d3f32e5428226a84c691fa1499bda2f` (the application changes are in
`7cbce5dc6cb28a0c4b6abee9c9db7384755b4a84`; the follow-up synchronizes the
instrumentation test with Android's posted dialog callbacks).

| Final gate | Result |
| --- | --- |
| [ARM64 build and APK audit](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46150966642/job/140997303050) | Passed, including 48 synthetic patch profiles, HLE thread lifecycle, presentation metrics, intro pacing and existing regressions. |
| [Actual ARM64 Bionic execution](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46150966642/job/140999253314) | Passed: 101 native HLE workers, frame metrics/stalls, profile parsing, packaged FEX, JPEG/PNG and offline service contracts. Public bindings: 2,072/2,072 resolved, zero registration failures. |
| [Android 15 interface and smoke](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46150966642/job/140997303301) | **OK (14 tests)**; FPS/resolution editor, three HUD modes, controls, folder/PKG pickers, persistent logs and successful export. |
| [Linux/AppImage](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46150970972/job/140997366461) | Native compilation, font regression and packaged smoke passed. |

The compact/detailed HUD and settings screenshots from the final emulator run
were inspected: text and controls were legible, with no clipping or overlap.
Those preview screens wait for real game frames; they are not gameplay or a
benchmark. A separate synthetic-sample screenshot was obscured by an emulator
Pixel Launcher dialog and is not used as visual delivery evidence.

The signed **Driveclub-Android-0.9-Turnip-FEX-arm64.apk** is **17,300,016 bytes**,
SHA-256 `65d4080fe95acec02a2668e24474afbd6397669b7f443e62ac13f15c7fe3353b`.
Its certificate matches the delivered 0.8 APK, its package is `org.driveclub.port`,
and its versionCode is **9**. All **28** non-signature ZIP entries match the tested
CI APK. The full audit passed again after signing, including the new telemetry
JNI export and the exact bundled Turnip Gen8 V39-patched driver.

Build, instrumentation and device validation are separate gates. At the time of
the 0.9 delivery, the transition into a race had not been observed. The subsequent
user screenshot confirms that it reached a race; the new rendering and FPS-HUD
issues are addressed in the 0.10 section above. Completing a full race without
faults has not been established by these build and interface tests.

#### Android 0.8 offline startup services

The 0.7 device log reached the configured PRT aperture, physical aliases,
wheel-module startup and Android Pad opening, then stopped at
`sceGameLiveStreamingInitialize`. It did not yet contain a rendered game frame,
audio output or a game pad read. The 0.8 changes address that stop together with
the related offline startup services:

- GameLiveStreaming owns a local initialization/termination lifecycle and
  returns a fully initialized, inactive 72-byte status. The supported heap
  request is `0x4000`; other sizes explicitly report `NOT_SUPPORTED`. There is
  no broadcast, social publisher or server-side recording backend.
- SharePlay returns a 56-byte dormant connection result and has an explicit
  lifecycle. It does not create a peer session or transfer controller ownership.
- Companion second-screen initialization reports `NOT_CONNECTED`; all other
  operations report `NOT_INITIALIZED`. It creates no listener or callback.
- In-game PSN messaging reports `NOT_SIGNED_IN`, creates no context or handle
  and never invokes a success callback. Lookup request creation reports
  `NO_LOGIN`. Console hardware identity reports kernel `ENOSYS` and preserves
  the caller's buffer instead of fabricating a console ID.
- Facebook dialog status polling returns `NONE` before any dialog is opened.
  Initialization is explicitly unsupported and `Open` fails. This status query
  occurs in the regular service update path even without an online user.

These are explicit offline contracts for 31 previously unresolved functions.
Unsupported raw USB/report and social-dialog APIs remain visible in diagnostics.
There is no catch-all success resolver. Host tests cover exact buffer footprints,
allocation failure, lifecycle races and absence of callback/payload side effects.
`test_android_offline_services.cpp` also loads the game library extracted from the
APK and checks the shipped providers on ARM64 Bionic. It complements the public
provider registration test and the packaged FEX execution test; it does not
certify gameplay. See [service contracts](tools/README-service-contracts.md).

The delivered APK was built from commit
`2b8f80dff57586caec70bcb93d94be037c68d460`. The
[ARM64 build and package audit](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46146788000/job/140984478164)
passed, including all five new service tests, seven PKG tests and eleven public
provider/synthetic import tests. The
[ARM64 Bionic execution job](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46146788000/job/140986109851)
passed the packaged FEX regressions, JPEG/PNG contracts, and the new service
behavior test against the actual APK library. All **2,072 of 2,072** declared
public providers resolved (2,069 functions and three data bindings), with zero
registration failures. Registration counts do not establish complete console
behavior.

The [Android 15 launcher job](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46146788000/job/140984478382)
passed **OK (9 tests)** and the complete folder/PKG picker, racing/menu controls,
persistent diagnostics and log-export smoke. The
[Linux/AppImage build and smoke](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46146792472/job/140984491027)
also passed. Existing Turnip, local preparation, folder/PKG installation,
controls and persistent diagnostics remain covered by these regression gates.

The signed **Driveclub-Android-0.8-Turnip-FEX-arm64.apk** is **17,250,864 bytes**,
SHA-256 `3845d7d9f5ce175186704822e301358acd953f7f2708154ce8e5db255be942ac`.
Its certificate matches the delivered 0.7 APK, package ID is
`org.driveclub.port`, and versionCode increases from 7 to 8. All **28**
non-signature ZIP entries match the tested CI APK; the full audit passed again
after signing, including the exact bundled Turnip Gen8 V39-patched driver.
At delivery, menu and gameplay had not been observed. The next user report
confirmed entering the game, while its new log identified the video-thread crash
addressed in the 0.9 section. A race was still not reached.

#### Android 0.7 startup and runtime contracts

The 0.7 changes implement sparse PRT aperture state separately from physical
backing. The renderer tracks aperture coverage without claiming that CPU holes
have backing; it enables supported sparse aliasing and required queue features.
Tests preserve physical aliases when an aperture changes and check that failed
checked releases leave memory intact.

The regional button predicate, stream destructor and offline retry hooks call
guest code through the CPU bridge. Synthetic tests exercise the actual hooks,
warm and invalidate translations, check the low-byte boolean ABI, and run again
with the FEX library extracted from the APK. `__Ux86_64_setcontext` is a guest
x86 restore path matching the context producer in the supplied `libc.prx`,
including x87/SSE state; it does not pass guest contexts to Bionic `setcontext`.

Thread tests cover detach/join races, low-address TLS, key reuse and destructor
ordering. Module initialization has stable handles, serialized transitions and
cached failures. Pinned modules report `EBUSY` on unload: real `DT_FINI` unloading
is not implemented. Separate guest stacks and TLS are freed; custom host thread
stacks remain retained until a safe reclamation mechanism is added.

Additional behavior tests cover offline dialog state/results, Voice argument
order and result sizes, AppContent filesystem operations, RTC parsing and empty
raw-USB discovery with real event waits. Android touch/gamepad input remains the
controller path. JPEG decoding and PNG encoding have pixel-level tests on host
and a separate ARM64/Bionic test target. See
[service contracts](tools/README-service-contracts.md) for the remaining UI,
voice and online limitations.

The loader enumerates unresolved imports before allocating the image or starting
the renderer. `--check-imports` exits after validating the image metadata and
payload extent without executing game code. The local source audit can read the
user's original SELF files; the live loader also checks modules only present on
the device. Game-derived inventories stay outside the repository and CI. The
Android resolver test opens the actual APK library and checks provider cases
generated from the port's public source declarations. See
[import audit](tools/README-import-audit.md). Neither registration nor an import
count certifies gameplay.

The CI gates include the existing six launcher/PKG/touch integration tests and
three tests for applying screenshot policy on the UI thread and handling timeout,
the new host contract tests, the packaged FEX regression, the actual linked
resolver and JPEG/PNG execution on Bionic ARM64. The linked test extracts real
system-library dependencies from the pinned official Android image using
`fetch-bionic-runtime.py --platform-libraries`; those test libraries are never
packaged in the app.

The delivered APK was built from functional commit
`fad91389a5c4cf3d75c30a8fd6c908063a9c023c`. Its
[ARM64 build and package audit](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46093881851/job/140820735979)
and [native ARM64/Bionic execution](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46093881851/job/140822669824)
passed. The latter ran the FEX library extracted from that APK, including the
PRT/heap regression, real control/shutdown hooks and x86 libunwind restoration.
The actual game library resolved all **2,041 of 2,041** public source providers
(2,038 functions and three data bindings) with zero registration failures and
no registration-created threads. JPEG and PNG behavior tests also exited zero
under Bionic ARM64. This checks registration and the exercised contracts, not
whether every function has complete console behavior or the game renders.

An earlier Android run passed all nine integration tests and the log-export
smoke. A repeat exposed a controls-test synchronization race: the test inspected
a view before layout and did not clean up when setup failed. Test-only commit
`fd2ce7297479eaa744033a080a8b7cf903d020f5` waits for actual creation/layout/destruction
events with finite deadlines, retaining all control assertions. The production
sources used by the delivered APK are unchanged. The
[synchronized Android 15 launcher job](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46094805485/job/140823608361)
then passed **OK (9 tests)** and the complete selector, controls, diagnostics and
log-export smoke. The exported document contained the session and Vulkan records.

The [Linux build and AppImage smoke](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46093887166)
also passed after correcting an ambiguous Vulkan handle reset found by the
compiler during the first attempt.

The signed **Driveclub-Android-0.7-Turnip-FEX-arm64.apk** is **17,246,768 bytes**,
SHA-256 `df5b7fde6f68cd4d2c45629ab4a92188eb419e35d91e9a291dbb64e5c6aaa023`.
Its certificate matches the delivered 0.6 certificate, package ID remains
`org.driveclub.port`, and versionCode increases from 6 to 7. All 28 non-signature
ZIP entries match the tested CI APK, and the full APK audit passed after signing.
The exact Turnip asset is unchanged. No original game executable, archive or
prepared image is included. Menu, first rendered game frame and gameplay still
require observation on the Android device with the user's content.

#### Android 0.6 memory regression

All three jobs passed in the
[0.6 validation run](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46088122623):
the [ARM64 APK audit](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46088122623/job/140802423737),
[six Android 15 integration tests and launcher smoke checks](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46088122623/job/140802424042),
and [native ARM64/Bionic FEX ABI and heap regression](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46088122623/job/140804435147).
The functional source commit is `7ad4782d7ec5215e58c867ba317a4476384a6a30`.
The delivered 0.6 APK is 17,209,904 bytes, SHA-256
`15e49e45b1eacbf92f722d8c2331790cfec503e605f8639a042cc2f211e117de`.
Its signature matches the delivered 0.5 certificate, the package ID is unchanged,
and versionCode increases from 5 to 6. All 28 non-signature ZIP entries match the
CI APK, and the audit passed again after private signing. The subsequent device
log confirms successful fallback mappings and progress to PRT initialization.

The failing device run mapped MainHeap at `0x2000000000` (530 MiB) and
VideoPrivate at `0x5000000000` (3674 MiB), but failed to map FlexHeap at
`0xf000000000` (338 MiB) and MagicMemory at `0xa000000000` (176 MiB). The
successful addresses are below 512 GiB and the failed ones are above it. This
is consistent with a 39-bit host address space; the old log discarded the
underlying `mmap` errno, so it does not independently measure the device's VA width.

Inspection of the supplied 1.28 executable confirms that the four boot mappings
pass guest flags `0`, and the game reloads the bases through the output pointers
before constructing its heaps. Those bases are hints, not fixed guest mappings.
The faulting return offset `0x7eb837` follows a `memmove` call whose destination
comes from the heap allocator. The correction therefore belongs in the runtime's
non-fixed mapping path; it does not require patching the game executable or
rewriting guest pointers.

Version 0.6 first tries the guest's non-fixed hint with `MAP_FIXED_NOREPLACE`.
If that address is unavailable, it searches from 384 GiB, skips both guest and
native host mappings, and confirms the chosen range with the same atomic
no-overwrite operation. This keeps the 64 GiB fixed PRT alias window available.
Only a successful mapping changes the guest's output pointer; fixed requests
retain their exact-address semantics. The direct and flexible budgets are
unchanged. Failure logs now retain the host errno, range, protection and backing
offset, and a successful change records both the hint and the returned address.

The regression tests reproduce the four full heap sizes with only the host
mapping failures above `2^39` simulated. Successful mappings and backing storage
remain real. The ARM64 test links the same Bionic runtime archive as the app and
uses FEX from the built APK: x86-64 code reloads the returned FlexHeap address,
calls Bionic `memmove` at `FlexHeap + 0x020000cc`, and verifies the same bytes
through the renderer's backing-memory API. It also checks disjoint heaps, the
unchanged 5056 MiB direct-memory budget, 2 MiB direct alignment, the fixed alias
at 64 GiB and release of its shared backing. No game executable or assets are
included in these tests. The simulated ceiling is a linker wrapper in the test
only, not an APK setting.

The previous 0.5 evidence below remains useful for features unchanged by the fix.

The 0.5 validation records are the
[ARM64 APK audit and native Bionic/FEX run](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46082315169)
and the [Android 15 integration, controls and log-export job](https://github.com/erickmendes22/driveclub-recomp-Arm64-Aot-/actions/runs/46083788175/job/140788571573).
The delivered app was built at `bb85d0b4286207c3edc8efb4412dfaac1d75fadf`;
subsequent changes for the successful emulator run affect only the smoke script
and instrumentation diagnostics, not the app's code or assets. After private
signing, the APK was audited again and its non-signature payload matched the CI
APK. The delivered APK is 17,209,904 bytes, SHA-256
`9edb86a8540365b1dde24f308e7aa8c57fa08394774c1e4c10539efbd479ccf2`.

Run the host contract tests from the repository root without game files:

    mkdir -p out/android-tests
    c++ -std=c++20 tests/test_update_metadata.cpp launcher/prepare.cpp -o out/android-tests/test-metadata
    out/android-tests/test-metadata
    cc -std=c11 -D__ANDROID__ -DDRIVECLUB_ANDROID_RUNTIME=1 -I. -Isrc \
      tests/test_android_runtime_io.c src/runtime_file.c src/runtime_pad_android.c \
      -pthread -lm -o out/android-tests/test-android-io
    out/android-tests/test-android-io
    cc -std=c11 -O2 -ffunction-sections -fdata-sections -pthread \
      tests/test_runtime_memory.c -Wl,--gc-sections -o out/android-tests/test-runtime-memory
    out/android-tests/test-runtime-memory

These cover metadata, large-file descriptor I/O, directory/stat handling, read-only
content, save paths, pad input, and virtual-range naming/bounds/backing offsets.
`verify-apk.py` audits the actual packaged ARM64 ELF files, JNI/CPU exports, Android
dependency closure, selected-driver linkage, the exact bundled Turnip asset and
16 KiB load alignment; it also rejects packaged game data.

Run the real-format package tests and generate the Android test assets:

    bash android/tools/build-pkg.sh --test-only
    bash android/tools/build-pkg.sh --fixtures
    bash android/tools/test-vulkan-dispatch.sh

The seven Rust tests exercise encrypted/compressed extraction, update overlays,
wrong title/unsupported formats, parser bounds, cancellation/corruption rollback,
offsets beyond 4 GiB and changed-input rejection. They passed locally during 0.5
development. The generator writes three 384 KiB synthetic PKGs to
`out/pkg-fixtures`: base, update and an extraction-stage corrupt case. These
contain no game code and are included only in the instrumentation test APK.
The Vulkan dispatch test uses controlled host loaders to check selected-driver
routing, direct-call forwarding, switching/lifetime and blocked silent fallback;
it does not run the actual Turnip GPU driver.

For the Android 15 x86_64 emulator integration tests, build the matching installer
archive and test APK (the game runtime is intentionally ARM64-only):

    bash android/tools/build-pkg.sh --abi x86_64
    python3 android/tools/fetch-turnip.py
    (cd android && ./gradlew assembleDebug assembleDebugAndroidTest -PlauncherTestAbi=x86_64)
    (cd android && ./gradlew connectedDebugAndroidTest -PlauncherTestAbi=x86_64)

Run `--fixtures` first as above. The six instrumented tests comprise three real
touch-stream/control tests and three JNI package/source tests: simultaneous
steering and pedals, independent pointer release, focus/cancel/menu transitions,
base/update publication, cancellation/corruption recovery, saves preservation and
a unified folder with no separate update. All six passed on the Android 15
emulator during 0.5 validation; they do not execute the original game or validate
device rendering. The workflow
also runs the launcher/log-export smoke checks through `android/smoke-launcher.sh`.

Build the FEX ABI test against the backend extracted from the APK:

    android/tools/build-runtime-core.sh
    mkdir -p out/fex-test
    unzip -jo android/build/outputs/apk/debug/driveclub-android-debug.apk \
      'lib/arm64-v8a/libbbcpu.so' 'lib/arm64-v8a/libc++_shared.so' -d out/fex-test
    "$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang++" \
      -std=c++20 tests/test_android_fex.cpp out/android-runtime/libdriveclub-runtime.a \
      -Wl,--gc-sections -Wl,--wrap=mmap -Wl,--wrap=guest_cpu_call -Wl,-z,max-page-size=16384 -Lout/fex-test -lbbcpu -o out/fex-test/test-fex

For a host-side run, obtain the pinned official Android API 30 ARM64 Bionic runtime
with `fetch-bionic-runtime.py`. Extraction needs `debugfs` from `e2fsprogs` and about
4 GB of temporary disk space. An x86_64 host also needs `qemu-aarch64` or
`qemu-aarch64-static`:

    python3 android/tools/fetch-bionic-runtime.py --output out/android-bionic
    python3 android/tools/run-bionic-test.py --runtime out/android-bionic \
      --qemu /path/to/qemu-aarch64-static out/fex-test/test-fex

QEMU **10.0.13** was validated with this synthetic ABI test and API 30 Bionic.
QEMU 7.2 failed during FEX's high-address allocator setup; do not weaken the
allocator to work around that emulator limitation. On a native ARM64 Linux runner,
omit `--qemu`. On an ARM64 Android device, the test directory can instead be pushed
with `adb` and the binary run with its directory in `LD_LIBRARY_PATH`.

The test exercises integer/XMM arguments, host thunks, a nested guest callback,
code invalidation, the production low-address allocator and the heap regression
described above. QEMU execution,
native ARM64 execution and the launcher emulator test are separate checks; none
runs the original game or validates Vulkan rendering. CI runs the FEX test against
the backend extracted from its own APK. Its Android 15 x86_64 emulator job builds
with `-PlauncherTestAbi=x86_64` for launcher, controls and PKG/source integration;
that APK does not contain the ARM64 game runtime.

### Source bases

The CPU adapter and assembly call bridge come from
[seregasmith/ARM_linux_driveclub-recomp](https://github.com/seregasmith/ARM_linux_driveclub-recomp/tree/562f993c10b022aaf69be0271cd1c3cd287b040c)
at `562f993c10b022aaf69be0271cd1c3cd287b040c`. FEX itself is pinned to
`1c4f04b71a4d33091183fd7e1a2c09e6823d27fd`; `build-fex.sh` applies
`cpu/fex-host-pages.patch` to that revision. The Bionic CMake integration and
`getdents64` compatibility header come from
[erickmendes22/gow3_android_daedalus_fork](https://github.com/erickmendes22/gow3_android_daedalus_fork/tree/b3a7c3d5e916cf8f4622192c0faa9383ebd77c00)
at `b3a7c3d5e916cf8f4622192c0faa9383ebd77c00`; its dependency-build approach also
informs the Android renderer build. The launcher layout and Gradle wrapper follow
[ShadowOfTheColossus-Android-Aot](https://github.com/erickmendes22/ShadowOfTheColossus-Android-Aot).

The PKG/PFS parser is `videobitva/orbis` at
`13f1294a87a53d54f82feec56acbfd03f50667a9`, the revision used by the GoW3 Bionic
PKG build. `android/pkg/vendor/SOURCE.md` records provenance and local hardening;
the MIT and Apache-2.0 license texts are beside it. AdrenoTools is pinned to
`8fae8ce254dfc1344527e05301e43f37dea2df80` and liblinkernsbypass to
`aa3975893d83ef1bc84c321ec60c65fbf1287887`; source changes and BSD-2-Clause licenses
are recorded in `android/third_party/adrenotools/UPSTREAM.md` and that source tree.

The Turnip binary is StevenMXZ's `v39` release asset **721176461**, SHA-256
`bd457b30f195cf93a334b5302c221b1b5cb59c79c485935decf95d560a38c8a2`.
Its Mesa identifier is `27.0.0-devel (git-2648b2059f)`.
`android/third_party/turnip-gen8-v39-patched/{package.json,provenance.json,NOTICE.txt}`
records the exact asset, upstream source links and compatibility caveats; Mesa,
LLVM/libc++ and publisher recipe license notices are included in the same
directory. The release is pinned by binary hash; the publisher's recipe is not
claimed to reproduce it byte for byte.

### Android FSR 4.1.2 Lite (experimental)

Run `python3 android/tools/lite720.py` with Python 3.12 and spirv-tools before
configuring the ARM64 build. The script verifies Git blobs against
`android/tools/lite-pins.json` and builds a single 1280 × 720 tier. The runtime
uses the Vulkan recorder and QNN adapter from [Bannerlator 3.3.2](https://github.com/The412Banner/Bannerlator/tree/8c19d0876b65e382fc9cb8b186ac9f108c7ab2b7/app/src/main/cpp/neuralscale)
and [Winlator-NeuralScale v6](https://github.com/michaelisomer-cyber/Winlator-NeuralScale/tree/6d102e3386093368311ae5a1592a44b04d535591)
by michaelisomer-cyber (GPL-3.0). The 720p transformation follows their
build_fsr412_lite_tiers.py, adjusted for page-aligned v6 assets. The APK carries
the upstream notices, AMD license and zstd license. The optional Qualcomm AI
Runtime pack is supplied separately under its own terms by the Bannerlator
content repository. Downloading it is not required for GPU mode.

Select Lite GPU or NPU in the graphics settings. Both use the quality input
and lock output to 720p. The optional HTP path runs asynchronously. Check
GPU_LITE in the exported log for actual backend and output. Test both paths
on the same race with the same driver, including camera cuts and high-speed
motion. Compare against FSR 3.1 Quality with the output also set to 720p.
