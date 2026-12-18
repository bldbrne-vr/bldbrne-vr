# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
# Standalone Linux checks. No game, headset or graphics driver required.
cmake_minimum_required(VERSION 3.24)
project(BbvrLinuxChecks LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

find_package(Threads REQUIRED)
enable_testing()
function(bbvr_check name)
    add_executable(${name} ${name}.cpp)
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../src")
    target_link_libraries(${name} PRIVATE Threads::Threads)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

bbvr_check(core_layout_check)
bbvr_check(free_regions_check)
# The fault handler uses the x86 page-fault error code in ucontext.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    bbvr_check(speculative_read_check)
endif()
