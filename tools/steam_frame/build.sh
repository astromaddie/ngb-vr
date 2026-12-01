#!/usr/bin/env bash
# Cross-build Ninja Gaiden Black for the Steam Frame from WSL x86-64.
#
#   tools/steam_frame/build.sh [--compile-only] [work-dir]
#
# With no generated game code it compiles the runtime and every hand-written
# target translation unit using test-only headers in the build tree. Once the
# disc has been processed by tools/pipeline.sh, the default builds and packages
# NinjaGaidenBlack. The package never contains the disc or generated code.
set -euo pipefail

src="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
mode=package
if [[ "${1:-}" == "--compile-only" ]]; then
    mode=compile-only
    shift
fi
work="${1:-${NGB_FRAME_WORK:-$HOME/build/ngb-frame}}"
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
    mode=compile-only
    echo "No generated game code is present. Running the non-generated AArch64 compile check."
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

# glslang 16 with HLSL, static, as the Android build has it. The sysroot's is
# 12.0, which lacks glslang_shader_set_entry_point (src/d3d/vk/spirv.cpp) and
# isn't in the Steam Runtime that runs the game anyway.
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

build="$work/frame"
cmake_args=(
    -S "$src" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release
    "-DCMAKE_TOOLCHAIN_FILE=$src/tools/steam_frame/linux-arm64-frame.cmake"
    -DNGB_STEAM_FRAME=ON -DNGB_NV2A_VK=ON
)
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
cmake "${cmake_args[@]}"
cmake --build "$build" --target ninja_gaiden_black --parallel "$jobs"

git_args=(-c "safe.directory=$src" -C "$src")
revision="$(git "${git_args[@]}" rev-parse --short=12 HEAD)"
working_changes="$(git "${git_args[@]}" status --porcelain)"
state=clean
[[ -z "$working_changes" ]] || state=dirty
build_id="$revision"
[[ "$state" == clean ]] || build_id="$revision-dirty-$(date +%Y%m%d-%H%M%S)"
export NGB_SOURCE_REVISION="$revision" NGB_SOURCE_STATE="$state"

package="$work/package/NGBFrame-$build_id"
mkdir -p -- "$work/package"
[[ ! -e "$package" ]] || {
    echo "Package already exists at $package; choose another NGB_FRAME_WORK directory." >&2
    exit 2
}
mkdir -- "$package" "$package/licenses"
cp -- "$build/NinjaGaidenBlack" "$package/NinjaGaidenBlack"
cp -- "$src/tools/steam_frame/LAUNCH-STEAM-FRAME.sh" "$package/"
chmod +x "$package/NinjaGaidenBlack" "$package/LAUNCH-STEAM-FRAME.sh"
if strip_tool="$(command -v aarch64-linux-gnu-strip || command -v llvm-strip || true)" && [[ -n "$strip_tool" ]]; then
    "$strip_tool" --strip-debug "$package/NinjaGaidenBlack"
fi
for license in "$src/LICENSE" "$src/xboxrecomp/LICENSE" "$src/src/d3d/NOTICE" "$src/src/audio/NOTICE"; do
    [[ -f "$license" ]] && cp -- "$license" "$package/licenses/$(basename "$(dirname "$license")")-$(basename "$license")"
done
bash -n "$package/LAUNCH-STEAM-FRAME.sh"
python3 "$src/tools/steam_frame/validate_elf.py" --sysroot "$sysroot" \
    --output "$work/ELF-CHECK-$build_id.json" "NinjaGaidenBlack=$package/NinjaGaidenBlack"
python3 "$src/tools/steam_frame/write_metadata.py" --source "$src" --package "$package" \
    --pin "sysroot=$sysroot_sha" --pin "zig=$zig_version"
echo "Package: $package"