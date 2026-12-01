# Cross-build Ninja Gaiden Black for the Steam Frame's native AArch64 Linux.
# build.sh fetches the Steam Runtime sysroot and sets NGB_FRAME_SYSROOT.

if(NOT DEFINED ENV{NGB_FRAME_SYSROOT} OR NOT IS_DIRECTORY "$ENV{NGB_FRAME_SYSROOT}/usr/include")
    message(FATAL_ERROR "Set NGB_FRAME_SYSROOT to the extracted sniper ARM64 sysroot (tools/steam_frame/build.sh)")
endif()
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER "${CMAKE_CURRENT_LIST_DIR}/zig-cc")
set(CMAKE_CXX_COMPILER "${CMAKE_CURRENT_LIST_DIR}/zig-c++")
set(CMAKE_AR "${CMAKE_CURRENT_LIST_DIR}/zig-ar" CACHE FILEPATH "" FORCE)
set(CMAKE_RANLIB "${CMAKE_CURRENT_LIST_DIR}/zig-ranlib" CACHE FILEPATH "" FORCE)

set(CMAKE_LIBRARY_ARCHITECTURE aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH "$ENV{NGB_FRAME_SYSROOT}")
# Libraries build.sh cross-builds itself (glslang), found before the sysroot's.
if(DEFINED ENV{NGB_FRAME_DEPS})
    list(PREPEND CMAKE_FIND_ROOT_PATH "$ENV{NGB_FRAME_DEPS}")
    list(PREPEND CMAKE_PREFIX_PATH "$ENV{NGB_FRAME_DEPS}")
endif()
# No build-tree runpath: it would point at this PC's sysroot. The libraries
# come from the Steam Runtime on the Frame.
set(CMAKE_SKIP_BUILD_RPATH ON)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(ENV{PKG_CONFIG_SYSROOT_DIR} "$ENV{NGB_FRAME_SYSROOT}")
set(ENV{PKG_CONFIG_LIBDIR} "$ENV{NGB_FRAME_SYSROOT}/usr/lib/aarch64-linux-gnu/pkgconfig:$ENV{NGB_FRAME_SYSROOT}/usr/share/pkgconfig")

# (-fsigned-char -ffp-contract=off: CMakeLists.txt adds them under NGB_STEAM_FRAME)

set(NGB_STEAM_FRAME ON CACHE BOOL "The Steam Frame build (AArch64 Linux)" FORCE)
