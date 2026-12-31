# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 gfgerard and the Gyro4All contributors
# Additional permissions under GNU GPL version 3 section 7: see COPYING.md

# CMake toolchain for cross-compiling Windows MSVC-ABI targets on Linux with clang-cl, lld-link,
# and an xwin sysroot (tools/setup-xwin.sh).

set(CMAKE_SYSTEM_NAME Windows)

if(NOT DEFINED GYRO4ALL_XWIN_DIR OR GYRO4ALL_XWIN_DIR STREQUAL "")
    set(GYRO4ALL_XWIN_DIR "${CMAKE_CURRENT_LIST_DIR}/../../third_party/xwin")
endif()
get_filename_component(GYRO4ALL_XWIN_DIR "${GYRO4ALL_XWIN_DIR}" ABSOLUTE)

if(NOT DEFINED GYRO4ALL_XWIN_ARCH OR GYRO4ALL_XWIN_ARCH STREQUAL "")
    set(GYRO4ALL_XWIN_ARCH "x86_64")
endif()

if(GYRO4ALL_XWIN_ARCH STREQUAL "x86_64")
    set(CMAKE_SYSTEM_PROCESSOR AMD64)
    set(_g4a_target_triple "x86_64-pc-windows-msvc")
    set(_g4a_xwin_lib_arch "x86_64")
elseif(GYRO4ALL_XWIN_ARCH STREQUAL "x86")
    set(CMAKE_SYSTEM_PROCESSOR X86)
    set(_g4a_target_triple "i686-pc-windows-msvc")
    set(_g4a_xwin_lib_arch "x86")
else()
    message(FATAL_ERROR "Unsupported GYRO4ALL_XWIN_ARCH='${GYRO4ALL_XWIN_ARCH}' (expected x86_64 or x86)")
endif()

if(NOT EXISTS "${GYRO4ALL_XWIN_DIR}/crt/include")
    message(FATAL_ERROR "xwin sysroot not found at '${GYRO4ALL_XWIN_DIR}'; run tools/setup-xwin.sh first")
endif()

set(CMAKE_C_COMPILER clang-cl)
set(CMAKE_CXX_COMPILER clang-cl)
set(CMAKE_LINKER lld-link)
set(CMAKE_AR llvm-lib)
set(CMAKE_RC_COMPILER llvm-rc)
set(CMAKE_MT llvm-mt)

set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

# Include paths for clang-cl (/imsvc) and llvm-rc (/I).
set(_g4a_include_dirs
    "${GYRO4ALL_XWIN_DIR}/crt/include"
    "${GYRO4ALL_XWIN_DIR}/sdk/include/ucrt"
    "${GYRO4ALL_XWIN_DIR}/sdk/include/um"
    "${GYRO4ALL_XWIN_DIR}/sdk/include/shared"
)
if(EXISTS "${GYRO4ALL_XWIN_DIR}/sdk/include/cppwinrt")
    list(APPEND _g4a_include_dirs "${GYRO4ALL_XWIN_DIR}/sdk/include/cppwinrt")
endif()
if(EXISTS "${GYRO4ALL_XWIN_DIR}/sdk/include/winrt")
    list(APPEND _g4a_include_dirs "${GYRO4ALL_XWIN_DIR}/sdk/include/winrt")
endif()

set(_g4a_compile_flags "--target=${_g4a_target_triple} -Wno-nonportable-include-path -Wno-ignored-pragmas")
set(_g4a_rc_flags "")
foreach(_dir IN LISTS _g4a_include_dirs)
    string(APPEND _g4a_compile_flags " /imsvc\"${_dir}\"")
    string(APPEND _g4a_rc_flags " /I\"${_dir}\"")
endforeach()

set(CMAKE_C_FLAGS_INIT "${_g4a_compile_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_g4a_compile_flags}")
set(CMAKE_RC_FLAGS_INIT "${_g4a_rc_flags}")

# Library search paths for lld-link (-libpath:).
set(_g4a_lib_dirs
    "${GYRO4ALL_XWIN_DIR}/crt/lib/${_g4a_xwin_lib_arch}"
    "${GYRO4ALL_XWIN_DIR}/sdk/lib/ucrt/${_g4a_xwin_lib_arch}"
    "${GYRO4ALL_XWIN_DIR}/sdk/lib/um/${_g4a_xwin_lib_arch}"
)
set(_g4a_link_flags "")
foreach(_dir IN LISTS _g4a_lib_dirs)
    string(APPEND _g4a_link_flags " -libpath:\"${_dir}\"")
endforeach()

set(CMAKE_EXE_LINKER_FLAGS_INIT "${_g4a_link_flags}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_g4a_link_flags}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_g4a_link_flags}")

# Keep library/path discovery inside the sysroot and project prefix paths.
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
