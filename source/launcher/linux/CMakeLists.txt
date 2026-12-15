set(repo "${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_subdirectory("${repo}/externals/miniz" miniz EXCLUDE_FROM_ALL)
include(../7zip.cmake)
find_package(Vulkan REQUIRED)
add_library(bbvr-launcher-common STATIC ../benchmark.cpp ../benchmark_apply.cpp ../settings.cpp
    ../controls_guide.cpp ../launch_settings.cpp "${repo}/externals/pugixml/src/pugixml.cpp")
set_target_properties(bbvr-launcher-common PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(bbvr-launcher-common PUBLIC cxx_std_20)
target_include_directories(bbvr-launcher-common PUBLIC "${repo}/src" "${repo}/externals/json/include"
    PRIVATE "${repo}/externals/pugixml/src")
add_executable(bbvr-prepare prepare.cpp hardware.cpp ../mods.cpp)
target_link_libraries(bbvr-prepare PRIVATE bbvr-launcher-common miniz bbvr_7z Vulkan::Vulkan)
target_include_directories(bbvr-prepare PRIVATE "${repo}/externals/xxhash" "${repo}/externals/vulkan-headers/include")
add_executable(mod_compat_tests EXCLUDE_FROM_ALL ../mod_compat_tests.cpp ../mods.cpp)
target_link_libraries(mod_compat_tests PRIVATE bbvr-launcher-common miniz bbvr_7z)
target_include_directories(mod_compat_tests PRIVATE "${repo}/externals/xxhash")
install(TARGETS bbvr-prepare RUNTIME DESTINATION .)
install(PROGRAMS launcher.py DESTINATION . RENAME Bldbrne-VR)
install(FILES ../bbvr_patch.xml DESTINATION .)
install(FILES saves.py updates.py perf_scan.py DESTINATION .)
set(BBVR_VERSION "dev" CACHE STRING "Launcher release version")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/VERSION" "${BBVR_VERSION}\n")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/VERSION" DESTINATION .)
install(FILES ../benchmark_fixture.json DESTINATION benchmark RENAME fixture.json)
install(FILES runtime.json DESTINATION benchmark)
foreach(voice IN ITEMS amygdalan_arm blade_of_mercy bloodletter boom_hammer burial_blade chikage church_pick
        holy_moonlight_sword kirkhammer kos_parasite logarius_wheel ludwigs_holy_blade rakuyo
        rifle_spear simons_bowblade tonitrus whirligig_saw)
    install(FILES "${repo}/assets/voice/${voice}.mp3" DESTINATION voice)
endforeach()
add_executable(bbvr-textures ../sky_cli.cpp ../sky_upscale.cpp ../mods.cpp "${repo}/src/core/vr/sky_textures.cpp")
target_compile_features(bbvr-textures PRIVATE cxx_std_20)
target_include_directories(bbvr-textures PRIVATE "${repo}/src" "${repo}/externals/json/include"
    "${repo}/externals/stb" "${repo}/externals/xxhash")
target_link_libraries(bbvr-textures PRIVATE miniz bbvr_7z)
install(TARGETS bbvr-textures RUNTIME DESTINATION .)
install(FILES README.md DESTINATION . RENAME README-linux.md)
install(FILES theme.py DESTINATION .)
install(FILES ../assets/theme/launch-plaque.png ../assets/theme/cabinet-frame.png ../assets/theme/button-frame.png DESTINATION theme)
install(DIRECTORY ../assets/controllers/ DESTINATION controllers FILES_MATCHING PATTERN "*.png")
install(FILES ../assets/app-icon.png ../assets/theme/leather.png ../assets/theme/hardware.png
              ../assets/theme/frame.png DESTINATION theme)
install(FILES desktop_shortcut.py DESTINATION .)

# The launcher's panel in the headset, on the vendored OpenXR loader (players need no package).
foreach(option BUILD_API_LAYERS BUILD_CONFORMANCE_TESTS BUILD_SDK_TESTS BUILD_TESTS DYNAMIC_LOADER BUILD_WITH_SYSTEM_JSONCPP)
    set(${option} OFF CACHE BOOL "" FORCE)
endforeach()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_subdirectory("${repo}/externals/openxr" openxr EXCLUDE_FROM_ALL)
add_library(bbvr-headset-panel STATIC headset_panel.cpp)
target_compile_features(bbvr-headset-panel PUBLIC cxx_std_20)
target_include_directories(bbvr-headset-panel PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
    PRIVATE "${repo}/externals/vulkan-headers/include")
target_link_libraries(bbvr-headset-panel PRIVATE OpenXR::openxr_loader Vulkan::Vulkan)
# A check program against the mock headset (tools/linux_checks/headset_panel_check.cpp); not installed.
option(BBVR_LINUX_CHECKS "Build the launcher's headset check" OFF)
if(BBVR_LINUX_CHECKS)
    add_executable(headset_panel_check "${repo}/tools/linux_checks/headset_panel_check.cpp")
    target_link_libraries(headset_panel_check PRIVATE bbvr-headset-panel)
    target_include_directories(headset_panel_check PRIVATE "${repo}/externals/stb")
endif()

# Draw the shared Windows layouts on the native Linux OpenGL surface.
find_package(OpenGL REQUIRED)
find_package(X11 REQUIRED COMPONENTS Xext)
set(imgui "${repo}/externals/dear_imgui")
add_library(bbvr-ui SHARED native_ui.cpp
    "${imgui}/imgui.cpp" "${imgui}/imgui_draw.cpp" "${imgui}/imgui_tables.cpp"
    "${imgui}/imgui_widgets.cpp" "${imgui}/backends/imgui_impl_opengl3.cpp"
    "${imgui}/misc/cpp/imgui_stdlib.cpp")
target_include_directories(bbvr-ui PRIVATE "${imgui}" "${imgui}/backends" "${imgui}/misc/cpp"
    "${repo}/externals/stb")
target_link_libraries(bbvr-ui PRIVATE bbvr-launcher-common bbvr-headset-panel OpenGL::GL X11::X11 X11::Xext)
# Only its own functions are seen outside (native_ui.py): it shares the process with other copies of
# the C++ library and of ImGui.
target_link_options(bbvr-ui PRIVATE -Wl,-z,defs
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/native_ui.map")
set_property(TARGET bbvr-ui APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/native_ui.map")
install(TARGETS bbvr-ui LIBRARY DESTINATION .)
install(FILES native_ui.py dialogs.py DESTINATION .)
install(FILES ../assets/theme/yharnam.jpg ../assets/theme/scrollbar-eye.png DESTINATION theme)
