# SPDX-License-Identifier: GPL-3.0-or-later

enable_language(ASM)
add_library(ohos_clock OBJECT "${CMAKE_SOURCE_DIR}/tools/ohos/tests/clock.S")
add_executable(ohos_metadata_test metadata.cpp ../core/file_sys/program_metadata.cpp
    ../core/file_sys/vfs/vfs.cpp $<TARGET_OBJECTS:ohos_clock>)
target_link_libraries(ohos_metadata_test PRIVATE common)
target_compile_options(ohos_metadata_test PRIVATE -ffunction-sections -fdata-sections)
target_link_options(ohos_metadata_test PRIVATE LINKER:--gc-sections)
add_library(ohos_clock_runner STATIC clock_runner.cpp homebrew.cpp vma.cpp $<TARGET_OBJECTS:ohos_clock>)
target_include_directories(ohos_clock_runner PUBLIC "${CMAKE_SOURCE_DIR}/ohos/entry/src/main/cpp")
target_link_libraries(ohos_clock_runner PUBLIC common core input_common frontend_common video_core
    audio_core hid_core network Threads::Threads)
add_executable(ohos_boot_test cli.cpp frame.cpp)
target_link_libraries(ohos_boot_test PRIVATE ohos_clock_runner native_image native_window native_buffer)
if (HAS_NCE)
    add_executable(ohos_mapping_test "${CMAKE_SOURCE_DIR}/tools/ohos/cpu/mapping.cpp")
    add_executable(ohos_nce_test "${CMAKE_SOURCE_DIR}/tools/ohos/cpu/nce_abi.cpp")
    target_compile_definitions(ohos_nce_test PRIVATE EGLANTINE_NCE_CONTEXT_TEST=1)
    target_link_libraries(ohos_nce_test PRIVATE ohos_clock_runner native_image native_window native_buffer)
endif()
add_library(eglantine_core SHARED module.cpp library.cpp)
target_link_libraries(eglantine_core PRIVATE ohos_clock_runner nlohmann_json::nlohmann_json
    OpenSSL::Crypto lz4::lz4)
target_link_options(eglantine_core PRIVATE LINKER:--exclude-libs,ALL,-z,defs,-z,text)
set_target_properties(eglantine_core PROPERTIES CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
