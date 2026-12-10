#!/usr/bin/env bash
# Host-only synchronization regression dependency. Vulkan SDK 1.4.335.0 is
# pinned because older distro layers assume ordering between rendering instances
# and cannot detect the missing STORE -> LOAD/CLEAR dependency under test.
# No Android runtime, production headers, Vulkan loader or ICD is installed here.
set -Eeuo pipefail
trap 'printf "Validation layer build failed at line %s\n" "$LINENO" >&2' ERR

cd "$(dirname "$0")/../.."
project=$PWD
validation_root=${DRIVECLUB_VALIDATION_ROOT:-$project/out/validation-layer}
prefix=$validation_root/prefix
source_root=$validation_root/source
build_root=$validation_root/build
jobs=${CMAKE_BUILD_PARALLEL_LEVEL:-2}
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] || { echo "Invalid CMAKE_BUILD_PARALLEL_LEVEL" >&2; exit 1; }
(( jobs <= 2 )) || jobs=2

case "$(uname -s):$(uname -m)" in
    Linux:x86_64) ;;
    *) echo "This validation-layer helper targets the Linux x86-64 CI runner" >&2; exit 1 ;;
esac
for dependency in git cmake ninja python3 cc c++ sha256sum; do
    command -v "$dependency" >/dev/null || { echo "Missing host dependency: $dependency" >&2; exit 1; }
done

# The installed prefix alone is sufficient for the CI cache. Check its identity
# and content before returning; source trees and object files need not be cached.
script_identity=$(sha256sum "$project/android/tools/fetch-validation-layer.sh" | cut -d' ' -f1)
if [[ -f "$prefix/.driveclub-validation-complete" && -f "$prefix/.installed.sha256" ]] &&
   [[ "$(<"$prefix/.driveclub-validation-complete")" == "$script_identity" ]] &&
   (cd "$prefix" && sha256sum --check --status .installed.sha256); then
    printf 'Using cached VVL 1.4.335.0: %s\n' "$prefix"
    exit 0
fi

# Avoid importing a caller's Android toolchain or target library search paths.
unset CC CXX CFLAGS CXXFLAGS CPPFLAGS LDFLAGS CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH
unset CMAKE_TOOLCHAIN_FILE CMAKE_PREFIX_PATH PKG_CONFIG_PATH PKG_CONFIG_LIBDIR PKG_CONFIG_SYSROOT_DIR
mkdir -p "$prefix" "$source_root" "$build_root"

fetch() {
    local name=$1 repository=$2 commit=$3
    local directory=$source_root/$name
    if [[ ! -d "$directory/.git" ]]; then
        git init --quiet "$directory"
        git -C "$directory" remote add origin "$repository"
    fi
    [[ "$(git -C "$directory" remote get-url origin)" == "$repository" ]] || {
        echo "Unexpected source remote: $directory" >&2; exit 1;
    }
    if ! git -C "$directory" cat-file -e "$commit^{commit}" 2>/dev/null; then
        git -C "$directory" fetch --quiet --depth=1 origin "$commit"
    fi
    git -c advice.detachedHead=false -C "$directory" checkout --quiet --detach "$commit"
    [[ "$(git -C "$directory" rev-parse HEAD)" == "$commit" ]] || {
        echo "Source commit mismatch: $directory" >&2; exit 1;
    }
}

build_install() {
    local name=$1
    shift
    printf 'Building host validation dependency: %s (at most %s jobs)\n' "$name" "$jobs"
    cmake -S "$source_root/$name" -B "$build_root/$name" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cc -DCMAKE_CXX_COMPILER=c++ \
        -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
        -DCMAKE_PREFIX_PATH="$prefix" -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
        -DBUILD_SHARED_LIBS=OFF -DUPDATE_DEPS=OFF "$@" \
        >"$build_root/$name-configure.log" 2>&1 || {
            tail -80 "$build_root/$name-configure.log" >&2; exit 1;
        }
    cmake --build "$build_root/$name" --parallel "$jobs" \
        >"$build_root/$name-build.log" 2>&1 || {
            tail -80 "$build_root/$name-build.log" >&2; exit 1;
        }
    cmake --install "$build_root/$name" \
        >"$build_root/$name-install.log" 2>&1 || {
            tail -80 "$build_root/$name-install.log" >&2; exit 1;
        }
}

