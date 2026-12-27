# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.28)
list(PREPEND CMAKE_MODULE_PATH "${EGLANTINE_ROOT}/tools/ohos/cmake")
project(EglantineHostShaders LANGUAGES NONE)
add_subdirectory("${EGLANTINE_ROOT}/src/video_core/host_shaders" host_shaders)
get_directory_property(outputs DIRECTORY "${EGLANTINE_ROOT}/src/video_core/host_shaders"
    DEFINITION SHADER_HEADERS)
list(REMOVE_DUPLICATES outputs)
list(JOIN outputs "\n" files)
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/headers.txt" CONTENT "${files}\n")
