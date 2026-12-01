cmake_minimum_required(VERSION 3.20)
project(ngb_vr_host_checks C CXX)

enable_testing()
get_filename_component(NGB_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

add_executable(ngb_vr_host_checks
    "${NGB_ROOT}/src/vr/bridge.cpp"
    "${NGB_ROOT}/src/vr/bridge_checks.cpp")
target_include_directories(ngb_vr_host_checks PRIVATE "${NGB_ROOT}/src")
target_compile_features(ngb_vr_host_checks PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(ngb_vr_host_checks PRIVATE /W4)
else()
    target_compile_options(ngb_vr_host_checks PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME ngb_vr_host_checks COMMAND ngb_vr_host_checks)

add_executable(ngb_vr_program_checks
    "${NGB_ROOT}/src/vr/bridge.cpp"
    "${NGB_ROOT}/src/vr/program_checks.cpp"
    "${NGB_ROOT}/src/d3d/gpu/shaders.cpp")
target_compile_definitions(ngb_vr_program_checks PRIVATE NGB_VR=1)
target_include_directories(ngb_vr_program_checks PRIVATE "${NGB_ROOT}/src" "${NGB_ROOT}/src/d3d")
target_compile_features(ngb_vr_program_checks PRIVATE cxx_std_20)
add_test(NAME ngb_vr_program_checks COMMAND ngb_vr_program_checks)

find_package(SDL2 QUIET)
if(SDL2_FOUND)
    add_executable(ngb_vr_input_checks
        "${NGB_ROOT}/src/vr/input_checks.cpp"
        "${NGB_ROOT}/src/vr/controller.cpp"
        "${NGB_ROOT}/src/vr/recenter.cpp"
        "${NGB_ROOT}/src/vr/sfvr/src/sfvr_view.c"
        "${NGB_ROOT}/src/vr/sfvr/src/sfvr_haptics.c"
        "${NGB_ROOT}/xboxrecomp/src/input/xinput_device.c")
    target_compile_definitions(ngb_vr_input_checks PRIVATE NGB_VR)
    target_include_directories(ngb_vr_input_checks PRIVATE "${NGB_ROOT}/src"
        "${NGB_ROOT}/xboxrecomp/src" "${NGB_ROOT}/xboxrecomp/include" "${NGB_ROOT}/src/vr/sfvr/include")
    target_compile_features(ngb_vr_input_checks PRIVATE cxx_std_20)
    target_link_libraries(ngb_vr_input_checks PRIVATE SDL2::SDL2)
    add_test(NAME ngb_vr_input_checks COMMAND ngb_vr_input_checks)
    if(NGB_FRAME_OPENXR_INCLUDE_DIR)
        add_executable(ngb_vr_action_checks
            "${NGB_ROOT}/src/vr/action_checks.cpp"
            "${NGB_ROOT}/src/vr/openxr_input.cpp"
            "${NGB_ROOT}/src/vr/controller.cpp"
            "${NGB_ROOT}/src/vr/sfvr/src/sfvr_view.c"
            "${NGB_ROOT}/src/vr/sfvr/src/sfvr_haptics.c"
            "${NGB_ROOT}/xboxrecomp/src/input/xinput_device.c")
        target_compile_definitions(ngb_vr_action_checks PRIVATE NGB_VR)
        target_include_directories(ngb_vr_action_checks PRIVATE "${NGB_ROOT}/src"
            "${NGB_ROOT}/xboxrecomp/src" "${NGB_ROOT}/xboxrecomp/include"
            "${NGB_ROOT}/src/vr/sfvr/include" "${NGB_FRAME_OPENXR_INCLUDE_DIR}")
        target_compile_features(ngb_vr_action_checks PRIVATE cxx_std_20)
        target_link_libraries(ngb_vr_action_checks PRIVATE SDL2::SDL2)
        add_test(NAME ngb_vr_action_checks COMMAND ngb_vr_action_checks)
    endif()
else()
    message(STATUS "SDL2 missing: production input checks need the SDL2 development package")
endif()
