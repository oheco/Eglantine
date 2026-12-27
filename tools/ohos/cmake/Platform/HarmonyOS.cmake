# SPDX-License-Identifier: GPL-3.0-or-later

set(UNIX 1)
set(CMAKE_DL_LIBS dl)
foreach(lang C CXX)
    set(CMAKE_SHARED_LIBRARY_${lang}_FLAGS "-fPIC")
    set(CMAKE_SHARED_LIBRARY_CREATE_${lang}_FLAGS "-shared")
    set(CMAKE_SHARED_LIBRARY_RUNTIME_${lang}_FLAG "-Wl,-rpath,")
    set(CMAKE_SHARED_LIBRARY_RUNTIME_${lang}_FLAG_SEP ":")
    set(CMAKE_SHARED_LIBRARY_SONAME_${lang}_FLAG "-Wl,-soname,")
endforeach()
