#!/usr/bin/env bash
# Cross-build Ninja Gaiden Black for the Steam Frame from WSL x86-64.
#
#   tools/steam_frame/build.sh [--compile-only | --vr | --vr-probe] [work-dir]
#
# With no generated game code it compiles the runtime and every hand-written
# target translation unit using test-only headers in the build tree. Once the
# disc has been processed by tools/pipeline.sh, the default builds and packages
# NinjaGaidenBlack. --vr-probe builds the standalone probe without the disc;
# --vr enables VR for a Frame game package. Packages never contain game data.
set -euo pipefail

src="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"

# Git for Windows writes native drive-letter paths into linked worktrees. WSL
# doesn't resolve those paths from a checkout mounted under /mnt, so fall back
# to the mapped worktree Git directory for package metadata.
git_source() {
    if git -c "safe.directory=$src" -C "$src" rev-parse --show-toplevel >/dev/null 2>&1; then
        git -c "safe.directory=$src" -C "$src" "$@"
        return
    fi
    [[ -f "$src/.git" ]] || { echo "Can't find Git metadata for $src" >&2; return 1; }
    local git_dir
    git_dir="$(sed -n 's/^gitdir: //p' "$src/.git")"
    [[ -n "$git_dir" ]] || { echo "Can't read the worktree Git directory in $src/.git" >&2; return 1; }
    if [[ "$git_dir" =~ ^[A-Za-z]:[/\\] ]]; then
        command -v wslpath >/dev/null || { echo "wslpath is needed to read this Windows worktree from WSL" >&2; return 1; }
        git_dir="$(wslpath -u "$git_dir")"
    elif [[ "$git_dir" != /* ]]; then
        git_dir="$src/$git_dir"
    fi
    git --git-dir="$git_dir" --work-tree="$src" -c "safe.directory=$src" "$@"
}
mode=package
vr=0
probe_only=0
work_arg=
while (($#)); do
    case "$1" in
        --compile-only) mode=compile-only ;;
        --vr) vr=1 ;;
        --vr-probe) mode=vr-probe; vr=1; probe_only=1 ;;
        --help|-h)
            sed -n '2,10p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        --*) echo "Unknown option: $1" >&2; exit 2 ;;
        *)
            [[ -z "$work_arg" ]] || { echo "Only one work directory can be supplied." >&2; exit 2; }
            work_arg="$1"
            ;;
    esac
    shift
done
(( probe_only )) && mode=vr-probe
work="${work_arg:-${NGB_FRAME_WORK:-$HOME/build/ngb-frame}}"
mkdir -p -- "$work"
work="$(cd -- "$work" && pwd)"
cache="$work/cache"
mkdir -p -- "$cache"

disk_report() {
    df -h /mnt/d "$HOME" 2>/dev/null || true
}
cleanup() {
    [[ -n "${sysroot_stage:-}" && -d "$sysroot_stage" ]] && rm -rf -- "$sysroot_stage"
    [[ -n "${download_part:-}" && -f "$download_part" ]] && rm -f -- "$download_part"
    disk_report
}
trap cleanup EXIT INT TERM

free -g
available_gib="$(awk '$1 == "MemAvailable:" { print int($2 / 1024 / 1024) }' /proc/meminfo)"
if (( available_gib < 8 )); then
    echo "Less than 8 GiB of memory is available; wait for the machine to clear before building." >&2
    exit 2
fi
jobs="${NGB_FRAME_JOBS:-8}"
if (( available_gib >= 16 )) && [[ -z "${NGB_FRAME_JOBS:-}" ]]; then
    jobs=12
fi

if [[ -n "${NGB_FRAME_ZIG:-}" ]]; then
    export PATH="$(dirname -- "$NGB_FRAME_ZIG"):$PATH"
fi
command -v cmake >/dev/null
command -v ninja >/dev/null
command -v python3 >/dev/null
command -v curl >/dev/null
command -v sha256sum >/dev/null
command -v zig >/dev/null || { echo "zig 0.16 is not on PATH (or set NGB_FRAME_ZIG)" >&2; exit 2; }
zig_version="$(zig version)"
case "$zig_version" in 0.16|0.16.*) ;; *) echo "Zig 0.16 is required (found $zig_version)" >&2; exit 2 ;; esac

generated=0
if find "$src/src/recomp/gen" -maxdepth 1 -type f -name '*.c' -print -quit 2>/dev/null | grep -q .; then
    generated=1
fi
if [[ "$mode" == package && "$generated" == 0 ]]; then
    if (( vr )); then
        mode=vr-probe
        probe_only=1
        echo "No generated game code is present. Building the standalone Frame VR probe."
    else
        mode=compile-only
        echo "No generated game code is present. Running the non-generated AArch64 compile check."
    fi
fi

third_party="$src/xboxrecomp/third_party"
if [[ ! -f "$third_party/volk/volk.c" ]]; then
    "$third_party/fetch.sh"
fi

sysroot_url="https://repo.steampowered.com/steamrt-images-sniper/snapshots/3.0.20260415.224995/com.valvesoftware.SteamRuntime.Sdk-arm64-sniper-sysroot.tar.gz"
sysroot_sha="8e162d235aeb1e6d283ab028e2c7b933061abc1d59830829c9e311cc73b3dd20"
archive="$cache/sniper-arm64-sysroot-$sysroot_sha.tar.gz"
if [[ ! -f "$archive" ]]; then
    download_part="$archive.part.$$"
    curl --fail --location --retry 3 --output "$download_part" "$sysroot_url"
    mv -- "$download_part" "$archive"
    download_part=
fi
echo "$sysroot_sha  $archive" | sha256sum --check --quiet ||
    { echo "SHA-256 mismatch: Steam Runtime ARM64 sysroot" >&2; exit 2; }
sysroot="$work/sysroot-arm64-$sysroot_sha"
if [[ ! -f "$sysroot/.ngb-sha256" ]]; then
    [[ ! -e "$sysroot" ]] || {
        echo "An incomplete sysroot already exists at $sysroot; move it aside and retry." >&2
        exit 2
    }
    sysroot_stage="$work/.sysroot-stage-$$"
    mkdir -- "$sysroot_stage"
    tar -xzf "$archive" -C "$sysroot_stage"
    python3 "$src/tools/steam_frame/prepare_sysroot.py" "$sysroot_stage"
    printf '%s\n' "$sysroot_sha" > "$sysroot_stage/.ngb-sha256"
    mv -- "$sysroot_stage" "$sysroot"
    sysroot_stage=
fi
export NGB_FRAME_SYSROOT="$sysroot"
export ZIG_GLOBAL_CACHE_DIR="$work/zig-cache" ZIG_LOCAL_CACHE_DIR="$work/zig-cache"

openxr_sha=
openxr_src=
openxr_lib=
if (( vr )); then
    openxr_version=1.1.63
    openxr_sha=5b8dac0608f49498fe8e95f562fe6bcf0bc781e561f137348a8c251d06a88b6f
    openxr_url="https://github.com/KhronosGroup/OpenXR-SDK/archive/refs/tags/release-$openxr_version.tar.gz"
    openxr_archive="$cache/OpenXR-SDK-release-$openxr_version.tar.gz"
    openxr_src="$work/openxr-src"
    openxr_lib="$work/openxr/lib/libopenxr_loader.so.$openxr_version"
    if [[ ! -f "$openxr_lib" || ! -f "$openxr_src/include/openxr/openxr.h" ]]; then
        if [[ ! -f "$openxr_archive" ]]; then
            download_part="$openxr_archive.part.$$"
            curl --fail --location --retry 3 --output "$download_part" "$openxr_url"
            mv -- "$download_part" "$openxr_archive"
            download_part=
        fi
        echo "$openxr_sha  $openxr_archive" | sha256sum --check --quiet ||
            { echo "SHA-256 mismatch: OpenXR SDK $openxr_version" >&2; exit 2; }
        rm -rf -- "$openxr_src" "$work/openxr-build" "$work/openxr"
        mkdir -p -- "$openxr_src"
        tar -xzf "$openxr_archive" -C "$openxr_src" --strip-components=1
        cmake -S "$openxr_src" -B "$work/openxr-build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
            "-DCMAKE_TOOLCHAIN_FILE=$src/tools/steam_frame/linux-arm64-frame.cmake" \
            -DDYNAMIC_LOADER=ON -DBUILD_TESTS=OFF -DBUILD_API_LAYERS=OFF \
            -DBUILD_WITH_WAYLAND_HEADERS=OFF -DBUILD_WITH_XCB_HEADERS=OFF \
            -DBUILD_WITH_SYSTEM_JSONCPP=OFF "-DCMAKE_INSTALL_PREFIX=$work/openxr" -DCMAKE_INSTALL_LIBDIR=lib
        cmake --build "$work/openxr-build" --parallel "$jobs"
        cmake --install "$work/openxr-build"
    fi
fi

# glslang 16 with HLSL, static, as the Android build has it. The sysroot's is
# 12.0, which lacks glslang_shader_set_entry_point (src/d3d/vk/spirv.cpp) and
# isn't in the Steam Runtime that runs the game anyway.
if [[ "$mode" != vr-probe ]]; then
glslang=16.0.0
glslang_sha=172385478520335147d3b03a1587424af0935398184095f24beab128a254ecc7
deps="$work/deps-$glslang"
if [[ ! -f "$deps/lib/libglslang.a" ]]; then
    glslang_archive="$cache/glslang-$glslang.tar.gz"
    if [[ ! -f "$glslang_archive" ]]; then
        download_part="$glslang_archive.part.$$"
        curl --fail --location --retry 3 --output "$download_part"             "https://github.com/KhronosGroup/glslang/archive/refs/tags/$glslang.tar.gz"
        mv -- "$download_part" "$glslang_archive"
        download_part=
    fi
    echo "$glslang_sha  $glslang_archive" | sha256sum --check --quiet ||
        { echo "SHA-256 mismatch: glslang $glslang" >&2; exit 2; }
    rm -rf -- "$work/glslang-src" "$work/glslang-build"
    mkdir -- "$work/glslang-src"
    tar -xzf "$glslang_archive" -C "$work/glslang-src" --strip-components=1
    cmake -S "$work/glslang-src" -B "$work/glslang-build" -G Ninja -DCMAKE_BUILD_TYPE=Release         "-DCMAKE_TOOLCHAIN_FILE=$src/tools/steam_frame/linux-arm64-frame.cmake"         "-DCMAKE_INSTALL_PREFIX=$deps" -DBUILD_SHARED_LIBS=OFF -DENABLE_OPT=OFF -DENABLE_HLSL=ON         -DGLSLANG_TESTS=OFF -DGLSLANG_ENABLE_INSTALL=ON -DENABLE_GLSLANG_BINARIES=OFF >"$work/glslang-build.log"
    cmake --build "$work/glslang-build" --target install --parallel "$jobs" >>"$work/glslang-build.log"
    rm -rf -- "$work/glslang-src" "$work/glslang-build"
fi
export NGB_FRAME_DEPS="$deps"
fi

build="$work/frame"
cmake_args=(
    -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release
    "-DCMAKE_TOOLCHAIN_FILE=$src/tools/steam_frame/linux-arm64-frame.cmake"
    -DNGB_STEAM_FRAME=ON -DNGB_NV2A_VK=ON -DNGB_VR_PROBE_ONLY=OFF
)
if (( vr )); then
    cmake_args+=(-DNGB_VR=ON "-DNGB_FRAME_OPENXR_INCLUDE_DIR=$openxr_src/include")
else
    cmake_args+=(-DNGB_VR=OFF)
fi
if [[ "$mode" == compile-only ]]; then
    cmake_args+=(-DNGB_FRAME_COMPILE_ONLY=ON)
    cmake "${cmake_args[@]}"
    cmake --build "$build" --target ngb_frame_compile_only --parallel "$jobs"
    count="$(find "$build" -type f -name '*.o' | awk '/\/CMakeFiles\/[^/]+\.dir\// { n++ } END { print n+0 }')"
    stub="$build/NinjaGaidenBlack-frame-compile-stub"
    [[ -x "$stub" ]] || { echo "The build-only stub link is missing: $stub" >&2; exit 2; }
    # (one of them is the build tree's stand-in for the generated code, recomp_stub.c)
    echo "Compiled $((count - 1)) non-generated AArch64 translation units and linked them with the test-only stand-in"
    echo "for the generated code into $stub. It can't run the game and is never packaged."
    exit 0
fi

cmake_args+=(-DNGB_FRAME_COMPILE_ONLY=OFF)
if [[ "$mode" == vr-probe ]]; then
    cmake_args+=(-DNGB_VR_PROBE_ONLY=ON)
    cmake "${cmake_args[@]}"
    cmake --build "$build" --target ngb_frame_vr_probe --parallel "$jobs"

    revision="$(git_source rev-parse --short=12 HEAD)"
    working_changes="$(git_source status --porcelain)"
    state=clean
    [[ -z "$working_changes" ]] || state=dirty
    build_id="$revision"
    [[ "$state" == clean ]] || build_id="$revision-dirty-$(date +%Y%m%d-%H%M%S)"
    export NGB_SOURCE_REVISION="$revision" NGB_SOURCE_STATE="$state"

    package="$work/package/NGBFrameVRProbe-$build_id"
    mkdir -p -- "$work/package"
    [[ ! -e "$package" ]] || {
        echo "Package already exists at $package; choose another NGB_FRAME_WORK directory." >&2
        exit 2
    }
    mkdir -p -- "$package/lib" "$package/licenses"
    cp -- "$build/NGBFrameVRProbe" "$package/NGBFrameVRProbe"
    cp -L -- "$openxr_lib" "$package/lib/libopenxr_loader.so.1"
    cp -- "$openxr_src/LICENSE" "$package/licenses/OpenXR.txt"
    chmod +x "$package/NGBFrameVRProbe"
    if strip_tool="$(command -v aarch64-linux-gnu-strip || command -v llvm-strip || true)" && [[ -n "$strip_tool" ]]; then
        "$strip_tool" --strip-debug "$package/NGBFrameVRProbe"
        "$strip_tool" --strip-debug "$package/lib/libopenxr_loader.so.1"
    fi
    python3 "$src/tools/steam_frame/validate_elf.py" --sysroot "$sysroot" \
        --output "$work/ELF-CHECK-$build_id.json" \
        "NGBFrameVRProbe=$package/NGBFrameVRProbe" "libopenxr_loader.so.1=$package/lib/libopenxr_loader.so.1"
    python3 "$src/tools/steam_frame/write_metadata.py" --source "$src" --package "$package" \
        --pin "sysroot=$sysroot_sha" --pin "zig=$zig_version" --pin "openxr-sdk-1.1.63=$openxr_sha"
    echo "Package: $package"
    exit 0
fi

cmake_args+=(-DNGB_VR_PROBE_ONLY=OFF)
cmake "${cmake_args[@]}"
targets=(ninja_gaiden_black)
if (( vr )); then
    targets+=(ngb_frame_vr_probe)
fi
cmake --build "$build" --target "${targets[@]}" --parallel "$jobs"

revision="$(git_source rev-parse --short=12 HEAD)"
working_changes="$(git_source status --porcelain)"
state=clean
[[ -z "$working_changes" ]] || state=dirty
build_id="$revision"
[[ "$state" == clean ]] || build_id="$revision-dirty-$(date +%Y%m%d-%H%M%S)"
export NGB_SOURCE_REVISION="$revision" NGB_SOURCE_STATE="$state"

package_title=NGBFrame
if (( vr )); then
    package_title=NGBFrameVR
fi
package="$work/package/$package_title-$build_id"
mkdir -p -- "$work/package"
[[ ! -e "$package" ]] || {
    echo "Package already exists at $package; choose another NGB_FRAME_WORK directory." >&2
    exit 2
}
mkdir -- "$package" "$package/licenses"
cp -- "$build/NinjaGaidenBlack" "$package/NinjaGaidenBlack"
cp -- "$src/tools/steam_frame/LAUNCH-STEAM-FRAME.sh" "$package/"
if (( vr )); then
    cp -- "$src/tools/steam_frame/LAUNCH-STEAM-FRAME-VR.sh" "$package/LAUNCH-STEAM-FRAME.sh"
fi
chmod +x "$package/NinjaGaidenBlack" "$package/LAUNCH-STEAM-FRAME.sh"
if (( vr )); then
    mkdir -p -- "$package/lib"
    cp -- "$build/NGBFrameVRProbe" "$package/NGBFrameVRProbe"
    cp -L -- "$openxr_lib" "$package/lib/libopenxr_loader.so.1"
fi
if strip_tool="$(command -v aarch64-linux-gnu-strip || command -v llvm-strip || true)" && [[ -n "$strip_tool" ]]; then
    "$strip_tool" --strip-debug "$package/NinjaGaidenBlack"
    if (( vr )); then
        "$strip_tool" --strip-debug "$package/NGBFrameVRProbe"
        "$strip_tool" --strip-debug "$package/lib/libopenxr_loader.so.1"
    fi
fi
for license in "$src/LICENSE" "$src/xboxrecomp/LICENSE" "$src/src/d3d/NOTICE" "$src/src/audio/NOTICE"; do
    [[ -f "$license" ]] && cp -- "$license" "$package/licenses/$(basename "$(dirname "$license")")-$(basename "$license")"
done
if (( vr )); then
    cp -- "$openxr_src/LICENSE" "$package/licenses/OpenXR.txt"
    cp -- "$src/src/vr/sfvr/LICENSE" "$package/licenses/sfvr.txt"
fi
bash -n "$package/LAUNCH-STEAM-FRAME.sh"
elf_args=("NinjaGaidenBlack=$package/NinjaGaidenBlack")
if (( vr )); then
    elf_args+=("NGBFrameVRProbe=$package/NGBFrameVRProbe" "libopenxr_loader.so.1=$package/lib/libopenxr_loader.so.1")
fi
python3 "$src/tools/steam_frame/validate_elf.py" --sysroot "$sysroot" \
    --output "$work/ELF-CHECK-$build_id.json" "${elf_args[@]}"
metadata_args=(--pin "sysroot=$sysroot_sha" --pin "zig=$zig_version")
if (( vr )); then
    metadata_args+=(--pin "openxr-sdk-1.1.63=$openxr_sha")
fi
python3 "$src/tools/steam_frame/write_metadata.py" --source "$src" --package "$package" "${metadata_args[@]}"
echo "Package: $package"
