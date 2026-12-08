cmake_minimum_required(VERSION 3.24)
project(BloodborneVRLauncher VERSION 0.2.0 LANGUAGES C CXX)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_subdirectory(linux)
    return()
endif()
if(NOT WIN32)
    message(FATAL_ERROR "The launcher currently targets Windows.")
endif()
enable_language(RC)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# The C++ runtime is linked in: a copy of the launcher is the install folder's starter
# (install_root.h), alone in the install root where no runtime DLLs are. Velopack's library is
# built the same way (it asks for libcmt).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(BBVR_VERSION "${PROJECT_VERSION}" CACHE STRING "Launcher release version")
# The one-time bridge release under the old installer id (main.cpp BBVR_BRIDGE).
option(BBVR_BRIDGE "Build the bridge launcher for the old installer" OFF)
set(VELOPACK_SDK "" CACHE PATH "Unpacked Velopack native SDK")
if(NOT VELOPACK_SDK)
    include(FetchContent)
    FetchContent_Declare(velopack
        URL https://github.com/velopack/velopack/releases/download/1.2.161/velopack_libc_1.2.161.zip
        URL_HASH SHA256=31de8f2cf05a47bd5328a9f98b0c41aec1582156f6075f1058b26941f7f17c20
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(velopack)
    set(VELOPACK_SDK "${velopack_SOURCE_DIR}")
endif()
set(REPO "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(IMGUI "${REPO}/externals/dear_imgui")
add_subdirectory("${REPO}/externals/miniz" miniz EXCLUDE_FROM_ALL)
add_library(launcher_ui STATIC
    ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp
    ${IMGUI}/imgui_widgets.cpp ${IMGUI}/misc/cpp/imgui_stdlib.cpp
    ${IMGUI}/backends/imgui_impl_win32.cpp ${IMGUI}/backends/imgui_impl_dx11.cpp)
target_include_directories(launcher_ui PUBLIC ${IMGUI} ${IMGUI}/backends ${IMGUI}/misc/cpp)
target_compile_definitions(launcher_ui PRIVATE IMGUI_DISABLE_DEMO_WINDOWS)
add_library(launcher_core STATIC core.cpp settings.cpp launch_settings.cpp benchmark.cpp benchmark_apply.cpp benchmark_runner.cpp sky_upscale.cpp controls_guide.cpp "${REPO}/src/core/vr/dlss5_file.cpp" "${REPO}/src/core/vr/sky_textures.cpp" "${REPO}/externals/pugixml/src/pugixml.cpp")
target_sources(launcher_core PRIVATE mods.cpp)
target_link_libraries(launcher_core PRIVATE miniz)
target_include_directories(launcher_core PUBLIC ${REPO}/src ${REPO}/externals/json/include ${REPO}/externals/pugixml/src ${REPO}/externals/vulkan-headers/include)
target_sources(launcher_core PRIVATE "${REPO}/src/core/vr/card_memory.cpp")
target_include_directories(launcher_core PRIVATE ${REPO}/externals/stb ${REPO}/externals/xxhash)
target_compile_definitions(launcher_core PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(launcher_core PUBLIC shell32 ole32 dxgi bcrypt user32 advapi32 wintrust crypt32 version)
# The launcher's pictures (asset_files.h lists them by id): files in assets/ beside the launcher
# and its tests, never compiled in or added as resources (asset_files.h says why).
set(BBVR_LAUNCHER_ASSETS
    controllers/quest-left.png controllers/quest-right.png
    controllers/psvr2-left.png controllers/psvr2-right.png
    controllers/frame-left.png controllers/frame-right.png
    controllers/index-left.png controllers/index-right.png
    theme/yharnam.jpg theme/leather.png theme/frame.png theme/button-frame.png
    theme/launch-plaque.png theme/cabinet-frame.png theme/hardware.png theme/scrollbar-eye.png)
# The publisher block's numbers (version_info.rc), from BBVR_VERSION ("0.9.79" or "0.9.79-beta1").
if(NOT BBVR_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    message(FATAL_ERROR "BBVR_VERSION must start with three numbers: ${BBVR_VERSION}")
endif()
set(BBVR_VERSION_MAJOR ${CMAKE_MATCH_1})
set(BBVR_VERSION_MINOR ${CMAKE_MATCH_2})
set(BBVR_VERSION_PATCH ${CMAKE_MATCH_3})
configure_file(launcher_version.h.in "${CMAKE_CURRENT_BINARY_DIR}/launcher_version.h" @ONLY)
add_executable(BloodborneVR WIN32 main.cpp launcher.rc)
target_include_directories(BloodborneVR PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
set_source_files_properties(launcher.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/app-icon-small.ico;${CMAKE_CURRENT_SOURCE_DIR}/version_info.rc")
# The launcher ships as Bldbrne-VR.exe (2026-10-17: no game name in the product's own files).
set_target_properties(BloodborneVR PROPERTIES OUTPUT_NAME "Bldbrne-VR")
target_include_directories(BloodborneVR PRIVATE "${VELOPACK_SDK}/include")
target_compile_definitions(BloodborneVR PRIVATE BBVR_VERSION="${BBVR_VERSION}")
# The version resource (launcher.rc) carries the numeric version and the copyright notice.
string(REPLACE "." ";" bbvr_version_parts "${BBVR_VERSION}")
list(GET bbvr_version_parts 0 bbvr_version_major)
list(GET bbvr_version_parts 1 bbvr_version_minor)
list(GET bbvr_version_parts 2 bbvr_version_patch)
target_compile_definitions(BloodborneVR PRIVATE BBVR_VERSION_MAJOR=${bbvr_version_major} BBVR_VERSION_MINOR=${bbvr_version_minor} BBVR_VERSION_PATCH=${bbvr_version_patch})
if(BBVR_BRIDGE)
    target_compile_definitions(BloodborneVR PRIVATE BBVR_BRIDGE=1)
    target_link_libraries(BloodborneVR PRIVATE urlmon wininet)
endif()
target_link_libraries(BloodborneVR PRIVATE launcher_core launcher_ui
    "${VELOPACK_SDK}/lib-static/velopack_libc_win_x64_msvc.lib"
    psapi d3d11 dxgi d3dcompiler dwmapi windowscodecs comdlg32
    bcrypt crypt32 ws2_32 userenv ntdll secur32 netapi32 rpcrt4 version winhttp wintrust shlwapi)
if(MSVC)
    foreach(target launcher_core launcher_ui BloodborneVR)
        target_compile_options(${target} PRIVATE /utf-8 /EHsc)
    endforeach()
    target_link_options(BloodborneVR PRIVATE /OPT:REF /OPT:ICF)
    # No /RELEASE: the launcher is also the install folder's starter, and vpk keeps that file's PE
    # checksum while it swaps its resources, so it must stay 0 (unset), as in Velopack's own stub; a
    # stale non-zero one would mark the file as tampered.
endif()
enable_testing()
add_executable(mod_tests mod_tests.cpp)
target_link_libraries(mod_tests PRIVATE launcher_core miniz)
add_test(NAME launcher_mods COMMAND mod_tests)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests.cpp")
    add_executable(launcher_tests tests.cpp)
    target_link_libraries(launcher_tests PRIVATE launcher_core)
    if(MSVC)
        target_compile_options(launcher_tests PRIVATE /utf-8 /EHsc)
    endif()
    add_test(NAME launcher_core COMMAND launcher_tests)
endif()
# The headset preset's game patch sits next to the launcher in development builds; packages
# place it next to the bundled runtime.
add_custom_command(TARGET BloodborneVR POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/bbvr_patch.xml" "$<TARGET_FILE_DIR:BloodborneVR>/bbvr_patch.xml")
install(TARGETS BloodborneVR RUNTIME DESTINATION .)
install(FILES bbvr_patch.xml DESTINATION .)
# Sharper skies (sky_upscale.h): Real-ESRGAN's official Windows build (realesrgan-ncnn-vulkan,
# MIT; Real-ESRGAN and its model BSD-3-Clause; ncnn BSD-3-Clause), only the exe, its OpenMP
# runtime and the realesrgan-x4plus model, in realesrgan/ next to the launcher.
include(FetchContent)
FetchContent_Declare(realesrgan
    URL https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-windows.zip
    URL_HASH SHA256=abc02804e17982a3be33675e4d471e91ea374e65b70167abc09e31acb412802d
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(realesrgan)
foreach(file realesrgan-ncnn-vulkan.exe vcomp140.dll
        models/realesrgan-x4plus.param models/realesrgan-x4plus.bin)
    add_custom_command(TARGET BloodborneVR POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${realesrgan_SOURCE_DIR}/${file}" "$<TARGET_FILE_DIR:BloodborneVR>/realesrgan/${file}")
endforeach()
# The full icon (all sizes) beside the launcher, for the desktop shortcut (CreateDesktopShortcut);
# the exes carry only its 16 to 64 px frames (launcher.rc). package.ps1 ships this copy.
add_custom_command(TARGET BloodborneVR POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/app-icon.ico" "$<TARGET_FILE_DIR:BloodborneVR>/app-icon.ico")
add_custom_command(TARGET launcher_tests POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/app-icon.ico" "$<TARGET_FILE_DIR:launcher_tests>/app-icon.ico")
# The pictures beside the launcher (it reads them there) and its tests (which check every one).
foreach(target BloodborneVR launcher_tests)
    foreach(file IN LISTS BBVR_LAUNCHER_ASSETS)
        add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/${file}" "$<TARGET_FILE_DIR:${target}>/assets/${file}")
    endforeach()
endforeach()


# Exercise the shipped patch template in launcher regression tests.
add_custom_command(TARGET launcher_tests POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/bbvr_patch.xml" "$<TARGET_FILE_DIR:launcher_tests>/bbvr_patch.xml")

add_executable(benchmark_tests benchmark_tests.cpp)
target_link_libraries(benchmark_tests PRIVATE launcher_core)
target_compile_definitions(benchmark_tests PRIVATE BBVR_BENCHMARK_TEST_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
add_test(NAME launcher_benchmark COMMAND benchmark_tests)
add_executable(performance_search_tests performance_search_tests.cpp)
target_link_libraries(performance_search_tests PRIVATE launcher_core)
add_dependencies(benchmark_tests performance_search_tests)
add_test(NAME launcher_performance_search COMMAND performance_search_tests)

# Developer end-to-end driver for the same runner used by the UI; not installed.
add_executable(benchmark_cli benchmark_cli.cpp)
target_link_libraries(benchmark_cli PRIVATE launcher_core)
# The same for sharper skies (sky_upscale.h); not installed.
add_executable(sky_cli sky_cli.cpp)
target_link_libraries(sky_cli PRIVATE launcher_core)
