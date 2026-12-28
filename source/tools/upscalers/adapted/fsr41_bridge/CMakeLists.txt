cmake_minimum_required(VERSION 3.20)
project(vr_fsr41_stereo LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
# AMD FSR SDK 2.4.0 as fetch_temporal_dependencies.py --provider fsr41 stages it: only its API
# headers are compiled in; its signed loader and upscaler are loaded at run time from beside the
# bridge, never linked.
if(NOT FSR41_SDK OR NOT EXISTS "${FSR41_SDK}/Kits/FidelityFX/upscalers/include/ffx_upscale.h")
 message(FATAL_ERROR "Set FSR41_SDK to local/dependencies/fsr-sdk-2.4.0 (fetch it first)")
endif()
set(REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../../..")
set(FSR41_INCLUDES
 "${FSR41_SDK}/Kits/FidelityFX/api/include"
 "${FSR41_SDK}/Kits/FidelityFX/upscalers/include"
 "${REPO}/src"
 "${REPO}/externals/vulkan-headers/include")
if(WIN32)
 add_library(vr_fsr41_stereo SHARED bridge.cpp)
 target_include_directories(vr_fsr41_stereo PRIVATE ${FSR41_INCLUDES})
 target_compile_definitions(vr_fsr41_stereo PRIVATE NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
 target_link_libraries(vr_fsr41_stereo PRIVATE wintrust)
endif()