# VVL's SDK 1.4.335.0 known_good.json, with release tags resolved to immutable
# commit IDs. Tests, WSI dependencies, shader compiler and loader are not needed.
fetch Vulkan-ValidationLayers https://github.com/KhronosGroup/Vulkan-ValidationLayers.git \
    2e94023f2581aaa7f5a4d6fe0ee670d9b5e10187
fetch Vulkan-Headers https://github.com/KhronosGroup/Vulkan-Headers.git \
    2fa203425eb4af9dfc6b03f97ef72b0b5bcb8350
fetch Vulkan-Utility-Libraries https://github.com/KhronosGroup/Vulkan-Utility-Libraries.git \
    c010c19e796035e92fb3b0462cb887518a41a7c1
fetch SPIRV-Headers https://github.com/KhronosGroup/SPIRV-Headers.git \
    b824a462d4256d720bebb40e78b9eb8f78bbb305
fetch SPIRV-Tools https://github.com/KhronosGroup/SPIRV-Tools.git \
    262bdab48146c937467f826699a40da0fdfc0f1a

build_install Vulkan-Headers -DVULKAN_HEADERS_ENABLE_TESTS=OFF -DVULKAN_HEADERS_ENABLE_MODULE=OFF
build_install Vulkan-Utility-Libraries -DBUILD_TESTS=OFF -DVUL_CODEGEN=OFF
build_install SPIRV-Headers -DSPIRV_HEADERS_SKIP_EXAMPLES=ON
build_install SPIRV-Tools -DSPIRV-Headers_SOURCE_DIR="$source_root/SPIRV-Headers" \
    -DSPIRV_WERROR=OFF -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON
# The layer is used by six tiny host regressions. -O1 keeps generated validation
# code cheaper to compile within the CI memory budget; Android renderer flags
# and the dependency builds above are unchanged.
build_install Vulkan-ValidationLayers -DBUILD_TESTS=OFF -DBUILD_WERROR=OFF -DVVL_CODEGEN=OFF \
    "-DCMAKE_C_FLAGS_RELEASE=-O1 -DNDEBUG" "-DCMAKE_CXX_FLAGS_RELEASE=-O1 -DNDEBUG" \
    -DBUILD_WSI_XCB_SUPPORT=OFF -DBUILD_WSI_XLIB_SUPPORT=OFF \
    -DBUILD_WSI_XLIB_XRANDR_SUPPORT=OFF -DBUILD_WSI_WAYLAND_SUPPORT=OFF

python3 - "$prefix" <<'PY'
import json
import pathlib
import sys

prefix = pathlib.Path(sys.argv[1])
manifest = prefix / "share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json"
data = json.loads(manifest.read_text())
assert data["layer"]["name"] == "VK_LAYER_KHRONOS_validation", "Unexpected validation layer"
assert data["layer"]["api_version"] == "1.4.335", "Unexpected validation layer version"
assert (prefix / "lib/libVkLayer_khronos_validation.so").is_file(), "Missing layer binary"
assert "syncval_load_op_after_store_op_validation" in manifest.read_text(), "Missing boundary diagnostic"
PY
(
    cd "$prefix"
    sha256sum lib/libVkLayer_khronos_validation.so \
        share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json \
        include/vulkan/vulkan_core.h > .installed.sha256
)
printf '%s\n' "$script_identity" > "$prefix/.driveclub-validation-complete"
printf 'VVL 1.4.335.0 installed in isolated prefix: %s\n' "$prefix"
