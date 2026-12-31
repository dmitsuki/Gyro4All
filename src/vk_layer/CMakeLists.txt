# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 gfgerard and the Gyro4All contributors
# Additional permissions under GNU GPL version 3 section 7: see COPYING.md

cmake_minimum_required(VERSION 3.20)
project(Gyro4AllVkLayer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
find_package(VulkanHeaders QUIET)
if(NOT VulkanHeaders_FOUND)
    find_path(G4A_VULKAN_INCLUDE_DIR vulkan/vk_layer.h
        HINTS /usr/include /usr/local/include
    )
    if(NOT G4A_VULKAN_INCLUDE_DIR)
        message(FATAL_ERROR "Vulkan headers (vulkan/vk_layer.h) not found.")
    endif()
endif()

add_library(gyro4all_vk_layer SHARED
    vk_layer.cpp
    vk_renderer.cpp
)

set_target_properties(gyro4all_vk_layer PROPERTIES
    OUTPUT_NAME "gyro4all_vk_layer"
    PREFIX "lib"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

target_compile_definitions(gyro4all_vk_layer PRIVATE
    VK_NO_PROTOTYPES
)

target_compile_options(gyro4all_vk_layer PRIVATE
    -fPIC
    -fvisibility=hidden
    -fvisibility-inlines-hidden
    -Wall
    -Wextra
)

target_include_directories(gyro4all_vk_layer PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../core"
    "${CMAKE_CURRENT_SOURCE_DIR}/../panel"
)

if(VulkanHeaders_FOUND)
    target_link_libraries(gyro4all_vk_layer PRIVATE Vulkan::Headers)
else()
    target_include_directories(gyro4all_vk_layer PRIVATE "${G4A_VULKAN_INCLUDE_DIR}")
endif()

target_link_libraries(gyro4all_vk_layer PRIVATE
    Threads::Threads
    ${CMAKE_DL_LIBS}
)

set(G4A_VERSION_SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/vk_layer.map")
file(WRITE "${G4A_VERSION_SCRIPT}" [=[
{
  global:
    vkNegotiateLoaderLayerInterfaceVersion;
    vkGetInstanceProcAddr;
    vkGetDeviceProcAddr;
  local:
    *;
};
]=])

target_link_options(gyro4all_vk_layer PRIVATE
    -Wl,--no-undefined
    "-Wl,--version-script=${G4A_VERSION_SCRIPT}"
)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/Gyro4All_overlay.json.in"
    "${CMAKE_CURRENT_BINARY_DIR}/Gyro4All_overlay.json"
    @ONLY
)
