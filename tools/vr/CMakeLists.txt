cmake_minimum_required(VERSION 3.20)
project(ngb_vr_host_checks CXX)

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
