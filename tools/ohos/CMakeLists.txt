# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.28)
list(PREPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/cmake")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES CMAKE_MODULE_PATH)
project(EglantineOHOS LANGUAGES C CXX ASM)
include(CMakeDependentOption)
include(CheckCXXSourceCompiles)

if(CMAKE_CROSSCOMPILING OR NOT CMAKE_HOST_SYSTEM_NAME MATCHES "^(HarmonyOS|OHOS|OpenHarmony)$")
    message(FATAL_ERROR "Build on the ARM64 HarmonyOS host")
endif()
check_cxx_source_compiles("
#if !defined(__aarch64__) || !defined(__OHOS__)
#error Expected the native ARM64 OHOS toolchain
#endif
int main() { return 0; }" OHOS_NATIVE_ARM64)
if(NOT OHOS_NATIVE_ARM64)
    message(FATAL_ERROR "Expected an aarch64-linux-ohos compiler")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(BUILD_TESTING OFF)
set(ARCHITECTURE arm64)
set(ARCHITECTURE_arm64 ON)
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(CXX_CLANG ON)
endif()
set(DYNARMIC_ENABLE_NO_EXECUTE_SUPPORT ON CACHE BOOL "Separate code writes from execution")
get_filename_component(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(OHOS_DEPS "" CACHE PATH "Extracted verified sources")
if(NOT EXISTS "${OHOS_DEPS}/boost-1.92.0/libs/config/include/boost/config.hpp")
    message(FATAL_ERROR "Prepare the pinned archives with tools/ohos/build.py first")
endif()
add_subdirectory("${OHOS_DEPS}/fmt-12.1.0" fmt EXCLUDE_FROM_ALL)
add_subdirectory("${OHOS_DEPS}/oaknut-2.0.3" oaknut EXCLUDE_FROM_ALL)
add_subdirectory("${OHOS_DEPS}/Catch2-3.13.0" catch2 EXCLUDE_FROM_ALL)
file(GLOB boost_headers LIST_DIRECTORIES true
    "${OHOS_DEPS}/boost-1.92.0/libs/*/include"
    "${OHOS_DEPS}/boost-1.92.0/libs/numeric/*/include")
add_library(ohos_boost_headers INTERFACE)
add_library(Boost::headers ALIAS ohos_boost_headers)
target_include_directories(ohos_boost_headers SYSTEM INTERFACE ${boost_headers})

add_library(common STATIC test_log.cpp)
target_include_directories(common PUBLIC "${ROOT}/src")
target_compile_definitions(common PUBLIC ARCHITECTURE_arm64=1)
target_compile_options(common PUBLIC -fexperimental-library)
target_link_libraries(common PUBLIC fmt::fmt Boost::headers)
add_subdirectory("${ROOT}/src/dynarmic" dynarmic)

add_library(ohos_vk_headers INTERFACE)
target_include_directories(ohos_vk_headers SYSTEM INTERFACE
    "${OHOS_DEPS}/Vulkan-Headers-1.4.345/include"
    "${OHOS_DEPS}/Vulkan-Utility-Libraries-1.4.345/include"
    "${OHOS_DEPS}/VulkanMemoryAllocator-3.3.0/include")

add_library(ohos_clock OBJECT tests/clock.S)
find_program(OHOS_OBJCOPY llvm-objcopy REQUIRED)
add_executable(ohos_core_tests
    tests/arm64.cpp
    $<TARGET_OBJECTS:ohos_clock>
    tests/host_memory.cpp
    tests/nx_catalog.cpp
    "${ROOT}/src/tests/core/dynarmic.cpp"
    "${ROOT}/src/tests/core/nx2_frame_interval.cpp"
    "${ROOT}/src/tests/core/nx2_movie_pacing.cpp"
    "${ROOT}/src/tests/video_core/nx2_present.cpp"
    "${ROOT}/src/tests/video_core/nvn_storage_descriptor.cpp"
    "${ROOT}/src/common/host_memory.cpp"
    "${ROOT}/src/common/page_table.cpp"
    "${ROOT}/src/common/sparse_large_vector.cpp"
    "${ROOT}/src/tests/common/host_memory.cpp"
    "${ROOT}/src/video_core/nvn/queue_sync.cpp"
    "${ROOT}/src/tests/nvn/queue_sync.cpp"
    "${ROOT}/src/tests/nvn/types.cpp"
    "${ROOT}/src/common/cityhash.cpp"
    "${ROOT}/src/video_core/nvn/submit_hashes.cpp")
set_source_files_properties(tests/nx_catalog.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${ROOT}/externals/nxformat"
    COMPILE_DEFINITIONS "EGLANTINE_NX_FIXTURE_DIR=\"${ROOT}/src/tests/core/nx_fixtures\"")
add_custom_command(TARGET ohos_core_tests POST_BUILD
    COMMAND "${OHOS_OBJCOPY}" -O binary --only-section=.rodata.ohos_clock
            $<TARGET_OBJECTS:ohos_clock> "${CMAKE_CURRENT_BINARY_DIR}/clock.nro"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/clock.nro" VERBATIM)
target_compile_options(ohos_core_tests PRIVATE -ffunction-sections -fdata-sections)
target_link_options(ohos_core_tests PRIVATE LINKER:--gc-sections)
target_link_libraries(ohos_core_tests PRIVATE dynarmic Catch2::Catch2WithMain ohos_vk_headers)

add_library(ohos_wsi OBJECT
    "${ROOT}/src/common/dynamic_library.cpp"
    "${ROOT}/src/video_core/vulkan_common/vulkan_wrapper.cpp"
    "${ROOT}/src/video_core/vulkan_common/vulkan_surface.cpp"
    "${ROOT}/src/video_core/vulkan_common/vulkan_instance.cpp"
    "${ROOT}/src/video_core/vulkan_common/vulkan_library.cpp")
target_link_libraries(ohos_wsi PUBLIC common ohos_vk_headers ${CMAKE_DL_LIBS})
add_library(ohos_input STATIC input/port.cpp
    "${ROOT}/src/input_common/drivers/keyboard.cpp"
    "${ROOT}/src/input_common/input_engine.cpp"
    "${ROOT}/src/common/param_package.cpp"
    "${ROOT}/src/common/uuid.cpp")
target_include_directories(ohos_input PRIVATE "${ROOT}/ohos/entry/src/main/cpp")
target_link_libraries(ohos_input PRIVATE common)
target_compile_options(ohos_input PRIVATE -fno-exceptions -ffunction-sections -fdata-sections
    -fvisibility=hidden -fvisibility-inlines-hidden)
add_library(eglantine_presenter SHARED presenter/presenter.cpp presenter/gradient.cpp
    presenter/gradient.S $<TARGET_OBJECTS:ohos_input>)
target_link_libraries(eglantine_presenter PRIVATE ohos_wsi dynarmic)
foreach(component ohos_wsi eglantine_presenter)
    target_compile_options(${component} PRIVATE -ffunction-sections -fdata-sections
        -fvisibility=hidden -fvisibility-inlines-hidden)
endforeach()
target_link_options(eglantine_presenter PRIVATE LINKER:--gc-sections,--exclude-libs,ALL,-z,defs)
add_executable(ohos_presenter presenter/main.cpp)
target_link_libraries(ohos_presenter PRIVATE ${CMAKE_DL_LIBS} native_image native_window native_buffer)
add_dependencies(ohos_presenter eglantine_presenter)
add_executable(ohos_cpu cpu/main.cpp)
add_executable(ohos_gpu gpu/main.cpp)
target_link_libraries(ohos_gpu PRIVATE vulkan)
set(OHOS_SHADER_INCLUDE "" CACHE PATH "Generated Eglantine shader headers")
if(OHOS_SHADER_INCLUDE)
    target_compile_definitions(ohos_gpu PRIVATE EGLANTINE_NV_PROBE=1)
    target_include_directories(ohos_gpu PRIVATE "${OHOS_SHADER_INCLUDE}")
endif()
foreach(probe ohos_cpu ohos_gpu ohos_presenter)
    target_compile_options(${probe} PRIVATE -Wall -Wextra -Werror)
endforeach()
