# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
# Small stand-alone checks of the Linux code. Not part of the emulator or the launcher.
cmake_minimum_required(VERSION 3.24)
project(BbvrLinuxChecks LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
get_filename_component(REPO "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
find_package(Threads REQUIRED)
enable_testing()
function(bbvr_check name)
    add_executable(${name} ${name}.cpp ${ARGN})
    target_include_directories(${name} PRIVATE "${REPO}/src" "${REPO}/externals/vulkan-headers/include"
        "${REPO}/externals/openxr/include")
    target_link_libraries(${name} PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endfunction()

# No graphics card needed.
bbvr_check(game_memory_check)
bbvr_check(speculative_read_check)
bbvr_check(cache_lock_check)
bbvr_check(free_regions_check)
bbvr_check(core_layout_check)
foreach(name game_memory_check speculative_read_check cache_lock_check free_regions_check core_layout_check)
    add_test(NAME ${name} COMMAND ${name})
endforeach()

find_package(Python3 3.12 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME update_check COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/update_check.py")
endif()

# These need a Vulkan driver.
bbvr_check(card_memory_check "${REPO}/src/core/vr/card_memory.cpp")
bbvr_check(bridge_check) # bridge_check <package>
find_package(Vulkan)
if(Vulkan_FOUND AND Vulkan_GLSLANG_VALIDATOR_EXECUTABLE)
    set(headers "")
    foreach(stage scene.vert pass.geom split.tesc split.tese eye.frag)
        string(REPLACE "." "_" id "${stage}")
        set(out "${CMAKE_CURRENT_BINARY_DIR}/${id}.h")
        add_custom_command(OUTPUT "${out}" DEPENDS "shaders/${stage}"
            COMMAND "${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE}" --target-env vulkan1.3 --quiet --vn ${id}
                -o "${out}" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${stage}")
        list(APPEND headers "${out}")
    endforeach()
    bbvr_check(multiview_check ${headers})
    target_include_directories(multiview_check PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(multiview_check PRIVATE Vulkan::Vulkan)
endif()
