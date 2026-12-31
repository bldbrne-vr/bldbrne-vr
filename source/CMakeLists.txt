# SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: GPL-2.0-or-later

# Version 3.24 needed for FetchContent OVERRIDE_FIND_PACKAGE
cmake_minimum_required(VERSION 3.24)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED True)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if(APPLE)
    list(APPEND ADDITIONAL_LANGUAGES OBJC)
    # Minimum OS version for KosmicKrisp
    set(CMAKE_OSX_DEPLOYMENT_TARGET 26.0 CACHE STRING "")
endif()

if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

project(shadPS4 CXX C ASM ${ADDITIONAL_LANGUAGES})

include(FetchContent)

# Forcing PIE makes sure that the base address is high enough so that it doesn't clash with the PS4 memory.
if(UNIX AND NOT APPLE)
    set(CMAKE_POSITION_INDEPENDENT_CODE TRUE)

    # check PIE support at link time
    include(CheckPIESupported)
    check_pie_supported(OUTPUT_VARIABLE pie_check LANGUAGES C CXX)
    if(NOT CMAKE_C_LINK_PIE_SUPPORTED OR NOT CMAKE_CXX_LINK_PIE_SUPPORTED)
        message(WARNING "PIE is not supported at link time: ${pie_check}")
    endif()
endif()

include(CMakeDependentOption)
cmake_dependent_option(ENABLE_SYSTEM_VULKAN "Enable the system Vulkan driver" OFF APPLE OFF)

option(ENABLE_DISCORD_RPC "Enable the Discord RPC integration" ON)
option(ENABLE_UPDATER "Enables the options to updater" ON)
option(ENABLE_TESTS "Build unit tests (requires GTest)" OFF)
option(ENABLE_SYSTEM_LIBRARIES "Enable building against system libraries" OFF)
option(ENABLE_OPENXR "Enable experimental OpenXR headset presentation" ON)
option(BBVR_NO_LOGS "Play build: compile out all logging and write no log file" OFF)
option(BBVR_RENDER_STUDY "Private particle/light batch and post-filter GPU diagnostics" OFF)
option(BBVR_MEMORY_WRITE_TRACE "Private memory write attribution diagnostics" OFF)

# First, determine whether to use CMAKE_OSX_ARCHITECTURES or CMAKE_SYSTEM_PROCESSOR.
if (APPLE AND CMAKE_OSX_ARCHITECTURES)
    set(BASE_ARCHITECTURE "${CMAKE_OSX_ARCHITECTURES}")
elseif (CMAKE_SYSTEM_PROCESSOR)
    set(BASE_ARCHITECTURE "${CMAKE_SYSTEM_PROCESSOR}")
else()
    set(BASE_ARCHITECTURE "${CMAKE_HOST_SYSTEM_PROCESSOR}")
endif()

# Next, match common architecture strings down to a known common value.
if (BASE_ARCHITECTURE MATCHES "(x86)|(X86)|(amd64)|(AMD64)")
    set(ARCHITECTURE "x86_64")
elseif (BASE_ARCHITECTURE MATCHES "(aarch64)|(AARCH64)|(arm64)|(ARM64)")
    set(ARCHITECTURE "arm64")
else()
    message(FATAL_ERROR "Unsupported CPU architecture: ${BASE_ARCHITECTURE}")
endif()

if (ARCHITECTURE STREQUAL "x86_64")
    # Target x86-64-v3 CPU architecture as this is a good balance between supporting performance critical
    # instructions like AVX2 and maintaining support for older CPUs.
    add_compile_options(-march=x86-64-v3)
endif()

# Source paths in the binary (__FILE__ in asserts and logs) relative to the checkout: never the
# builder's own folders (a user name) in a published executable.
if (CMAKE_C_COMPILER_ID MATCHES "Clang" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    string(REPLACE "/" "\\" BBVR_SOURCE_DIR_NATIVE "${CMAKE_SOURCE_DIR}")
    if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        set(BBVR_CLANG_FLAG "/clang:")
    else()
        set(BBVR_CLANG_FLAG "")
    endif()
    add_compile_options(
        "$<$<COMPILE_LANGUAGE:C,CXX>:${BBVR_CLANG_FLAG}-fmacro-prefix-map=${CMAKE_SOURCE_DIR}=.>"
        "$<$<COMPILE_LANGUAGE:C,CXX>:${BBVR_CLANG_FLAG}-fmacro-prefix-map=${BBVR_SOURCE_DIR_NATIVE}=.>")
endif()

cmake_host_system_information(RESULT PROC_INFO QUERY PROCESSOR_DESCRIPTION)

message(STATUS "${PROC_INFO}")

if (APPLE AND ARCHITECTURE STREQUAL "x86_64" AND CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "arm64")
    # Exclude ARM homebrew path to avoid conflicts when cross compiling.
    list(APPEND CMAKE_IGNORE_PREFIX_PATH "/opt/homebrew")

    # Need to reconfigure pkg-config to use the right architecture library paths.
    # It's not ideal to override these but otherwise the build breaks just by having pkg-config installed.
    set(ENV{PKG_CONFIG_DIR} "")
    set(ENV{PKG_CONFIG_LIBDIR} "${CMAKE_SYSROOT}/usr/lib/pkgconfig:${CMAKE_SYSROOT}/usr/share/pkgconfig:${CMAKE_SYSROOT}/usr/local/lib/pkgconfig:${CMAKE_SYSROOT}/usr/local/share/pkgconfig")
    set(ENV{PKG_CONFIG_SYSROOT_DIR} ${CMAKE_SYSROOT})
endif()

# This function should be passed a list of all files in a target. It will automatically generate file groups
# following the directory hierarchy, so that the layout of the files in IDEs matches the one in the filesystem.
function(create_target_directory_groups target_name)

    # Place any files that aren't in the source list in a separate group so that they don't get in the way.
    source_group("Other Files" REGULAR_EXPRESSION ".")

    get_target_property(target_sources "${target_name}" SOURCES)

    foreach(file_name IN LISTS target_sources)
        get_filename_component(dir_name "${file_name}" PATH)
        # Group names use '\' as a separator even though the entire rest of CMake uses '/'...
        string(REPLACE "/" "\\" group_name "${dir_name}")
        source_group("${group_name}" FILES "${file_name}")
    endforeach()
endfunction()

# Setup a custom clang-format target (if clang-format can be found) that will run
# against all the src files. This should be used before making a pull request.
if (CLANG_FORMAT)
    set(SRCS ${PROJECT_SOURCE_DIR}/src)
    set(CCOMMENT "Running clang format against all the .h and .cpp files in src/")
    if (WIN32)
        add_custom_target(clang-format
            COMMAND powershell.exe -Command "Get-ChildItem '${SRCS}/*' -Include *.cpp,*.h,*.mm -Recurse | Foreach {&'${CLANG_FORMAT}' -i $_.fullname}"
            COMMENT ${CCOMMENT})
    else()
        add_custom_target(clang-format
            COMMAND find ${SRCS} -iname *.h -o -iname *.cpp -o -iname *.mm | xargs ${CLANG_FORMAT} -i
            COMMENT ${CCOMMENT})
    endif()
    unset(SRCS)
    unset(CCOMMENT)
endif()

# generate git revision information
include("${CMAKE_CURRENT_SOURCE_DIR}/externals/cmake-modules/GetGitRevisionDescription.cmake")
get_git_head_revision(GIT_REF_SPEC GIT_REV)
git_describe(GIT_DESC --always --long --dirty)
git_branch_name(GIT_BRANCH)
string(TIMESTAMP BUILD_DATE "%Y-%m-%d %H:%M:%S")

message("start git things")

# Try to get the upstream remote and branch
message("check for remote and branch")
execute_process(
  COMMAND git rev-parse --abbrev-ref --symbolic-full-name @{u}
  OUTPUT_VARIABLE GIT_REMOTE_NAME
  RESULT_VARIABLE GIT_REMOTE_RESULT
  ERROR_QUIET
  OUTPUT_STRIP_TRAILING_WHITESPACE
)

# If there's no upstream set or the command failed, check remote.pushDefault
if (GIT_REMOTE_RESULT OR GIT_REMOTE_NAME STREQUAL "")
  message(STATUS "check default push")
  execute_process(
    COMMAND git config --get remote.pushDefault
    OUTPUT_VARIABLE GIT_REMOTE_NAME
    RESULT_VARIABLE GIT_REMOTE_RESULT
    ERROR_QUIET
    OUTPUT_STRIP_TRAILING_WHITESPACE
  )
  message(STATUS "got remote: ${GIT_REMOTE_NAME}")
endif()

# If running in GitHub Actions and the above fails
if (GIT_REMOTE_RESULT OR GIT_REMOTE_NAME STREQUAL "")
  message(STATUS "check github")
  set(GIT_REMOTE_NAME "origin")

  # Retrieve environment variables
  if (DEFINED ENV{GITHUB_HEAD_REF} AND NOT "$ENV{GITHUB_HEAD_REF}" STREQUAL "")
    message(STATUS "github head ref: $ENV{GITHUB_HEAD_REF}")
    set(GITHUB_HEAD_REF "$ENV{GITHUB_HEAD_REF}")
  else()
    set(GITHUB_HEAD_REF "")
  endif()

  if (DEFINED ENV{GITHUB_REF} AND NOT "$ENV{GITHUB_REF}" STREQUAL "")
    message(STATUS "github ref: $ENV{GITHUB_REF}")
    string(REGEX REPLACE "^refs/[^/]*/" "" GITHUB_BRANCH "$ENV{GITHUB_REF}")
    string(REGEX MATCH "refs/pull/([0-9]+)/merge" MATCHED_REF "$ENV{GITHUB_REF}")
    if (MATCHED_REF)
      set(PR_NUMBER "${CMAKE_MATCH_1}")
      set(GITHUB_BRANCH "")
      message(STATUS "PR number: ${PR_NUMBER}")
    else()
      set(PR_NUMBER "")
    endif()
  else()
    set(GITHUB_BRANCH "")
    set(PR_NUMBER "")
  endif()

  if (NOT "${PR_NUMBER}" STREQUAL "" AND NOT "${GITHUB_HEAD_REF}" STREQUAL "")
    set(GIT_BRANCH "pr-${PR_NUMBER}-${GITHUB_HEAD_REF}")
  elseif (NOT "${PR_NUMBER}" STREQUAL "" AND NOT "${GITHUB_BRANCH}" STREQUAL "")
    set(GIT_BRANCH "pr-${PR_NUMBER}-${GITHUB_BRANCH}")
  elseif (NOT "${PR_NUMBER}" STREQUAL "")
    set(GIT_BRANCH "pr-${PR_NUMBER}")
  elseif ("${PR_NUMBER}" STREQUAL "" AND NOT "${GITHUB_HEAD_REF}" STREQUAL "")
    set(GIT_BRANCH "${GITHUB_HEAD_REF}")
  elseif ("${PR_NUMBER}" STREQUAL "" AND NOT "${GITHUB_BRANCH}" STREQUAL "")
    set(GIT_BRANCH "${GITHUB_BRANCH}")
  elseif ("${PR_NUMBER}" STREQUAL "" AND NOT "${GITHUB_REF}" STREQUAL "")
    set(GIT_BRANCH "${GITHUB_REF}")
  elseif("${GIT_BRANCH}" STREQUAL "")
    message(STATUS "couldn't find branch")
    set(GIT_BRANCH "detached-head")
  endif()
else()
  # Extract remote name if the output contains a remote/branch format
  string(FIND "${GIT_REMOTE_NAME}" "/" INDEX)
  if (INDEX GREATER -1)
    string(SUBSTRING "${GIT_REMOTE_NAME}" 0 "${INDEX}" GIT_REMOTE_NAME)
  elseif("${GIT_REMOTE_NAME}" STREQUAL "")
    message(STATUS "reset to origin")
    set(GIT_REMOTE_NAME "origin")
  endif()
endif()

# Get remote link
message(STATUS "getting remote link")
execute_process(
  COMMAND git config --get remote.${GIT_REMOTE_NAME}.url
  OUTPUT_VARIABLE GIT_REMOTE_URL
  OUTPUT_STRIP_TRAILING_WHITESPACE
)

# Set Version
set(EMULATOR_VERSION_MAJOR "0")
set(EMULATOR_VERSION_MINOR "18")
set(EMULATOR_VERSION_PATCH "1")

set_source_files_properties(src/dist/shadps4.rc PROPERTIES COMPILE_DEFINITIONS "EMULATOR_VERSION_MAJOR=${EMULATOR_VERSION_MAJOR};EMULATOR_VERSION_MINOR=${EMULATOR_VERSION_MINOR};EMULATOR_VERSION_PATCH=${EMULATOR_VERSION_PATCH}")

set(APP_VERSION_NUM "${EMULATOR_VERSION_MAJOR}.${EMULATOR_VERSION_MINOR}.${EMULATOR_VERSION_PATCH}")
set(APP_VERSION "${APP_VERSION_NUM} WIP")
set(APP_IS_RELEASE false)
# A public release (launcher/make_release.ps1): the public repository and a neutral branch in the
# window title and the log, instead of the remote and branch the build came from.
set(BBVR_RELEASE_VERSION "" CACHE STRING "Public release version (empty: a development build)")
set(BBVR_DISPLAY_VERSION "0.9.79") # Current mod version for development builds.
if (NOT "${BBVR_RELEASE_VERSION}" STREQUAL "")
  set(BBVR_DISPLAY_VERSION "${BBVR_RELEASE_VERSION}")
  set(GIT_BRANCH "release")
  set(GIT_DESC "v${BBVR_RELEASE_VERSION}")
  set(GIT_REMOTE_NAME "origin")
  set(GIT_REMOTE_URL "https://github.com/bldbrne-vr/bldbrne-vr")
  set(APP_IS_RELEASE true)
endif()
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/src/common/scm_rev.cpp.in" "${CMAKE_CURRENT_BINARY_DIR}/src/common/scm_rev.cpp" @ONLY)

message("-- end git things, remote: ${GIT_REMOTE_NAME}, branch: ${GIT_BRANCH}, link: ${GIT_REMOTE_URL}")

string(TOLOWER "${GIT_REMOTE_URL}" GIT_REMOTE_URL_LOWER)
if(NOT (GIT_REMOTE_URL_LOWER MATCHES "shadps4-emu/shadps4" AND (GIT_BRANCH STREQUAL "main" OR "$ENV{GITHUB_REF}" MATCHES "refs/tags/")))
    message(STATUS "not main, disabling auto update")
    set(ENABLE_UPDATER OFF)
endif()

if (ENABLE_SYSTEM_LIBRARIES)
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
    find_package(Boost 1.84.0 CONFIG)
    find_package(CLI11 2.6.1 CONFIG)
    find_package(FFmpeg 5.1.2 MODULE)
    find_package(fmt 12.0.0 CONFIG)
    find_package(Freetype 2.14.1 MODULE)
    find_package(glslang 15 CONFIG)
    find_package(half 1.12.0 MODULE)
    find_package(magic_enum 0.9.7 CONFIG)
    find_package(miniupnpc 2.3.3 MODULE)
    find_package(miniz 3.1 CONFIG)
    find_package(nlohmann_json 3.12 CONFIG)
    find_package(PNG 1.6 MODULE)
    find_package(OpenAL CONFIG)
    find_package(LibreSSL 4.3.1 MODULE)
    find_package(RenderDoc 1.6.0 MODULE)
    find_package(SDL3 3.1.2 CONFIG)
    find_package(stb MODULE)
    find_package(toml11 4.2.0 CONFIG)
    find_package(tsl-robin-map 1.3.0 CONFIG)
    find_package(VulkanHeaders 1.4.330 CONFIG)
    find_package(VulkanMemoryAllocator 3.1.0 CONFIG)
    find_package(xbyak 7.07 CONFIG)
    find_package(xxHash 0.8.2 MODULE)
    find_package(ZArchive 0.1.2 MODULE)
    find_package(ZLIB 1.3 MODULE)
    find_package(Zydis 5.0.0 MODULE)
    find_package(pugixml 1.14 CONFIG)
    find_package(absl 20250512.1 CONFIG)
    if (APPLE)
        find_package(date 3.0.1 CONFIG)
        find_package(epoll-shim 3.14 CONFIG)
    endif()
    list(POP_BACK CMAKE_MODULE_PATH)
endif()

add_subdirectory(externals)
include_directories(src)

set(AJM_LIB src/core/libraries/ajm/ajm.cpp
            src/core/libraries/ajm/ajm.h
            src/core/libraries/ajm/ajm_aac.cpp
            src/core/libraries/ajm/ajm_aac.h
            src/core/libraries/ajm/ajm_at9.cpp
            src/core/libraries/ajm/ajm_at9.h
            src/core/libraries/ajm/ajm_batch.cpp
            src/core/libraries/ajm/ajm_batch.h
            src/core/libraries/ajm/ajm_context.cpp
            src/core/libraries/ajm/ajm_context.h
            src/core/libraries/ajm/ajm_error.h
            src/core/libraries/ajm/ajm_instance_statistics.cpp
            src/core/libraries/ajm/ajm_instance_statistics.h
            src/core/libraries/ajm/ajm_instance.cpp
            src/core/libraries/ajm/ajm_instance.h
            src/core/libraries/ajm/ajm_mp3.cpp
            src/core/libraries/ajm/ajm_mp3.h
)

set(AUDIO_LIB src/core/libraries/audio/audioin.cpp
              src/core/libraries/audio/audioin.h
              src/core/libraries/audio/audioin_backend.h
              src/core/libraries/audio/audioin_error.h
              src/core/libraries/audio/sdl_audio_in.cpp
              src/core/libraries/voice/voice.cpp
              src/core/libraries/voice/voice.h
              src/core/libraries/audio/audioout.cpp
              src/core/libraries/audio/audioout.h
              src/core/libraries/audio/audioout_backend.h
              src/core/libraries/audio/audioout_error.h
              src/core/libraries/audio/sdl_audio_out.cpp
              src/core/libraries/audio/openal_audio_out.cpp
              src/core/libraries/audio/openal_manager.h
              src/core/libraries/ngs2/ngs2.cpp
              src/core/libraries/ngs2/ngs2.h
              src/core/libraries/audio3d/audio3d.cpp
              src/core/libraries/audio3d/audio3d_openal.cpp
              src/core/libraries/audio3d/audio3d_openal.h
              src/core/libraries/audio3d/audio3d.h
              src/core/libraries/audio3d/audio3d_error.h
)

set(GNM_LIB src/core/libraries/gnmdriver/gnmdriver.cpp
            src/core/libraries/gnmdriver/gnmdriver.h
            src/core/libraries/gnmdriver/gnmdriver_init.h
            src/core/libraries/gnmdriver/gnm_error.h
)

set(KERNEL_LIB src/core/libraries/kernel/coredump/coredump.cpp
               src/core/libraries/kernel/coredump/coredump.h
               src/core/libraries/kernel/coredump/coredump_error.h
               src/core/libraries/kernel/sync/mutex.cpp
               src/core/libraries/kernel/sync/mutex.h
               src/core/libraries/kernel/sync/semaphore.h
               src/core/libraries/kernel/threads/condvar.cpp
               src/core/libraries/kernel/threads/event_flag.cpp
               src/core/libraries/kernel/threads/exception.cpp
               src/core/libraries/kernel/threads/exception.h
               src/core/libraries/kernel/threads/exception_codes.h
               src/core/libraries/kernel/threads/mutex.cpp
               src/core/libraries/kernel/threads/pthread_attr.cpp
               src/core/libraries/kernel/threads/pthread_clean.cpp
               src/core/libraries/kernel/threads/pthread.cpp
               src/core/libraries/kernel/threads/pthread_spec.cpp
               src/core/libraries/kernel/threads/rwlock.cpp
               src/core/libraries/kernel/threads/semaphore.cpp
               src/core/libraries/kernel/threads/sleepq.cpp
               src/core/libraries/kernel/threads/sleepq.h
               src/core/libraries/kernel/threads/stack.cpp
               src/core/libraries/kernel/threads/tcb.cpp
               src/core/libraries/kernel/threads/pthread.h
               src/core/libraries/kernel/threads/thread_state.cpp
               src/core/libraries/kernel/threads/thread_state.h
               src/core/libraries/kernel/process.cpp
               src/core/libraries/kernel/process.h
               src/core/libraries/kernel/debug.cpp
               src/core/libraries/kernel/debug.h
               src/core/libraries/kernel/equeue.cpp
               src/core/libraries/kernel/equeue.h
               src/core/libraries/kernel/file_system.cpp
               src/core/libraries/kernel/file_system.h
               src/core/libraries/kernel/kernel.cpp
               src/core/libraries/kernel/kernel.h
               src/core/libraries/kernel/memory.cpp
               src/core/libraries/kernel/memory.h
               src/core/libraries/kernel/threads.cpp
               src/core/libraries/kernel/threads.h
               src/core/libraries/kernel/time.cpp
               src/core/libraries/kernel/time.h
               src/core/libraries/kernel/orbis_error.h
               src/core/libraries/kernel/posix_error.h
               src/core/libraries/kernel/aio.cpp
               src/core/libraries/kernel/aio.h
)

if (ARCHITECTURE STREQUAL "x86_64" OR ARCHITECTURE STREQUAL "arm64")
    list(APPEND KERNEL_LIB src/core/libraries/kernel/threads/stack_asm.cpp)
endif()

set(NETWORK_LIBS src/core/libraries/network/http.cpp
                 src/core/libraries/network/http.h
                 src/core/libraries/network/http_error.h
                 src/core/libraries/network/http2.cpp
                 src/core/libraries/network/http2.h
                 src/core/libraries/network/net.cpp
                 src/core/libraries/network/netctl.cpp
                 src/core/libraries/network/netctl.h
                 src/core/libraries/network/net_ctl_obj.cpp
                 src/core/libraries/network/net_ctl_obj.h
                 src/core/libraries/network/net_ctl_codes.h
                 src/core/libraries/network/net_util.cpp
                 src/core/libraries/network/net_util.h
                 src/core/libraries/network/net_epoll.cpp
                 src/core/libraries/network/net_epoll.h
                 src/core/libraries/network/net_resolver.cpp
                 src/core/libraries/network/net_resolver.h
                 src/core/libraries/network/net_upnp.cpp
                 src/core/libraries/network/net_upnp.h
                 src/core/libraries/network/net_error.h
                 src/core/libraries/network/net.h
                 src/core/libraries/network/ssl.cpp
                 src/core/libraries/network/ssl.h
                 src/core/libraries/network/ssl2.cpp
                 src/core/libraries/network/ssl2.h
                 src/core/libraries/network/sys_net.cpp
                 src/core/libraries/network/sys_net.h
                 src/core/libraries/network/posix_sockets.cpp
                 src/core/libraries/network/p2p_sockets.cpp
                 src/core/libraries/network/unix_sockets.cpp
                 src/core/libraries/network/sockets.h
)

set(AVPLAYER_LIB src/core/libraries/avplayer/avplayer_common.cpp
                 src/core/libraries/avplayer/avplayer_common.h
                 src/core/libraries/avplayer/avplayer_file_streamer.cpp
                 src/core/libraries/avplayer/avplayer_file_streamer.h
                 src/core/libraries/avplayer/avplayer_handle_streamer.cpp
                 src/core/libraries/avplayer/avplayer_handle_streamer.h
                 src/core/libraries/avplayer/avplayer_impl.cpp
                 src/core/libraries/avplayer/avplayer_impl.h
                 src/core/libraries/avplayer/avplayer_source.cpp
                 src/core/libraries/avplayer/avplayer_source.h
                 src/core/libraries/avplayer/avplayer_state.cpp
                 src/core/libraries/avplayer/avplayer_state.h
                 src/core/libraries/avplayer/avplayer.cpp
                 src/core/libraries/avplayer/avplayer.h
                 src/core/libraries/avplayer/avplayer_error.h
)

set(SYSTEM_LIBS src/core/libraries/system/commondialog.cpp
                src/core/libraries/system/commondialog.h
                src/core/libraries/system/msgdialog.cpp
                src/core/libraries/system/msgdialog.h
                src/core/libraries/system/msgdialog_ui.cpp
                src/core/libraries/save_data/save_backup.cpp
                src/core/libraries/save_data/save_backup.h
                src/core/libraries/save_data/save_restore.h
                src/core/libraries/save_data/save_instance.cpp
                src/core/libraries/save_data/save_instance.h
                src/core/libraries/save_data/save_memory.cpp
                src/core/libraries/save_data/save_memory.h
                src/core/libraries/save_data/savedata.cpp
                src/core/libraries/save_data/savedata.h
                src/core/libraries/save_data/savedata_error.h
                src/core/libraries/save_data/dialog/savedatadialog.cpp
                src/core/libraries/save_data/dialog/savedatadialog.h
                src/core/libraries/save_data/dialog/savedatadialog_ui.cpp
                src/core/libraries/save_data/dialog/savedatadialog_ui.h
                src/core/libraries/sysmodule/sysmodule.cpp
                src/core/libraries/sysmodule/sysmodule.h
                src/core/libraries/sysmodule/sysmodule_internal.cpp
                src/core/libraries/sysmodule/sysmodule_internal.h
                src/core/libraries/sysmodule/sysmodule_error.h
                src/core/libraries/sysmodule/sysmodule_table.h
                src/core/libraries/system/systemservice.cpp
                src/core/libraries/system/systemservice.h
                src/core/libraries/system/systemservice_error.h
                src/core/libraries/system/userservice.cpp
                src/core/libraries/system/userservice.h
                src/core/libraries/system/userservice_error.h
                src/core/libraries/app_content/app_content.cpp
                src/core/libraries/app_content/app_content.h
                src/core/libraries/app_content/app_content_error.h
                src/core/libraries/rtc/rtc.cpp
                src/core/libraries/rtc/rtc.h
                src/core/libraries/rtc/rtc_error.h
                src/core/libraries/rudp/rudp.cpp
                src/core/libraries/rudp/rudp.h
                src/core/libraries/disc_map/disc_map.cpp
                src/core/libraries/disc_map/disc_map.h
                src/core/libraries/disc_map/disc_map_codes.h
                src/core/libraries/ngs2/ngs2.cpp
                src/core/libraries/ngs2/ngs2.h
                src/core/libraries/ngs2/ngs2_error.h
                src/core/libraries/ngs2/ngs2_impl.cpp
                src/core/libraries/ngs2/ngs2_impl.h
                src/core/libraries/ngs2/ngs2_custom.cpp
                src/core/libraries/ngs2/ngs2_custom.h
                src/core/libraries/ngs2/ngs2_reverb.cpp
                src/core/libraries/ngs2/ngs2_reverb.h
                src/core/libraries/ngs2/ngs2_geom.cpp
                src/core/libraries/ngs2/ngs2_geom.h
                src/core/libraries/ngs2/ngs2_pan.cpp
                src/core/libraries/ngs2/ngs2_pan.h
                src/core/libraries/ngs2/ngs2_report.cpp
                src/core/libraries/ngs2/ngs2_report.h
                src/core/libraries/ngs2/ngs2_eq.cpp
                src/core/libraries/ngs2/ngs2_eq.h
                src/core/libraries/ngs2/ngs2_mastering.cpp
                src/core/libraries/ngs2/ngs2_mastering.h
                src/core/libraries/ngs2/ngs2_sampler.cpp
                src/core/libraries/ngs2/ngs2_sampler.h
                src/core/libraries/ngs2/ngs2_submixer.cpp
                src/core/libraries/ngs2/ngs2_submixer.h
                src/core/libraries/ajm/ajm_error.h
                src/core/libraries/audio3d/audio3d.cpp
                src/core/libraries/audio3d/audio3d.h
                src/core/libraries/audio3d/audio3d_error.h
                src/core/libraries/game_live_streaming/gamelivestreaming.cpp
                src/core/libraries/game_live_streaming/gamelivestreaming.h
                src/core/libraries/remote_play/remoteplay.cpp
                src/core/libraries/remote_play/remoteplay.h
                src/core/libraries/share_play/shareplay.cpp
                src/core/libraries/share_play/shareplay.h
                src/core/libraries/razor_cpu/razor_cpu.cpp
                src/core/libraries/razor_cpu/razor_cpu.h
                src/core/libraries/mouse/mouse.cpp
                src/core/libraries/mouse/mouse.h
                src/core/libraries/mouse/mouse_error.h
                src/core/libraries/mouse/sdl_mouse.cpp
                src/core/libraries/mouse/sdl_mouse.h
                src/core/libraries/web_browser_dialog/webbrowserdialog.cpp
                src/core/libraries/web_browser_dialog/webbrowserdialog.h
                src/core/libraries/font/font.cpp
                src/core/libraries/font/font.h
                src/core/libraries/font/font_internal.cpp
                src/core/libraries/font/font_internal.h
                src/core/libraries/font/fontft.cpp
                src/core/libraries/font/fontft.h
                src/core/libraries/font/fontft_internal.cpp
                src/core/libraries/font/fontft_internal.h
                src/core/libraries/font/font_error.h
                src/core/libraries/content_export/content_export.cpp
                src/core/libraries/content_export/content_export.h
                src/core/libraries/content_export/content_export_error.h
                src/core/libraries/video_recording/video_recording.cpp
                src/core/libraries/video_recording/video_recording.h
                src/core/libraries/video_recording/video_recording_error.h
                src/core/libraries/invitation_dialog/invitation_dialog.cpp
                src/core/libraries/invitation_dialog/invitation_dialog.h
                src/core/libraries/invitation_dialog/invitation_dialog_ui.cpp
                src/core/libraries/invitation_dialog/invitation_dialog_ui.h
)

set(VIDEOOUT_LIB src/core/libraries/videoout/buffer.h
                 src/core/libraries/videoout/driver.cpp
                 src/core/libraries/videoout/driver.h
                 src/core/libraries/videoout/video_out.cpp
                 src/core/libraries/videoout/video_out.h
                 src/core/libraries/videoout/videoout_error.h
)

set(HLE_LIBC_INTERNAL_LIB src/core/libraries/libc_internal/libc_internal.cpp
                 src/core/libraries/libc_internal/libc_internal.h
                 src/core/libraries/libc_internal/libc_internal_io.cpp
                 src/core/libraries/libc_internal/libc_internal_io.h
                 src/core/libraries/libc_internal/libc_internal_memory.cpp
                 src/core/libraries/libc_internal/libc_internal_memory.h
                 src/core/libraries/libc_internal/libc_internal_str.cpp
                 src/core/libraries/libc_internal/libc_internal_str.h
                 src/core/libraries/libc_internal/libc_internal_math.cpp
                 src/core/libraries/libc_internal/libc_internal_math.h
                 src/core/libraries/libc_internal/libc_internal_threads.cpp
                 src/core/libraries/libc_internal/libc_internal_threads.h
                 src/core/libraries/libc_internal/printf.h
)

set(IME_LIB src/core/libraries/ime/error_dialog.cpp
            src/core/libraries/ime/error_dialog.h
            src/core/libraries/ime/ime_common.h
            src/core/libraries/ime/ime_kb_layout.cpp
            src/core/libraries/ime/ime_kb_layout.h
            src/core/libraries/ime/ime_dialog_ui.cpp
            src/core/libraries/ime/ime_dialog_ui.h
            src/core/libraries/ime/ime_dialog.cpp
            src/core/libraries/ime/ime_dialog.h
            src/core/libraries/ime/ime_ui.cpp
            src/core/libraries/ime/ime_ui.h
            src/core/libraries/ime/ime_ui_shared.cpp
            src/core/libraries/ime/ime_ui_shared.h
            src/core/libraries/ime/ime.cpp
            src/core/libraries/ime/ime.h
            src/core/libraries/ime/ime_error.h
)

set(PAD_LIB src/core/libraries/pad/pad.cpp
            src/core/libraries/pad/pad.h
            src/core/libraries/pad/pad_errors.h
)

set(SYSTEM_GESTURE_LIB
            src/core/libraries/system_gesture/system_gesture.cpp
            src/core/libraries/system_gesture/system_gesture.h
)

set(PNG_LIB src/core/libraries/libpng/pngdec.cpp
            src/core/libraries/libpng/pngdec.h
            src/core/libraries/libpng/pngdec_error.h
            src/core/libraries/libpng/pngenc.cpp
            src/core/libraries/libpng/pngenc.h
            src/core/libraries/libpng/pngenc_error.h
)

set(JPEG_LIB src/core/libraries/jpeg/jpeg_error.h
             src/core/libraries/jpeg/jpegenc.cpp
             src/core/libraries/jpeg/jpegenc.h
)

set(PLAYGO_LIB src/core/libraries/playgo/playgo.cpp
               src/core/libraries/playgo/playgo.h
               src/core/libraries/playgo/playgo_dialog.cpp
               src/core/libraries/playgo/playgo_dialog.h
               src/core/libraries/playgo/playgo_types.h
)

set(RANDOM_LIB src/core/libraries/random/random.cpp
               src/core/libraries/random/random.h
               src/core/libraries/random/random_error.h
)

set(USBD_LIB src/core/libraries/usbd/usbd.cpp
             src/core/libraries/usbd/usbd.h
             src/core/libraries/usbd/usb_backend.h
             src/core/libraries/usbd/emulated/dimensions.cpp
             src/core/libraries/usbd/emulated/dimensions.h
             src/core/libraries/usbd/emulated/infinity.cpp
             src/core/libraries/usbd/emulated/infinity.h
             src/core/libraries/usbd/emulated/skylander.cpp
             src/core/libraries/usbd/emulated/skylander.h
)

set(FIBER_LIB src/core/libraries/fiber/fiber_context.cpp
              src/core/libraries/fiber/fiber.cpp
              src/core/libraries/fiber/fiber.h
              src/core/libraries/fiber/fiber_error.h
)

set(VDEC_LIB src/core/libraries/videodec/video_utils.cpp
             src/core/libraries/videodec/video_utils.h
             src/core/libraries/videodec/videodec2_impl.cpp
             src/core/libraries/videodec/videodec2_impl.h
             src/core/libraries/videodec/videodec2.cpp
             src/core/libraries/videodec/videodec2.h
             src/core/libraries/videodec/videodec2_avc.h
             src/core/libraries/videodec/videodec.cpp
             src/core/libraries/videodec/videodec.h
             src/core/libraries/videodec/videodec_error.h
             src/core/libraries/videodec/videodec_impl.cpp
             src/core/libraries/videodec/videodec_impl.h
)

set(NP_LIBS src/core/libraries/np/np_error.h
            src/core/libraries/np/np_common.cpp
            src/core/libraries/np/np_common.h  
            src/core/libraries/np/np_manager.cpp
            src/core/libraries/np/np_manager.h
            src/core/libraries/np/np_matching2/np_matching2.cpp
            src/core/libraries/np/np_matching2/np_matching2.h
            src/core/libraries/np/np_matching2/np_matching2_internal.cpp
            src/core/libraries/np/np_matching2/np_matching2_internal.h
            src/core/libraries/np/np_matching2/np_matching2_mm.cpp
            src/core/libraries/np/np_matching2/np_matching2_mm.h
            src/core/libraries/np/np_matching2/np_matching2_signaling.cpp
            src/core/libraries/np/np_matching2/np_matching2_signaling.h
            src/core/libraries/np/np_types2.h
            src/core/libraries/np/np_trophy.cpp
            src/core/libraries/np/np_trophy.h
            src/core/libraries/np/trophy_ui.cpp
            src/core/libraries/np/trophy_ui.h
            src/core/libraries/np/np_party.cpp
            src/core/libraries/np/np_party.h
            src/core/libraries/np/np_auth.cpp
            src/core/libraries/np/np_auth.h
            src/core/libraries/np/np_sns_facebook_dialog.cpp
            src/core/libraries/np/np_sns_facebook_dialog.h
            src/core/libraries/np/np_partner.cpp
            src/core/libraries/np/np_partner.h
            src/core/libraries/np/object_manager.h
            src/core/libraries/np/np_handler.cpp
            src/core/libraries/np/np_handler.h
            src/core/libraries/np/friends/friends_coop.cpp
            src/core/libraries/np/friends/friends_coop.h
            src/core/libraries/np/friends/friends_password.h
            src/core/libraries/np/np_commerce/np_commerce.cpp
            src/core/libraries/np/np_commerce/np_commerce.h
            src/core/libraries/np/np_commerce/np_commerce_ui.cpp
            src/core/libraries/np/np_commerce/np_commerce_ui.h
            src/core/libraries/np/np_profile_dialog/np_profile_dialog.cpp
            src/core/libraries/np/np_profile_dialog/np_profile_dialog.h
            src/core/libraries/np/np_profile_dialog/np_profile_dialog_ui.cpp
            src/core/libraries/np/np_profile_dialog/np_profile_dialog_ui.h
            src/core/libraries/np/np_score/np_score.cpp
            src/core/libraries/np/np_score/np_score.h
            src/core/libraries/np/np_score/np_score_ctx.h
            src/core/libraries/np/np_signaling/np_signaling.cpp
            src/core/libraries/np/np_signaling/np_signaling.h
            src/core/libraries/np/np_signaling/np_signaling_state.cpp
            src/core/libraries/np/np_signaling/np_signaling_state.h
            src/core/libraries/np/np_signaling/np_signaling_helpers.cpp
            src/core/libraries/np/np_signaling/np_signaling_helpers.h
            src/core/libraries/np/np_signaling/np_signaling_stubs.cpp
            src/core/libraries/np/np_signaling/np_signaling_stubs.h
            src/core/libraries/np/np_web_api/np_web_api.cpp
            src/core/libraries/np/np_web_api/np_web_api.h
            src/core/libraries/np/np_web_api/np_web_api_internal.cpp
            src/core/libraries/np/np_web_api/np_web_api_internal.h
            src/core/libraries/np/np_web_api2/np_web_api2.cpp
            src/core/libraries/np/np_web_api2/np_web_api2.h
            src/core/libraries/np/np_web_api2/np_web_api2_internal.cpp
            src/core/libraries/np/np_web_api2/np_web_api2_internal.h
            src/core/libraries/np/np_web_api2/np_web_api2_context.cpp
            src/core/libraries/np/np_web_api2/np_web_api2_context.h
            src/core/libraries/np/np_web_api2/np_web_api2_push_event.cpp
            src/core/libraries/np/np_web_api2/np_web_api2_push_event.h
            src/core/libraries/np/np_tus/np_tus.cpp
            src/core/libraries/np/np_tus/np_tus.h
            src/core/libraries/np/np_tus/np_tus_ctx.h
)

set(ZLIB_LIB src/core/libraries/zlib/zlib.cpp
             src/core/libraries/zlib/zlib_sce.h
             src/core/libraries/zlib/zlib_error.h
)

set(VR_LIBS  src/core/libraries/hmd/hmd.cpp
             src/core/libraries/hmd/hmd_reprojection.cpp
             src/core/libraries/hmd/hmd_distortion.cpp
             src/core/libraries/hmd/hmd.h
             src/core/libraries/hmd/hmd_setup_dialog.cpp
             src/core/libraries/hmd/hmd_setup_dialog.h
             src/core/libraries/vr_tracker/vr_tracker.cpp
             src/core/libraries/vr_tracker/vr_tracker.h
)

set(MISC_LIBS  src/core/libraries/screenshot/screenshot.cpp
               src/core/libraries/screenshot/screenshot.h
               src/core/libraries/move/move.cpp
               src/core/libraries/move/move.h
               src/core/libraries/move/move_error.h
               src/core/libraries/ulobjmgr/ulobjmgr.cpp
               src/core/libraries/ulobjmgr/ulobjmgr.h
               src/core/libraries/signin_dialog/signindialog.cpp
               src/core/libraries/signin_dialog/signindialog.h
)

set(CAMERA_LIBS  src/core/libraries/camera/camera.cpp
                 src/core/libraries/camera/camera.h
                 src/core/libraries/camera/camera_error.h
)

set(COMPANION_LIBS  src/core/libraries/companion/companion_httpd.cpp
                    src/core/libraries/companion/companion_httpd.h
                    src/core/libraries/companion/companion_util.cpp
                    src/core/libraries/companion/companion_util.h
                    src/core/libraries/companion/companion_error.h
)
set(DEV_TOOLS src/core/devtools/layer.cpp
              src/core/devtools/layer.h
              src/core/devtools/layer_extra.cpp
              src/core/devtools/options.cpp
              src/core/devtools/options.h
              src/core/devtools/gcn/gcn_context_regs.cpp
              src/core/devtools/gcn/gcn_op_names.cpp
              src/core/devtools/gcn/gcn_shader_regs.cpp
              src/core/devtools/widget/cmd_list.cpp
              src/core/devtools/widget/cmd_list.h
              src/core/devtools/widget/common.h
              src/core/devtools/widget/frame_dump.cpp
              src/core/devtools/widget/frame_dump.h
              src/core/devtools/widget/frame_graph.cpp
              src/core/devtools/widget/frame_graph.h
              src/core/devtools/widget/imgui_memory_editor.h
              src/core/devtools/widget/memory_map.cpp
              src/core/devtools/widget/memory_map.h
              src/core/devtools/widget/module_list.cpp
              src/core/devtools/widget/module_list.h
              src/core/devtools/widget/reg_popup.cpp
              src/core/devtools/widget/reg_popup.h
              src/core/devtools/widget/reg_view.cpp
              src/core/devtools/widget/reg_view.h
              src/core/devtools/widget/shader_list.cpp
              src/core/devtools/widget/shader_list.h
              src/core/devtools/widget/text_editor.cpp
              src/core/devtools/widget/text_editor.h
)

set(COMMON src/common/logging/classes.h
           src/common/logging/formatter.h
           src/common/logging/log.cpp
           src/common/logging/log.h
           src/common/logging/log_file_sink.h
           src/common/aes.h
           src/common/alignment.h
           src/common/arch.h
           src/common/assert.cpp
           src/common/render_diagnostic.cpp
           src/common/render_diagnostic.h
           src/common/crash_record.cpp
           src/common/crash_record.h
           src/common/assert.h
           src/common/bit_array.h
           src/common/bit_field.h
           src/common/bounded_threadsafe_queue.h
           src/common/concepts.h
           src/common/cstring.h
           src/common/debug.h
           src/common/decoder.cpp
           src/common/decoder.h
           src/common/elf_info.h
           src/common/endian.h
           src/common/enum.h
           src/common/incremental_id.h
           src/common/io_file.cpp
           src/common/io_file.h
           src/common/lru_cache.h
           src/common/error.cpp
           src/common/error.h
           src/common/fixed_value.h
           src/common/func_traits.h
           src/common/native_clock.cpp
           src/common/native_clock.h
           src/common/path_util.cpp
           src/common/path_util.h
           src/common/object_pool.h
           src/common/polyfill_thread.h
           src/common/range_lock.h
           src/common/rdtsc.cpp
           src/common/rdtsc.h
           src/common/recursive_lock.cpp
           src/common/recursive_lock.h
           src/common/scope_exit.h
           src/common/serdes.h
           src/common/sha1.h
           src/common/shared_first_mutex.h
           src/common/signal_context.h
           src/common/signal_context.cpp
           src/common/singleton.h
           src/common/slab_heap.h
           src/common/slot_vector.h
           src/common/spin_lock.cpp
           src/common/spin_lock.h
           src/common/stb.cpp
           src/common/stb.h
           src/common/string_literal.h
           src/common/string_util.cpp
           src/common/string_util.h
           src/common/thread.cpp
           src/common/thread.h
           src/common/slow_scope.cpp
           src/common/slow_scope.h
           src/common/types.h
           src/common/uint128.h
           src/common/unique_function.h
           src/common/va_ctx.h
           src/common/ntapi.h
           src/common/ntapi.cpp
           src/common/number_utils.h
           src/common/number_utils.cpp
           src/common/memory_patcher.h
           src/common/memory_patcher.cpp
           ${CMAKE_CURRENT_BINARY_DIR}/src/common/scm_rev.cpp
           src/common/scm_rev.h
           src/common/key_manager.cpp
           src/common/key_manager.h
)

if (ENABLE_DISCORD_RPC)
    list(APPEND COMMON src/common/discord_rpc_handler.cpp src/common/discord_rpc_handler.h)
endif()

set(CORE src/core/aerolib/stubs.cpp
         src/core/aerolib/stubs.h
         src/core/aerolib/aerolib.cpp
         src/core/aerolib/aerolib.h
         src/core/address_space.cpp
         src/core/address_space.h
         src/core/file_sys/devices/base_device.cpp
         src/core/file_sys/devices/base_device.h
         src/core/file_sys/devices/ioccom.h
         src/core/file_sys/devices/logger.cpp
         src/core/file_sys/devices/logger.h
         src/core/file_sys/devices/nop_device.h
         src/core/file_sys/devices/console_device.cpp
         src/core/file_sys/devices/console_device.h
         src/core/file_sys/devices/deci_tty_device.cpp
         src/core/file_sys/devices/deci_tty_device.h
         src/core/file_sys/devices/random_device.cpp
         src/core/file_sys/devices/random_device.h
         src/core/file_sys/devices/rng_device.cpp
         src/core/file_sys/devices/rng_device.h
         src/core/file_sys/devices/urandom_device.cpp
         src/core/file_sys/devices/urandom_device.h
         src/core/file_sys/devices/srandom_device.cpp
         src/core/file_sys/devices/srandom_device.h
         src/core/file_sys/devices/zero_device.cpp
         src/core/file_sys/devices/zero_device.h
         src/core/file_sys/directories/base_directory.cpp
         src/core/file_sys/directories/base_directory.h
         src/core/file_sys/directories/normal_directory.cpp
         src/core/file_sys/directories/normal_directory.h
         src/core/file_sys/directories/pfs_directory.cpp
         src/core/file_sys/directories/pfs_directory.h
         src/core/file_format/pfs.h
         src/core/file_format/psf.cpp
         src/core/file_format/psf.h
         src/core/file_format/playgo_chunk.cpp
         src/core/file_format/playgo_chunk.h
         src/core/file_format/trp.cpp
         src/core/file_format/trp.h
         src/core/file_format/npbind.cpp
         src/core/file_format/npbind.h
         src/core/file_sys/file_override.cpp
         src/core/file_sys/file_override.h
         src/core/file_sys/file_override_decide.h
         src/core/file_sys/fs.cpp
         src/core/file_sys/fs.h
         src/core/file_sys/ifile.cpp
         src/core/file_sys/ifile.h
         src/core/file_sys/backends/host_fs.cpp
         src/core/file_sys/backends/host_fs.h
         src/core/file_sys/backends/zarchive_fs.cpp
         src/core/file_sys/backends/zarchive_fs.h
         src/core/ipc/ipc.cpp
         src/core/ipc/ipc.h
         src/core/loader/dwarf.cpp
         src/core/loader/dwarf.h
         src/core/loader/elf.cpp
         src/core/loader/elf.h
         src/core/loader/symbols_resolver.h
         src/core/loader/symbols_resolver.cpp
         src/core/libraries/libs.h
         src/core/libraries/libs.cpp
         ${AJM_LIB}
         ${AVPLAYER_LIB}
         ${AUDIO_LIB}
         ${GNM_LIB}
         ${KERNEL_LIB}
         ${NETWORK_LIBS}
         ${SYSTEM_LIBS}
         ${HLE_LIBC_INTERNAL_LIB}
         ${PAD_LIB}
         ${SYSTEM_GESTURE_LIB}
         ${VIDEOOUT_LIB}
         ${NP_LIBS}
         ${PNG_LIB}
         ${JPEG_LIB}
         ${PLAYGO_LIB}
         ${RANDOM_LIB}
         ${USBD_LIB}
         ${ZLIB_LIB}
         ${MISC_LIBS}
         ${IME_LIB}
         ${VDEC_LIB}
         ${VR_LIBS}
         ${CAMERA_LIBS}
         ${COMPANION_LIBS}
         ${DEV_TOOLS}
         src/core/debug_state.cpp
         src/core/debug_state.h
         src/core/debugger.cpp
         src/core/debugger.h
         src/core/linker.cpp
         src/core/linker.h
         src/core/memory.cpp
         src/core/memory.h
         src/core/module.cpp
         src/core/module.h
         src/core/vr/anim_classes.h
         src/core/vr/arm_ik.h
         src/core/vr/bb_weapons.h
         src/core/vr/bloodborne_assets.cpp
         src/core/vr/bloodborne_assets.h
         src/core/vr/bloodborne_body.cpp
         src/core/vr/bloodborne_body.h
         src/core/vr/bloodborne_skeleton.cpp
         src/core/vr/bloodborne_skeleton.h
         src/core/vr/bloodborne_camera.cpp
         src/core/vr/bloodborne_camera.h
         src/core/vr/bloodborne_cinematic.cpp
         src/core/vr/bloodborne_cinematic.h
         src/core/vr/bloodborne_evasion.cpp
         src/core/vr/bloodborne_evasion.h
         src/core/vr/bloodborne_facing.cpp
         src/core/vr/bloodborne_facing.h
         src/core/vr/bloodborne_gun.cpp
         src/core/vr/bloodborne_gun.h
         src/core/vr/bloodborne_givekit.cpp
         src/core/vr/bloodborne_givekit.h
         src/core/vr/bloodborne_cold_one.cpp
         src/core/vr/bloodborne_cold_one.h
         src/core/vr/bloodborne_kos_lights.cpp
         src/core/vr/bloodborne_kos_lights.h
         src/core/vr/enemy_flames.h
         src/core/vr/other_flames.h
         src/core/vr/nozzle_smoke.h
         src/core/vr/flame_light.h
         src/core/vr/flame_spray.h
         src/core/vr/flame_spray_codec.h
         src/core/vr/bloodborne_flame_spray.cpp
         src/core/vr/bloodborne_flame_spray.h
         src/core/vr/bloodborne_ebrietas.cpp
         src/core/vr/bloodborne_ebrietas.h
         src/core/vr/ebrietas_effect.h
         src/core/vr/ebrietas_effect_codec.h
         src/core/vr/bloodborne_star_sheet.cpp
         src/core/vr/bloodborne_star_sheet.h
         src/core/vr/star_sheet.h
         src/core/vr/star_sheet_codec.h
         src/core/vr/bloodborne_lamp_light.cpp
         src/core/vr/bloodborne_lamp_light.h
         src/core/vr/bloodborne_woods_shadows.cpp
         src/core/vr/bloodborne_woods_shadows.h
         src/core/vr/fog_emitters.h
         src/core/vr/map_lights.h
         src/core/vr/map_objects.h
         src/core/vr/woods_shadows.h
         src/core/vr/door_knock.h
         src/core/vr/dual_blades.h
         src/core/vr/lamp_light.h
         src/core/vr/cold_one.h
         src/core/vr/cold_one_audio.cpp
         src/core/vr/cold_one_audio.h
         src/core/vr/kos_lights_data.h
         src/core/vr/kos_lights_icon.h
         src/core/vr/bloodborne_heal.cpp
         src/core/vr/bloodborne_heal.h
         src/core/vr/bloodborne_held.cpp
         src/core/vr/bloodborne_held.h
         src/core/vr/bloodborne_shoulder.cpp
         src/core/vr/bloodborne_shoulder.h
         src/core/vr/bloodborne_iframes.cpp
         src/core/vr/bloodborne_iframes.h
         src/core/vr/bloodborne_ragdoll.cpp
         src/core/vr/bloodborne_ragdoll.h
         src/core/vr/bloodborne_sever.cpp
         src/core/vr/bloodborne_sever.h
         src/core/vr/sever_cache.h
         src/core/vr/sever_enemy.h
         src/core/vr/sever_feel.h
         src/core/vr/sever_jobs.h
         src/core/vr/sever_mesh.cpp
         src/core/vr/sever_mesh.h
         src/core/vr/sever_model.cpp
         src/core/vr/sever_model.h
         src/core/vr/sever_parts.h
         src/core/vr/sever_policy.h
         src/core/vr/sever_pose.h
         src/core/vr/sever_rig.h
         src/core/vr/bloodborne_corpse.cpp
         src/core/vr/bloodborne_wheelchair.cpp
         src/core/vr/bloodborne_wheelchair.h
         src/core/vr/wheelchair.h
         src/core/vr/bloodborne_corpse.h
         src/core/vr/corpse_hands.h
         src/core/vr/ragdoll_deaths.h
         src/core/vr/ragdoll_kill.h
         src/core/vr/bloodborne_stagger.cpp
         src/core/vr/bloodborne_stagger.h
         src/core/vr/bloodborne_visceral_stage.cpp
         src/core/vr/write_watch.cpp
         src/core/vr/write_watch.h
         src/core/vr/bloodborne_visceral_stage.h
         src/core/vr/visceral_stage.h
         src/core/vr/bloodborne_visceral_pull.cpp
         src/core/vr/bloodborne_visceral_pull.h
         src/core/vr/plunge.h
         src/core/vr/bow.h
         src/core/vr/bow_channel.h
         src/core/vr/torch_lift.h
         src/core/vr/trick_weapons.h
         src/core/vr/solid_weapon.h
         src/core/vr/weapon_fit.h
         src/core/vr/weapon_simple.h
         src/core/vr/weapon_authored.h
         src/core/vr/weapon_authored_data.h
         src/core/vr/weapon_mesh.h
         src/core/vr/bloodborne_weapon_shape.cpp
         src/core/vr/bloodborne_weapon_shape.h
         src/core/vr/sparks.h
         src/core/vr/weapon_wall.h
         src/core/vr/blade_sounds.h
         src/core/vr/visceral_pull.h
         src/core/vr/riposte_style.h
         src/core/vr/stagger_speed.h
         src/core/vr/bloodborne_layout.h
         src/core/vr/bloodborne_melee.cpp
         src/core/vr/bloodborne_melee.h
         src/core/vr/bloodborne_menu.cpp
         src/core/vr/bloodborne_menu.h
         src/core/vr/bloodborne_enemy_bars.cpp
         src/core/vr/bloodborne_enemy_bars.h
         src/core/vr/bloodborne_partner_parts.cpp
         src/core/vr/bloodborne_partner_parts.h
         src/core/vr/bloodborne_push.cpp
         src/core/vr/bloodborne_push.h
         src/core/vr/push_policy.h
         src/core/vr/bloodborne_lights.cpp
         src/core/vr/bloodborne_shadow_cascades.cpp
         src/core/vr/bloodborne_shadow_cascades.h
         src/core/vr/muzzle_flash.h
         src/core/vr/moon_screen.h
         src/core/vr/bloodborne_lights.h
         src/core/vr/bloodborne_status.cpp
         src/core/vr/bloodborne_status.h
         src/core/vr/bloodborne_summon_bell.cpp
         src/core/vr/bloodborne_coop.cpp
         src/core/vr/bloodborne_seamless.cpp
         src/core/vr/coop_boss_ai.h
         src/core/vr/bloodborne_boss_ai.inl
         src/core/vr/bloodborne_seamless.h
         src/core/vr/bloodborne_coop.h
         src/core/vr/bloodborne_solo.h
         src/core/vr/bloodborne_levers.cpp
         src/core/vr/bloodborne_levers.h
         src/core/vr/bloodborne_pickup.cpp
         src/core/vr/bloodborne_pickup.h
         src/core/vr/bloodborne_gpu_memory.cpp
         src/core/vr/bloodborne_gpu_memory.h
         src/core/vr/bloodborne_movie.cpp
         src/core/vr/bloodborne_movie.h
         src/core/vr/bloodborne_occlusion.cpp
         src/core/vr/bloodborne_occlusion.h
         src/core/vr/hidden_scenery.h
         src/core/vr/hidden_view.h
         src/core/vr/bloodborne_render_jobs.cpp
         src/core/vr/bloodborne_render_jobs.h
         src/core/vr/bloodborne_frame_rate.cpp
         src/core/vr/bloodborne_frame_rate.h
         src/core/vr/cutscene_frame_limit.h
         src/core/vr/bloodborne_lamps.cpp
         src/core/vr/game_reflections.cpp
         src/core/vr/game_reflections.h
         src/core/vr/bloodborne_respec.cpp
         src/core/vr/bloodborne_respec.h
         src/core/vr/doll_respec.h
         src/core/vr/respec_feel.h
         src/core/vr/bloodborne_lamps.h
         src/core/vr/vial_refill.h
         src/core/vr/rolling_mist.h
         src/core/vr/soft_save.cpp
         src/core/vr/soft_save.h
         src/core/vr/soft_save_channel.h
         src/core/vr/soft_save_page.h
         src/core/vr/soft_save_policy.h
         src/core/vr/soft_save_read_lease.h
         src/core/vr/soft_save_storage.h
         src/core/vr/soft_save_paths.h
         src/core/vr/lamp_channel.h
         src/core/vr/lamp_sequence.h
         src/core/vr/lamp_presentation.h
    src/core/vr/lamp_page.h
    src/core/vr/lamp_native.h
         src/core/vr/lamp_travel.h
         src/core/vr/bloodborne_pose.cpp
         src/core/vr/bloodborne_pose.h
         src/core/vr/pickup_gate.h
         src/core/vr/bloodborne_motion.cpp
         src/core/vr/bloodborne_motion.h
         src/core/vr/bloodborne_deflect.cpp
         src/core/vr/bloodborne_deflect.h
         src/core/vr/bullet_deflect.h
         src/core/vr/bloodborne_quickitems.cpp
         src/core/vr/bloodborne_quickitems.h
         src/core/vr/bloodborne_transform.cpp
         src/core/vr/bloodborne_transform.h
         src/core/vr/bloodborne_headshot.cpp
         src/core/vr/bloodborne_headshot.h
         src/core/vr/headshot.h
         src/core/vr/bloodborne_tuning.cpp
         src/core/vr/bloodborne_tuning.h
         src/core/vr/bloodborne_vitals.cpp
         src/core/vr/bloodborne_watch.cpp
         src/core/vr/bloodborne_watch.h
         src/core/vr/wrist_watch.h
         src/core/vr/watch_lid.h
         src/core/vr/watch_audio.cpp
         src/core/vr/watch_audio.h
         src/core/vr/beast_breath.h
         src/core/vr/bloodborne_vitals.h
         src/core/vr/bloodborne_vrtile.cpp
         src/core/vr/bloodborne_vrtile.h
         src/core/vr/bloodborne_whip.cpp
         src/core/vr/bloodborne_whip.h
         src/core/vr/whip_audio.cpp
         src/core/vr/whip_audio.h
         src/core/vr/fsb_sample.cpp
         src/core/vr/game_sounds.cpp
         src/core/vr/game_sounds.h
         src/core/vr/fsb_sample.h
         src/core/vr/grind_audio.cpp
         src/core/vr/grind_audio.h
         src/core/vr/quick_use_audio.h
         src/core/vr/blood_draw.h
         src/core/vr/blood_draw_channel.h
         src/core/vr/status_corners.h
         src/core/vr/blacksky_eye.h
         src/core/vr/tool_empty_audio.h
         src/core/vr/tool_empty_audio.cpp
         src/core/vr/item_audio.h
         src/core/vr/item_audio.cpp
         src/core/vr/weapon_voice.h
         src/core/vr/weapon_voice.cpp
         src/core/vr/charge_audio.h
         src/core/vr/charge_audio.cpp
         src/core/vr/thunder_audio.h
         src/core/vr/thunder_audio.cpp
         src/core/vr/tonitrus_charge.h
         src/core/vr/tonitrus_charge.cpp
         src/core/vr/furnace_audio.h
         src/core/vr/furnace_audio.cpp
         src/core/vr/whip_damage.h
         src/core/vr/body_channel.cpp
         src/core/vr/body_channel.h
         src/core/vr/body_facing.h
         src/core/vr/body_feedback.h
         src/core/vr/body_frame.h
         src/core/vr/body_presets.h
         src/core/vr/body_settings.cpp
         src/core/vr/body_settings.h
         src/core/vr/body_solver.h
         src/core/vr/c0000_anim_lengths.h
         src/core/vr/c0000_rig.h
         src/core/vr/c0000_skeleton.h
         src/core/vr/c0000_transform_lengths.h
         src/core/vr/camera_frame.h
         src/core/vr/camera_gap.h
         src/core/vr/cinematic_state.h
         src/core/vr/combat_channel.cpp
         src/core/vr/combat_channel.h
         src/core/vr/evasion.h
         src/core/vr/head_room.h
         src/core/vr/gfx_tile.h
         src/core/vr/grip_adjust.h
         src/core/vr/gun_aim.h
         src/core/vr/gun_settings.cpp
         src/core/vr/gun_settings.h
         src/core/vr/gun_reload.h
         src/core/vr/gun_reload_audio.h
         src/core/vr/gun_reload_audio.cpp
         src/core/vr/monocular_audio.h
         src/core/vr/monocular_audio.cpp
         src/core/vr/lever_audio.cpp
         src/core/vr/lever_audio.h
         src/core/vr/clip_audio.h
         src/core/vr/whistle_audio.cpp
         src/core/vr/whistle_audio.h
         src/core/vr/hand_grip.h
         src/core/vr/held_item.h
         src/core/vr/hook_util.cpp
         src/core/vr/hook_util.h
         src/core/vr/readable_memory.cpp
         src/core/vr/readable_memory.h
         src/core/vr/hook_wrap.cpp
         src/core/vr/hook_wrap.h
         src/core/vr/iframe_extend.h
         src/core/vr/inframe.cpp
         src/core/vr/inframe.h
         src/core/vr/inframe_labels.h
         src/core/vr/render_palm.h
         src/core/vr/inject_hold.h
         src/core/vr/lean_dodge.h
         src/core/vr/live_tune.cpp
         src/core/vr/live_tune.h
         src/core/vr/melee_moves.h
         src/core/vr/melee_settings.cpp
         src/core/vr/melee_settings.h
         src/core/vr/melee_window.h
         src/core/vr/motion_camera.h
         src/core/vr/near_code.cpp
         src/core/vr/near_code.h
         src/core/vr/pose_channel.h
         src/core/vr/pose_gestures.h
         src/core/vr/quick_channel.cpp
         src/core/vr/quick_channel.h
         src/core/vr/quick_items.h
         src/core/vr/quick_settings.cpp
         src/core/vr/quick_settings.h
         src/core/vr/render_tilt.h
         src/core/vr/seqlock.h
         src/core/vr/swing_detector.h
         src/core/vr/transform.h
         src/core/vr/transform_clips.h
         src/core/vr/transform_settings.cpp
         src/core/vr/transform_settings.h
         src/core/vr/ui_layout.h
         src/core/vr/ui_lock_marker.h
         src/core/vr/ui_conditions.h
         src/core/vr/conditions_channel.h
         src/core/vr/status_drain.h
         src/core/vr/vitals.h
         src/core/vr/vitals_channel.cpp
         src/core/vr/vitals_channel.h
         src/core/vr/vr_session.cpp
         src/core/vr/card_memory.cpp
         src/core/vr/card_memory.h
         src/core/vr/card_tier.h
         src/core/vr/vr_session.h
         src/core/vr/native_turn.h
         src/core/vr/native_turn_prepare.h
         src/core/vr/bc7_decode.h
         src/core/vr/sky_textures.cpp
         src/core/vr/sky_textures.h
         src/core/vr/game_font.h
         src/core/vr/vr_ini.h
         src/core/vr/vr_page.h
         src/core/vr/aa_mode.h
         src/core/vr/auto_rate.h
         src/core/vr/aa_transition.h
         src/core/vr/vr_page_art.h
         src/core/vr/vr_page_draw.h
         src/core/vr/vr_page_render.cpp
         src/core/vr/vr_page_render.h
         src/core/vr/controls_render.cpp
         src/core/vr/controls_render.h
         src/core/vr/controls_session.cpp
         src/core/vr/controls_session.h
         src/core/vr/controls_view.h
         src/core/vr/keyboard_channel.h
         src/core/vr/keyboard_render.cpp
         src/core/vr/keyboard_view.h
         src/core/vr/dlss5_file.cpp
         src/core/vr/dlss5_file.h
         src/core/vr/vr_page_runtime.cpp
         src/core/vr/vr_page_runtime.h
         src/core/vr/tpf_patch.h
         src/core/vr/tile_icon_compose.h
         src/core/vr/vr_tile_goggles_layer.h
         src/core/vr/vr_tile_patch.h
         src/core/vr/whip_chain.h
         src/core/vr/cutter_path.h
         src/core/vr/kos_lash.h
         src/core/vr/whip_lash.h
         src/core/vr/whip_flick.h
         src/core/vr/whip_idle.h
         src/core/vr/whip_moves.h
         src/core/vr/whip_settings.cpp
         src/core/vr/whip_settings.h
         src/core/vr/whip_spin.h
         src/core/platform.h
         src/core/signals.cpp
         src/core/signals.h
         src/core/thread.cpp
         src/core/thread.h
         src/core/tls.cpp
         src/core/tls.h
         src/core/emulator_state.cpp
         src/core/emulator_state.h
         src/core/emulator_settings.cpp
         src/core/emulator_settings.h
         src/core/user_manager.cpp
         src/core/user_manager.h
         src/core/user_settings.cpp
         src/core/user_settings.h
)

if (ARCHITECTURE STREQUAL "x86_64")
    set(CORE ${CORE}
             src/core/cpu_patches.cpp
             src/core/cpu_patches.h
             ${FIBER_LIB})
endif()

set(SHADER_RECOMPILER src/shader_recompiler/profile.h
                      src/shader_recompiler/recompiler.cpp
                      src/shader_recompiler/recompiler.h
                      src/shader_recompiler/resource.h
                      src/shader_recompiler/vr_host_image.cpp
                      src/shader_recompiler/info.h
                      src/shader_recompiler/params.h
                      src/shader_recompiler/vr_motion.h
    src/shader_recompiler/runtime_info.h
                      src/shader_recompiler/specialization.h
                      src/shader_recompiler/backend/bindings.h
                      src/shader_recompiler/backend/spirv/emit_spirv.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv.h
                      src/shader_recompiler/backend/spirv/emit_spirv_atomic.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_barriers.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_bitwise_conversion.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_composite.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_context_get_set.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_convert.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_discard_frag.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_discard_frag.h
                      src/shader_recompiler/backend/spirv/emit_spirv_floating_point.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_image.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_instructions.h
                      src/shader_recompiler/backend/spirv/emit_spirv_integer.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_logical.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_quad_rect.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_quad_rect.h
                      src/shader_recompiler/backend/spirv/emit_spirv_select.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_shared_memory.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_vr_motion.inc
    src/shader_recompiler/backend/spirv/emit_spirv_moon_shadow.cpp
    src/shader_recompiler/backend/spirv/emit_spirv_reflections.cpp
    src/shader_recompiler/backend/spirv/emit_spirv_light_shadow.cpp
    src/shader_recompiler/backend/spirv/emit_spirv_specular_aa.cpp
    src/shader_recompiler/backend/spirv/emit_spirv_bump_shift.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_light_common.h
                      src/shader_recompiler/backend/spirv/emit_spirv_moon_shafts.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_air_light.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_particle_air.cpp
    src/shader_recompiler/backend/spirv/emit_spirv_special.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_undefined.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_warp.cpp
                      src/shader_recompiler/backend/spirv/spirv_emit_context.cpp
                      src/shader_recompiler/backend/spirv/spirv_emit_context.h
                      src/shader_recompiler/frontend/translate/data_share.cpp
                      src/shader_recompiler/frontend/translate/export.cpp
                      src/shader_recompiler/frontend/translate/scalar_alu.cpp
                      src/shader_recompiler/frontend/translate/scalar_flow.cpp
                      src/shader_recompiler/frontend/translate/scalar_memory.cpp
                      src/shader_recompiler/frontend/translate/translate.cpp
                      src/shader_recompiler/frontend/translate/translate.h
                      src/shader_recompiler/frontend/translate/vector_alu.cpp
                      src/shader_recompiler/frontend/translate/vector_interpolation.cpp
                      src/shader_recompiler/frontend/translate/vector_memory.cpp
                      src/shader_recompiler/frontend/control_flow_graph.cpp
                      src/shader_recompiler/frontend/control_flow_graph.h
                      src/shader_recompiler/frontend/copy_shader.cpp
                      src/shader_recompiler/frontend/copy_shader.h
                      src/shader_recompiler/frontend/decode.cpp
                      src/shader_recompiler/frontend/decode.h
                      src/shader_recompiler/frontend/fetch_shader.cpp
                      src/shader_recompiler/frontend/fetch_shader.h
                      src/shader_recompiler/frontend/format.cpp
                      src/shader_recompiler/frontend/instruction.cpp
                      src/shader_recompiler/frontend/instruction.h
                      src/shader_recompiler/frontend/opcodes.h
                      src/shader_recompiler/frontend/structured_control_flow.cpp
                      src/shader_recompiler/frontend/structured_control_flow.h
                      src/shader_recompiler/ir/passes/billboard_face_eye.h
                      src/shader_recompiler/ir/passes/billboard_face_eye_pass.cpp
                      src/shader_recompiler/ir/passes/moon_shadow.h
                      src/shader_recompiler/ir/passes/moon_shadow_pass.cpp
                      src/shader_recompiler/ir/passes/reflections.h
                      src/shader_recompiler/ir/passes/reflections_pass.cpp
                      src/shader_recompiler/ir/passes/ambient_occlusion.h
                      src/shader_recompiler/ir/passes/bounce_light.h
                      src/shader_recompiler/ir/passes/fog_light.h
                      src/shader_recompiler/ir/passes/moon_shafts.h
                      src/shader_recompiler/ir/passes/air_light.h
                      src/shader_recompiler/ir/passes/fog_grid.h
                      src/shader_recompiler/ir/passes/fog_patches.h
                      src/shader_recompiler/ir/passes/air_light_pass.cpp
                      src/shader_recompiler/ir/passes/light_shadow.h
                      src/shader_recompiler/ir/passes/light_shadow_pass.cpp
                      src/shader_recompiler/ir/passes/specular_aa.h
                      src/shader_recompiler/ir/passes/specular_aa_pass.cpp
                      src/shader_recompiler/ir/passes/parallax.h
                      src/shader_recompiler/ir/passes/parallax_pass.cpp
                      src/shader_recompiler/ir/passes/particle_air.h
                      src/shader_recompiler/ir/passes/particle_air_pass.cpp
                      src/shader_recompiler/ir/passes/wet_blood.h
                      src/shader_recompiler/ir/passes/wet_blood_pass.cpp
                      src/shader_recompiler/ir/passes/uniform_constants_pass.cpp
                      src/shader_recompiler/uniform_constants.h
                      src/shader_recompiler/ir/passes/screen_rect_pass.cpp
                      src/shader_recompiler/ir/passes/constant_propagation_pass.cpp
                      src/shader_recompiler/ir/passes/dead_code_elimination_pass.cpp
                      src/shader_recompiler/ir/passes/flatten_extended_userdata_pass.cpp
                      src/shader_recompiler/ir/passes/hull_shader_transform.cpp
                      src/shader_recompiler/ir/passes/identity_removal_pass.cpp
                      src/shader_recompiler/ir/passes/inject_clip_distance_attributes.cpp
                      src/shader_recompiler/ir/passes/ir_passes.h
                      src/shader_recompiler/ir/passes/lower_buffer_format_to_raw.cpp
                      src/shader_recompiler/ir/passes/lower_fp64_to_fp32.cpp
                      src/shader_recompiler/ir/passes/lower_user_clip_planes.cpp
                      src/shader_recompiler/ir/passes/readlane_elimination_pass.cpp
                      src/shader_recompiler/ir/passes/resource_tracking_pass.cpp
                      src/shader_recompiler/ir/passes/ring_access_elimination.cpp
                      src/shader_recompiler/ir/passes/shader_info_collection_pass.cpp
                      src/shader_recompiler/ir/passes/shared_memory_barrier_pass.cpp
                      src/shader_recompiler/ir/passes/shared_memory_simplify_pass.cpp
                      src/shader_recompiler/ir/passes/shared_memory_to_storage_pass.cpp
                      src/shader_recompiler/ir/passes/ssa_rewrite_pass.cpp
                      src/shader_recompiler/ir/abstract_syntax_list.cpp
                      src/shader_recompiler/ir/abstract_syntax_list.h
                      src/shader_recompiler/ir/attribute.cpp
                      src/shader_recompiler/ir/attribute.h
                      src/shader_recompiler/ir/basic_block.cpp
                      src/shader_recompiler/ir/basic_block.h
                      src/shader_recompiler/ir/breadth_first_search.h
                      src/shader_recompiler/ir/condition.h
                      src/shader_recompiler/ir/ir_emitter.cpp
                      src/shader_recompiler/ir/ir_emitter.h
                      src/shader_recompiler/ir/microinstruction.cpp
                      src/shader_recompiler/ir/opcodes.cpp
                      src/shader_recompiler/ir/opcodes.h
                      src/shader_recompiler/ir/opcodes.inc
                      src/shader_recompiler/ir/operand_helper.h
                      src/shader_recompiler/ir/patch.cpp
                      src/shader_recompiler/ir/patch.h
                      src/shader_recompiler/ir/position.h
                      src/shader_recompiler/ir/post_order.cpp
                      src/shader_recompiler/ir/post_order.h
                      src/shader_recompiler/ir/program.cpp
                      src/shader_recompiler/ir/program.h
                      src/shader_recompiler/ir/reinterpret.h
                      src/shader_recompiler/ir/reg.h
                      src/shader_recompiler/ir/type.cpp
                      src/shader_recompiler/ir/type.h
                      src/shader_recompiler/ir/value.cpp
                      src/shader_recompiler/ir/value.h
)

set(VIDEO_CORE src/video_core/amdgpu/cb_db_extent.h
               src/video_core/amdgpu/liverpool.cpp
               src/video_core/amdgpu/liverpool.h
               src/video_core/amdgpu/pixel_format.cpp
               src/video_core/amdgpu/pixel_format.h
               src/video_core/amdgpu/pm4_cmds.h
               src/video_core/amdgpu/pm4_opcodes.h
               src/video_core/amdgpu/regs_color.h
               src/video_core/amdgpu/regs_depth.h
               src/video_core/amdgpu/regs.cpp
               src/video_core/amdgpu/regs.h
               src/video_core/amdgpu/regs_primitive.h
               src/video_core/amdgpu/regs_shader.h
               src/video_core/amdgpu/regs_texture.h
               src/video_core/amdgpu/regs_vertex.h
               src/video_core/amdgpu/resource.h
               src/video_core/amdgpu/tiling.cpp
               src/video_core/amdgpu/tiling.h
               src/video_core/buffer_cache/buffer.cpp
               src/video_core/buffer_cache/active_slots.h
               src/video_core/buffer_cache/buffer.h
               src/video_core/buffer_cache/buffer_cache.cpp
               src/video_core/buffer_cache/buffer_cache.h
               src/video_core/buffer_cache/copy_hash.cpp
               src/video_core/buffer_cache/copy_hash.h
               src/video_core/buffer_cache/known_copies.h
               src/video_core/buffer_cache/upload_staging.cpp
               src/video_core/buffer_cache/upload_staging.h
               src/video_core/buffer_cache/upload_staging_state.h
               src/video_core/buffer_cache/fault_manager.cpp
               src/video_core/buffer_cache/fault_manager.h
               src/video_core/buffer_cache/fill_notes.h
               src/video_core/buffer_cache/read_barrier_logic.h
               src/video_core/buffer_cache/memory_tracker.h
               src/video_core/buffer_cache/range_set.h
               src/video_core/buffer_cache/sparse_bind_batch.h
               src/video_core/buffer_cache/sparse_pool.cpp
               src/video_core/buffer_cache/sparse_pool.h
               src/video_core/buffer_cache/sparse_pool_logic.h
               src/video_core/buffer_cache/region_definitions.h
               src/video_core/buffer_cache/region_manager.h
               src/video_core/renderer_vulkan/liverpool_to_vk.cpp
               src/video_core/renderer_vulkan/liverpool_to_vk.h
               src/video_core/renderer_vulkan/openxr_presenter.cpp
               src/video_core/renderer_vulkan/openxr_presenter.h
               src/video_core/renderer_vulkan/vr_late_warp.cpp
               src/video_core/renderer_vulkan/vr_late_warp.h
               src/video_core/renderer_vulkan/vr_late_warp_math.h
               src/video_core/renderer_vulkan/vr_overlay.cpp
               src/video_core/renderer_vulkan/vr_overlay.h
               src/video_core/renderer_vulkan/vr_overlay_meshes.cpp
               src/video_core/renderer_vulkan/vr_overlay_meshes.h
               src/video_core/renderer_vulkan/vr_page_layer.cpp
               src/video_core/renderer_vulkan/vr_page_layer.h
               src/video_core/renderer_vulkan/vk_common.cpp
               src/video_core/renderer_vulkan/vk_common.h
               src/video_core/renderer_vulkan/vk_compute_pipeline.cpp
               src/video_core/renderer_vulkan/vk_compute_pipeline.h
               src/video_core/renderer_vulkan/vk_gpu_crash.cpp
               src/video_core/renderer_vulkan/vk_gpu_crash.h
               src/video_core/renderer_vulkan/vk_gpu_pass_profiler.cpp
               src/video_core/renderer_vulkan/vk_gpu_pass_profiler.h
               src/video_core/renderer_vulkan/vk_hidden_scenery.cpp
               src/video_core/renderer_vulkan/vk_hidden_scenery.h
               src/video_core/renderer_vulkan/vk_graphics_pipeline.cpp
               src/video_core/renderer_vulkan/vk_graphics_pipeline.h
               src/video_core/renderer_vulkan/vk_instance.cpp
               src/video_core/renderer_vulkan/vk_instance.h
               src/video_core/renderer_vulkan/vk_residency.cpp
               src/video_core/renderer_vulkan/vk_residency.h
               src/video_core/renderer_vulkan/vk_master_semaphore.cpp
               src/video_core/renderer_vulkan/vk_master_semaphore.h
               src/video_core/renderer_vulkan/vk_pipeline_prepare.cpp
               src/video_core/renderer_vulkan/vk_pipeline_async.cpp
               src/video_core/renderer_vulkan/vk_pipeline_cache.cpp
               src/video_core/renderer_vulkan/vk_shader_record.cpp
               src/video_core/renderer_vulkan/vk_shader_prebuild.cpp
               src/video_core/startup_compile.cpp
               src/video_core/startup_compile.h
               src/video_core/renderer_vulkan/vk_shader_record.h
               src/video_core/renderer_vulkan/vk_pipeline_cache.h
               src/video_core/renderer_vulkan/vk_pipeline_common.cpp
               src/video_core/renderer_vulkan/vk_pipeline_common.h
               src/video_core/renderer_vulkan/vk_pipeline_serialization.cpp
               src/video_core/renderer_vulkan/vk_pipeline_serialization.h
               src/video_core/renderer_vulkan/vk_platform.cpp
               src/video_core/renderer_vulkan/vk_platform.h
               src/video_core/renderer_vulkan/vk_presenter.cpp
               src/video_core/renderer_vulkan/vk_flat_lamp.cpp
               src/video_core/renderer_vulkan/vk_flat_lamp.h
               src/video_core/renderer_vulkan/vk_presenter.h
               src/video_core/native_stereo/native_stereo.cpp
               src/video_core/renderer_vulkan/vk_rasterizer.cpp
               src/video_core/renderer_vulkan/vk_rasterizer.h
               src/video_core/renderer_vulkan/vk_resource_pool.cpp
               src/video_core/renderer_vulkan/vk_resource_pool.h
               src/video_core/renderer_vulkan/vk_recorder.cpp
               src/video_core/renderer_vulkan/vr_render_core_placement.cpp
               src/video_core/renderer_vulkan/vk_foveation_probe.cpp
               src/video_core/renderer_vulkan/vk_foveation_probe.h
               src/video_core/renderer_vulkan/vr_foveation_check.h
               src/video_core/renderer_vulkan/vk_scheduler.cpp
               src/video_core/renderer_vulkan/vk_scheduler.h
               src/video_core/renderer_vulkan/vk_pass_breaks.h
               src/video_core/renderer_vulkan/vk_layer_draws.h
               src/video_core/renderer_vulkan/vk_pass_merge.h
               src/video_core/renderer_vulkan/vk_dispatch_eye_overlap.h
               src/video_core/renderer_vulkan/vr_perf.cpp
               src/video_core/renderer_vulkan/vr_perf.h
               src/video_core/renderer_vulkan/vr_perf_logic.h
               src/video_core/renderer_vulkan/vr_perf_probe.h
               src/video_core/renderer_vulkan/vk_submit_lock_trace.cpp
               src/video_core/renderer_vulkan/vk_submit_lock_trace.h
               src/video_core/renderer_vulkan/vk_shader_hle.cpp
               src/video_core/renderer_vulkan/vk_shader_hle.h
               src/video_core/renderer_vulkan/vk_shader_util.cpp
               src/video_core/renderer_vulkan/vk_shader_util.h
               src/video_core/renderer_vulkan/vk_swapchain.cpp
               src/video_core/renderer_vulkan/vk_swapchain.h
               src/video_core/renderer_vulkan/vr_mirror_handoff.h
               src/video_core/renderer_vulkan/vr_inframe.cpp
               src/video_core/renderer_vulkan/vr_inframe.h
               src/video_core/renderer_vulkan/vr_watch_probe.h
               src/video_core/renderer_vulkan/vr_eye_scale.h
               src/video_core/renderer_vulkan/vr_eye_cant.cpp
               src/video_core/renderer_vulkan/vr_eye_cant.h
               src/video_core/renderer_vulkan/vr_kos_iris.cpp
               src/video_core/renderer_vulkan/vr_kos_iris.h
               src/video_core/renderer_vulkan/vr_kos_iris_data.h
               src/video_core/renderer_vulkan/vr_eye_upscale.cpp
               src/video_core/renderer_vulkan/vr_eye_upscale.h
               src/video_core/renderer_vulkan/vr_riposte_meter.cpp
               src/video_core/renderer_vulkan/vr_riposte_meter.h
               src/video_core/renderer_vulkan/vr_smaa.cpp
               src/video_core/renderer_vulkan/vr_smaa.h
               src/video_core/renderer_vulkan/vr_smaa_trim.h
               src/video_core/renderer_vulkan/vr_fsr4_runtime.cpp
               src/video_core/renderer_vulkan/vr_fsr4_runtime.h
               src/video_core/renderer_vulkan/vr_fsr4_session.h
               src/video_core/renderer_vulkan/vr_fsr4_bridge.h
               src/video_core/renderer_vulkan/vr_temporal_pair.h
               src/video_core/renderer_vulkan/vr_temporal_runtime.h
               src/video_core/renderer_vulkan/vr_temporal_runtime.cpp
               src/video_core/renderer_vulkan/vr_temporal_images.h
               src/video_core/renderer_vulkan/vr_dibr_upscale.cpp
               src/video_core/renderer_vulkan/vr_dibr_upscale.h
               src/video_core/renderer_vulkan/vr_temporal_images.cpp
               src/video_core/renderer_vulkan/vr_temporal_scene.h
               src/video_core/renderer_vulkan/vr_temporal_scene.cpp
               src/video_core/renderer_vulkan/vr_temporal_capture.h
               src/video_core/renderer_vulkan/vr_upscaler_fast.h
               src/video_core/renderer_vulkan/vr_fsr4_interleave.h
               src/video_core/renderer_vulkan/vr_dlss_direct.h
               src/video_core/renderer_vulkan/vk_rasterizer_temporal.cpp
               src/video_core/renderer_vulkan/vr_camera_motion.h
    src/video_core/renderer_vulkan/vr_camera_motion.cpp
    src/video_core/renderer_vulkan/vr_depth_rescale.h
    src/video_core/renderer_vulkan/vr_depth_rescale.cpp
    src/video_core/renderer_vulkan/vr_body_maps.h
    src/core/vr/lamp_glow.h
    src/video_core/renderer_vulkan/vr_body_maps.cpp
    src/video_core/renderer_vulkan/vr_depth_pyramid.h
    src/video_core/renderer_vulkan/vr_depth_pyramid.cpp
    src/video_core/renderer_vulkan/vr_held_bounds.h
    src/video_core/renderer_vulkan/vr_native_turn.h
    src/video_core/renderer_vulkan/vr_native_turn_math.h
    src/video_core/renderer_vulkan/vr_native_turn.cpp
    src/video_core/renderer_vulkan/vr_shadow_edges.h
    src/video_core/renderer_vulkan/vr_shadow_edges.cpp
    src/video_core/renderer_vulkan/vr_fog_grid.h
    src/video_core/renderer_vulkan/vr_fog_grid.cpp
    src/video_core/renderer_vulkan/vr_shadow_hold.h
    src/video_core/renderer_vulkan/vr_shadow_hold.cpp
    src/video_core/renderer_vulkan/vr_motion_camera.h
    src/video_core/renderer_vulkan/vr_object_motion.h
    src/video_core/renderer_vulkan/vr_object_motion.cpp
    src/video_core/renderer_vulkan/vr_object_motion_state.h
    src/video_core/renderer_vulkan/vr_motion_history.h
    src/video_core/renderer_vulkan/vr_dlss_runtime.cpp
               src/video_core/renderer_vulkan/vr_dlss_runtime.h
               src/video_core/renderer_vulkan/vr_nvidia_profile.cpp
               src/video_core/renderer_vulkan/vr_nvidia_profile.h
               src/video_core/renderer_vulkan/vr_overlay_guard.cpp
               src/video_core/renderer_vulkan/vr_overlay_guard.h
               src/video_core/renderer_vulkan/vr_dlss_session.h
               src/video_core/renderer_vulkan/vr_dlss_bridge.h
               src/video_core/renderer_vulkan/vr_dlss_preset.h
               src/video_core/renderer_vulkan/vr_dlss_focus.h
               src/video_core/renderer_vulkan/vr_dlss_focus_pass.cpp
               src/video_core/renderer_vulkan/vr_dlss_focus_pass.h
               src/video_core/renderer_vulkan/vr_eye_axes.h
               src/video_core/renderer_vulkan/vr_render_taa.cpp
               src/video_core/renderer_vulkan/vr_render_taa.h
               src/video_core/renderer_vulkan/smaa/AreaTex.h
               src/video_core/renderer_vulkan/smaa/SearchTex.h
               src/video_core/renderer_vulkan/vr_stereo_queue.h
               src/video_core/renderer_vulkan/vr_device_lost.h
               src/video_core/renderer_vulkan/vr_xr_layers_policy.h
               src/video_core/renderer_vulkan/vr_xr_queue.h
               src/video_core/renderer_vulkan/vr_xr_queue_policy.h
               src/video_core/renderer_vulkan/vr_xr_size.h
               src/video_core/renderer_vulkan/vr_stereo_warp.cpp
               src/video_core/renderer_vulkan/vr_stereo_warp.h
               src/video_core/renderer_vulkan/vr_stereo_warp_math.h
               src/video_core/renderer_vulkan/vr_ui_compose.cpp
               src/video_core/renderer_vulkan/vr_ui_compose.h
               src/video_core/renderer_vulkan/vr_ui_geometry.h
               src/video_core/renderer_vulkan/vr_ui_layer.cpp
               src/video_core/renderer_vulkan/vr_ui_layer.h
               src/video_core/renderer_vulkan/vk_rasterizer_vr.cpp
               src/video_core/renderer_vulkan/vk_rasterizer_moon.cpp
               src/video_core/renderer_vulkan/vk_rasterizer_air.cpp
               src/video_core/renderer_vulkan/vk_rasterizer_gore.cpp
               src/video_core/renderer_vulkan/vr_gore_light.h
               src/video_core/renderer_vulkan/vr_gore_scene.cpp
               src/video_core/renderer_vulkan/vr_gore_scene.h
               src/video_core/renderer_vulkan/vr_item_projection.h
               src/video_core/renderer_vulkan/vk_rasterizer_fog_grid.cpp
               src/video_core/renderer_vulkan/vk_rasterizer_vr_draws.cpp
               src/video_core/renderer_vulkan/vk_rasterizer_vr_aa.cpp
               src/video_core/renderer_vulkan/vk_presenter_vr.cpp
               src/video_core/renderer_vulkan/host_passes/fsr_pass.cpp
               src/video_core/renderer_vulkan/host_passes/fsr_pass.h
               src/video_core/renderer_vulkan/host_passes/pp_pass.cpp
               src/video_core/renderer_vulkan/host_passes/pp_pass.h
               src/video_core/texture_cache/blit_helper.cpp
               src/video_core/texture_cache/blit_helper.h
               src/video_core/texture_cache/host_compatibility.cpp
               src/video_core/texture_cache/host_compatibility.h
               src/video_core/texture_cache/image.cpp
               src/video_core/texture_cache/image.h
               src/video_core/texture_cache/image_info.cpp
               src/video_core/texture_cache/image_info.h
               src/video_core/texture_cache/image_view.cpp
               src/video_core/texture_cache/image_view.h
               src/video_core/texture_cache/sampler.cpp
               src/video_core/texture_cache/sampler.h
               src/video_core/texture_cache/bump_height.cpp
               src/video_core/texture_cache/bump_height.h
               src/video_core/texture_cache/bump_height_derive.cpp
               src/video_core/texture_cache/bump_height_derive.h
               src/video_core/texture_cache/sky_detail.cpp
               src/video_core/texture_cache/sky_detail.h
               src/video_core/texture_cache/texture_cache.cpp
               src/video_core/texture_cache/texture_cache.h
               src/video_core/texture_cache/tile_manager.cpp
               src/video_core/texture_cache/tile_manager.h
               src/video_core/texture_cache/types.h
               src/video_core/cache_storage.cpp
               src/video_core/cache_storage.h
               src/video_core/cache_pack.cpp
               src/video_core/cache_pack.h
               src/video_core/pipeline_cache_policy.h
               src/video_core/page_manager.cpp
               src/video_core/shader_archive.cpp
               src/video_core/shader_archive.h
               src/video_core/fast_render.cpp
               src/video_core/fast_render.h
               src/video_core/page_manager.h
               src/video_core/multi_level_page_table.h
               src/video_core/renderdoc.cpp
               src/video_core/renderdoc.h
)

set(IMGUI src/imgui/imgui_config.h
          src/imgui/imgui_layer.h
          src/imgui/imgui_std.h
          src/imgui/imgui_texture.h
          src/imgui/imgui_translations.cpp
          src/imgui/imgui_translations.h
          src/imgui/friends_layer.cpp
          src/imgui/friends_layer.h
          src/imgui/invitation_prompt_layer.cpp
          src/imgui/invitation_prompt_layer.h
          src/imgui/shadnet_notifications_layer.cpp
          src/imgui/shadnet_notifications_layer.h
          src/imgui/notifications_layer.cpp
          src/imgui/notifications_layer.h
          src/imgui/renderer/imgui_core.cpp
          src/imgui/renderer/imgui_core.h
          src/imgui/renderer/imgui_impl_sdl3.cpp
          src/imgui/renderer/imgui_impl_sdl3.h
          src/imgui/renderer/imgui_impl_vulkan.cpp
          src/imgui/renderer/imgui_impl_vulkan.h
          src/imgui/renderer/font_data.cpp
          src/imgui/renderer/font_data.h
          src/imgui/renderer/font_stack.cpp
          src/imgui/renderer/font_stack.h
          src/imgui/renderer/texture_manager.cpp
          src/imgui/renderer/texture_manager.h
          src/imgui/big_picture/big_picture.cpp
          src/imgui/big_picture/big_picture.h
          src/imgui/big_picture/settings_dialog_imgui.cpp
          src/imgui/big_picture/settings_dialog_imgui.h
          src/imgui/big_picture/settings_dialog_layer.cpp
          src/imgui/big_picture/settings_dialog_layer.h
          src/imgui/big_picture/imgui_impl_sdl3_big_picture.cpp
          src/imgui/big_picture/imgui_impl_sdl3_big_picture.h
          src/imgui/big_picture/imgui_impl_sdlrenderer3.cpp
          src/imgui/big_picture/imgui_impl_sdlrenderer3.h
)

set(INPUT src/input/controller.cpp
          src/input/controller.h
          src/input/pad_layers.h
          src/input/controller_state.cpp
          src/input/input_handler.cpp
          src/input/input_handler.h
          src/input/input_mouse.cpp
          src/input/input_mouse.h
)

set(EMULATOR src/emulator.cpp
             src/emulator.h
             src/sdl_window.h
             src/sdl_window.cpp
)

# shadNet protobuf generation
set(SHADNET_PROTO_OUT "${CMAKE_CURRENT_BINARY_DIR}/shadnet_proto_gen")
file(MAKE_DIRECTORY "${SHADNET_PROTO_OUT}")
add_custom_command(
    OUTPUT
        "${SHADNET_PROTO_OUT}/shadnet.pb.cc"
        "${SHADNET_PROTO_OUT}/shadnet.pb.h"
    COMMAND protobuf::protoc
        "--proto_path=${CMAKE_CURRENT_SOURCE_DIR}/src/shadnet"
        "--cpp_out=${SHADNET_PROTO_OUT}"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/shadnet/shadnet.proto"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/shadnet/shadnet.proto"
    COMMENT "Generating shadnet protobuf sources"
    VERBATIM
)

set(SHADNET src/shadnet/client.cpp
            src/shadnet/client.h
            src/shadnet/server_probe.cpp
            src/shadnet/server_probe.h
            "${SHADNET_PROTO_OUT}/shadnet.pb.cc"
)
if (APPLE)
    list(APPEND EMULATOR src/sdl_window_apple.mm)
endif()

# Invalidate the disposable red-zone analysis cache even for uncommitted patcher edits.
# Limit this definition to its translation unit so it does not rebuild the entire emulator.
set(red_zone_cache_sources
    src/core/cpu_patches.cpp src/core/cpu_patches.h src/core/red_zone_cache.h
    src/common/decoder.cpp src/common/decoder.h src/core/tls.h src/common/types.h)
set(red_zone_cache_fingerprint "")
foreach(source IN LISTS red_zone_cache_sources)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${source}")
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${source}" source_hash)
    string(APPEND red_zone_cache_fingerprint "${source_hash}")
endforeach()
string(SHA256 red_zone_cache_fingerprint "${red_zone_cache_fingerprint}")
set_property(SOURCE src/core/cpu_patches.cpp APPEND PROPERTY COMPILE_DEFINITIONS
    "RED_ZONE_CACHE_BUILD_ID=\"${red_zone_cache_fingerprint}\"")

# Resources are shared by the emulator and asset regression tests.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CMakeRC.cmake")
cmrc_add_resource_library(embedded-resources
        ALIAS res::embedded
        NAMESPACE res
        src/resources/big_picture/controller.png
        src/resources/big_picture/experimental.png
        src/resources/big_picture/folder.png
        src/resources/big_picture/graphics.png
        src/resources/big_picture/log.png
        src/resources/big_picture/profiles.png
        src/resources/big_picture/settings.png
        src/resources/big_picture/trophy.png
        src/resources/bronze.png
        src/resources/gold.png
        src/resources/platinum.png
        src/resources/shadps4.png
        src/resources/silver.png
        src/resources/trophy.wav
        src/resources/vr/beast_chain_clink.pcm
        src/resources/vr/gun_reload.pcm
        src/resources/vr/gun_empty.pcm
        src/resources/vr/tool_empty.pcm
        src/resources/vr/cold_one_sips.pcm
        src/resources/vr/beast_roar.brb
        src/resources/vr/call_beyond.brb
        src/resources/vr/executioner_glove.brb
        src/resources/vr/augur_creature.brb
        src/resources/vr/music_box_regal.dds
        src/resources/vr/silencing_blank.dds
        src/resources/vr/chikage_scabbard.dds
        src/resources/vr/poison_knife.dds
        src/resources/vr/shaman_blade.dds
        src/resources/vr/sangiran17.bin
        src/resources/vr/messenger_skull.bin
        src/resources/vr/cold_one_label_l.bin
        src/resources/vr/cold_one_label_r.bin
        src/resources/vr/watch_color.bc7
        src/resources/vr/watch_surface.bc7
        src/resources/vr/watch_models.bin
        src/resources/vr/watch_audio.pcm
        src/resources/vr/beast_breath.pcm
        src/resources/vr/watch_sleeves.bin
        src/resources/vr/messenger_chunks.bin)

if(NOT ENABLE_TESTS)

option(FRIENDS_SERVICE_TEST_DRIVER "Build the loopback Friends integration test entry point" OFF)
option(BBVR_UDP_RELAY "Include the optional co-op UDP relay client" ${WIN32})
set(BBVR_RELAY_PROFILE "" CACHE FILEPATH "Public 42-byte relay.public to pin in the game")
set(BBVR_RELAY_HOST "" CACHE STRING "Host name the game looks the pinned relay's address up by")
if(FRIENDS_SERVICE_TEST_DRIVER)
    set(SHADPS4_ENTRY_POINT tests/network/friends_service_main.cpp)
else()
    set(SHADPS4_ENTRY_POINT src/main.cpp)
endif()

add_executable(shadps4
    ${AUDIO_CORE}
    ${IMGUI}
    ${INPUT}
    ${COMMON}
    ${CORE}
    ${SHADER_RECOMPILER}
    ${VIDEO_CORE}
    ${EMULATOR}
    ${SHADNET}
    ${SHADPS4_ENTRY_POINT}
    src/emulator.cpp
    src/emulator.h
    src/sdl_window.h
    src/sdl_window.cpp
)

if(FRIENDS_SERVICE_TEST_DRIVER)
    target_compile_definitions(shadps4 PRIVATE BBVR_LOCAL_RELAY_TEST=1)
endif()
if(BBVR_UDP_RELAY)
    target_compile_definitions(shadps4 PRIVATE BBVR_UDP_RELAY=1)
    # No relay is set by default: BBVR_RELAY_PROFILE and BBVR_RELAY_HOST take a builder's own.
    if(BBVR_RELAY_PROFILE)
        file(READ "${BBVR_RELAY_PROFILE}" relay_profile LIMIT 43 HEX)
        string(LENGTH "${relay_profile}" profile_length)
        if(NOT profile_length EQUAL 84 OR NOT relay_profile MATCHES "^42424131")
            message(FATAL_ERROR "Expected the public BBA1 relay profile")
        endif()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BBVR_RELAY_PROFILE}")
        target_compile_definitions(shadps4 PRIVATE BBVR_RELAY_PIN="${relay_profile}")
        # The profile's address stays as the fallback. The pinned key is the trust anchor.
        if(BBVR_RELAY_HOST)
            if(NOT BBVR_RELAY_HOST MATCHES "^[A-Za-z0-9.-]+$")
                message(FATAL_ERROR "BBVR_RELAY_HOST must be a plain host name")
            endif()
            target_compile_definitions(shadps4 PRIVATE BBVR_RELAY_HOST="${BBVR_RELAY_HOST}")
        endif()
    endif()
endif()

# ThinLTO for the emulator target only, not its dependencies.
option(BBVR_THINLTO "Emulator ThinLTO" OFF)
if(BBVR_THINLTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT bbvr_ipo_ok OUTPUT bbvr_ipo_error LANGUAGES CXX)
    if(NOT bbvr_ipo_ok)
        message(FATAL_ERROR "ThinLTO unavailable: ${bbvr_ipo_error}")
    endif()
    set_property(TARGET shadps4 PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()

# PGO applies only to the emulator target; dependency libraries stay unchanged.
set(BBVR_PGO "OFF" CACHE STRING "PGO: OFF, GENERATE, USE")
set_property(CACHE BBVR_PGO PROPERTY STRINGS OFF GENERATE USE)
set(BBVR_PGO_PROFILE "" CACHE FILEPATH "Indexed LLVM profile for PGO")
set(BBVR_PGO_SCOPE "VIDEO" CACHE STRING "PGO USE: VIDEO (renderer only, the default since 2026-11-05) or ALL sources")
set_property(CACHE BBVR_PGO_SCOPE PROPERTY STRINGS ALL VIDEO)
if(NOT BBVR_PGO STREQUAL "OFF")
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT (MSVC OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
        message(FATAL_ERROR "PGO requires clang-cl on Windows or Clang on Linux")
    endif()
    if(BBVR_PGO STREQUAL "GENERATE")
        target_compile_options(shadps4 PRIVATE -fprofile-generate -fprofile-update=atomic)
        target_compile_definitions(shadps4 PRIVATE BBVR_PGO_GENERATE=1)
        if(MSVC)
            execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /clang:-print-resource-dir
                OUTPUT_VARIABLE bbvr_clang_resource OUTPUT_STRIP_TRAILING_WHITESPACE
                COMMAND_ERROR_IS_FATAL ANY)
            target_link_directories(shadps4 PRIVATE "${bbvr_clang_resource}/lib/windows")
            target_link_options(shadps4 PRIVATE /NODEFAULTLIB:libcmt.lib)
        else()
            target_link_options(shadps4 PRIVATE -fprofile-generate)
        endif()
    elseif(BBVR_PGO STREQUAL "USE")
        if(NOT EXISTS "${BBVR_PGO_PROFILE}")
            message(FATAL_ERROR "Missing indexed PGO profile")
        endif()
        # The filename stays fixed when retraining. Include its contents in every
        # compile command so Ninja cannot link objects from two profile summaries.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BBVR_PGO_PROFILE}")
        file(SHA256 "${BBVR_PGO_PROFILE}" BBVR_PGO_SHA256)
        target_compile_definitions(shadps4 PRIVATE "BBVR_PGO_SHA256=\"${BBVR_PGO_SHA256}\"")
        # Code the training seldom ran is built as without PGO: no size optimization of it (pgso),
        # no cold function attribute (a cold count of 0: only what never ran could be cold, and
        # merge_pgo.py leaves that out of the profile), its calls inlined at the normal /O2
        # threshold, not the cold one (45), and its callees brought over from other files as
        # everyone's (by default ThinLTO imports nothing for a cold call). The same options again
        # at link time, where ThinLTO's backend optimizes and generates the code.
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # The LLVM link options below require LLD.
            target_link_options(shadps4 PRIVATE -fuse-ld=lld)
        endif()
        set(scratch_pgo_neutral -pgso=false -pgo-cold-func-opt=default
            -inline-cold-callsite-threshold=225 -inlinecold-threshold=225
            -profile-summary-cold-count=0 -import-cold-multiplier=1)
        # A target's options are de-duplicated (SHELL: keeps each -mllvm pair); a source file's
        # are not, and take no SHELL: (it reached clang-cl as a file name): plain pairs there.
        set(scratch_pgo_options "-fprofile-use=${BBVR_PGO_PROFILE}")
        set(scratch_pgo_source_options "-fprofile-use=${BBVR_PGO_PROFILE}")
        foreach(option ${scratch_pgo_neutral})
            list(APPEND scratch_pgo_options "SHELL:-mllvm ${option}")
            list(APPEND scratch_pgo_source_options -mllvm ${option})
            if(NOT option MATCHES "^-pgo-cold-func-opt") # a compile-time option only
                if(MSVC)
                    target_link_options(shadps4 PRIVATE "/mllvm:${option}")
                else()
                    target_link_options(shadps4 PRIVATE "LINKER:-mllvm,${option}")
                endif()
            endif()
        endforeach()
        if(BBVR_PGO_SCOPE STREQUAL "VIDEO")
            # The renderer's threads alone (stage B, the recorder, the presenter): the video core
            # and the guest-memory copies they call. Everything else builds as without PGO.
            set(scratch_pgo_sources ${VIDEO_CORE} src/core/memory.cpp src/core/address_space.cpp)
            list(FILTER scratch_pgo_sources INCLUDE REGEX "\\.cpp$")
            # AMD's FSR 4 bridge (not runnable on the training machine): built as without PGO.
            list(FILTER scratch_pgo_sources EXCLUDE REGEX "vr_fsr4")
            set_property(SOURCE ${scratch_pgo_sources} APPEND PROPERTY COMPILE_OPTIONS
                         ${scratch_pgo_source_options})
        else()
            target_compile_options(shadps4 PRIVATE ${scratch_pgo_options})
        endif()
    else()
        message(FATAL_ERROR "Unknown PGO mode")
    endif()
endif()

create_target_directory_groups(shadps4)

target_link_libraries(shadps4 PRIVATE spdlog::spdlog)
target_link_libraries(shadps4 PRIVATE magic_enum::magic_enum fmt::fmt toml11::toml11 tsl::robin_map xbyak::xbyak Tracy::TracyClient RenderDoc::API FFmpeg::ffmpeg Dear_ImGui ImGuiFileDialog gcn half::half ZLIB::ZLIB PNG::PNG minimp3)
target_link_libraries(shadps4 PRIVATE Boost::headers GPUOpen::VulkanMemoryAllocator LibAtrac9 sirit Vulkan::Headers xxHash::xxhash Zydis::Zydis glslang::glslang SDL3::SDL3 pugixml::pugixml)
target_link_libraries(shadps4 PRIVATE stb::headers lfreist-hwinfo::hwinfo nlohmann_json::nlohmann_json miniz::miniz fdk-aac CLI11::CLI11 OpenAL::OpenAL Cpp_Httplib miniupnpc::miniupnpc)
target_link_libraries(shadps4 PRIVATE Freetype::Freetype)
target_link_libraries(shadps4 PRIVATE libprotobuf)
target_link_libraries(shadps4 PRIVATE ZArchive::zarchive)
target_include_directories(shadps4 PRIVATE "${SHADNET_PROTO_OUT}")

if (ENABLE_OPENXR)
    target_compile_definitions(shadps4 PRIVATE ENABLE_OPENXR XR_USE_GRAPHICS_API_VULKAN)
    target_link_libraries(shadps4 PRIVATE OpenXR::openxr_loader)
endif()

if (${CMAKE_SYSTEM_NAME} STREQUAL "FreeBSD")
    target_link_libraries(shadps4 PRIVATE "/usr/lib/libusb.so")
    target_link_libraries(shadps4 PRIVATE "/usr/local/lib/libuuid.so")
else()
    target_link_libraries(shadps4 PRIVATE libusb::usb)
endif()

target_compile_definitions(shadps4 PRIVATE IMGUI_USER_CONFIG="imgui/imgui_config.h")
target_compile_definitions(Dear_ImGui PRIVATE IMGUI_USER_CONFIG="${PROJECT_SOURCE_DIR}/src/imgui/imgui_config.h")

if (ENABLE_DISCORD_RPC)
    target_compile_definitions(shadps4 PRIVATE ENABLE_DISCORD_RPC)
endif()

if (BBVR_RENDER_STUDY)
    if (BBVR_NO_LOGS)
        message(FATAL_ERROR "BBVR_RENDER_STUDY needs -DBBVR_NO_LOGS=OFF")
    endif()
    target_compile_definitions(shadps4 PRIVATE BBVR_RENDER_STUDY=1)
endif()

if (BBVR_MEMORY_WRITE_TRACE)
    set_property(SOURCE
        src/core/memory.cpp
        src/core/libraries/kernel/file_system.cpp
        src/video_core/buffer_cache/buffer_cache.cpp
        src/video_core/renderer_vulkan/vk_rasterizer.cpp
        src/video_core/renderer_vulkan/vk_rasterizer_temporal.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS BBVR_MEMORY_WRITE_TRACE=1)
endif()

if (BBVR_NO_LOGS)
    target_compile_definitions(shadps4 PRIVATE BBVR_NO_LOGS)
endif()

if (${CMAKE_SYSTEM_NAME} STREQUAL "Linux")
    # Optional due to https://github.com/shadps4-emu/shadPS4/issues/1704
    if (ENABLE_USERFAULTFD)
        target_compile_definitions(shadps4 PRIVATE ENABLE_USERFAULTFD)
    endif()

    target_link_libraries(shadps4 PRIVATE uuid)
endif()

if (APPLE)
    if (NOT ENABLE_SYSTEM_VULKAN)
        # Bundle Vulkan loader and KosmicKrisp driver with the emulator.
        set_property(TARGET shadps4 APPEND PROPERTY BUILD_RPATH "@executable_path")

        set(LOADER_DEST "${CMAKE_CURRENT_BINARY_DIR}/libvulkan.dylib")
        set(DRIVER_DEST "${CMAKE_CURRENT_BINARY_DIR}/libvulkan_kosmickrisp.dylib")
        set(ICD_DEST "${CMAKE_CURRENT_BINARY_DIR}/kosmickrisp_mesa_icd.json")

        add_custom_command(
            OUTPUT ${LOADER_DEST}
            DEPENDS ${VULKAN_LOADER_PATH} vulkan
            COMMAND ${CMAKE_COMMAND} -E copy ${VULKAN_LOADER_PATH} ${LOADER_DEST})
        add_custom_command(
            OUTPUT ${DRIVER_DEST}
            DEPENDS ${VULKAN_DRIVER_PATH} kosmickrisp
            COMMAND ${CMAKE_COMMAND} -E copy ${VULKAN_DRIVER_PATH} ${DRIVER_DEST})
        add_custom_command(
            OUTPUT ${ICD_DEST}
            DEPENDS ${VULKAN_ICD_PATH} kosmickrisp
            COMMAND ${CMAKE_COMMAND} -E copy ${VULKAN_ICD_PATH} ${ICD_DEST})

        add_custom_target(CopyVulkanDriver DEPENDS ${LOADER_DEST} ${DRIVER_DEST} ${ICD_DEST})
        add_dependencies(shadps4 CopyVulkanDriver)
    endif()

    if (ARCHITECTURE STREQUAL "x86_64")
        # Reserve system-managed memory space.
        target_link_options(shadps4 PRIVATE -Wl,-ld_classic,-no_pie,-no_fixup_chains,-no_huge,-pagezero_size,0x4000,-segaddr,TCB_SPACE,0x4000,-segaddr,SYSTEM_MANAGED,0x400000,-segaddr,SYSTEM_RESERVED,0x7FFFFC000,-segaddr,USER_AREA,0x7000000000,-image_base,0x700000000000)
    endif()

    # Replacement for std::chrono::time_zone
    target_link_libraries(shadps4 PRIVATE date::date-tz epoll-shim)

    # Create and embed Info.plist
    set(INFO_PLIST_PATH ${CMAKE_CURRENT_BINARY_DIR}/src/dist/Info.plist)
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/src/dist/MacOSBundleInfo.plist.in ${INFO_PLIST_PATH})
    target_link_options(shadps4 PRIVATE LINKER:-sectcreate,__TEXT,__info_plist,${INFO_PLIST_PATH})
elseif (${CMAKE_SYSTEM_NAME} STREQUAL "FreeBSD")
    target_link_libraries(shadps4 PRIVATE date::date-tz epoll-shim)
endif()

if (WIN32)
    target_link_libraries(shadps4 PRIVATE mincore wepoll wbemuuid)

    if (MSVC)
        # MSVC likes putting opinions on what people can use, disable:
        add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE _SCL_SECURE_NO_WARNINGS)
    endif()

    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)

    if (MSVC)
        # Needed for conflicts with time.h of windows.h
        add_compile_definitions(_TIMESPEC_DEFINED)
    endif()

    # Target Windows 10 RS5
    add_compile_definitions(NTDDI_VERSION=0x0A000006 _WIN32_WINNT=0x0A00 WINVER=0x0A00)

    if (MSVC)
        target_link_libraries(shadps4 PRIVATE clang_rt.builtins-x86_64.lib)
    endif()

    # Disable ASLR so we can reserve the user area
    if (MSVC)
        target_link_options(shadps4 PRIVATE /DYNAMICBASE:NO)
    else()
        target_link_options(shadps4 PRIVATE -Wl,--disable-dynamicbase)
    endif()

    # Increase stack commit area (Needed, otherwise there are crashes)
    if (MSVC)
        target_link_options(shadps4 PRIVATE /STACK:0x200000,0x200000)
    else()
        target_link_options(shadps4 PRIVATE -Wl,--stack,2097152)
    endif()

    # Change base image address
    if (MSVC)
        target_link_options(shadps4 PRIVATE /BASE:0x700000000000)
        # shadps4.map beside the executable: a crash.txt offset (common/crash_record.h) names its
        # function. The fixed base above keeps offsets stable.
        target_link_options(shadps4 PRIVATE /MAP)
    else()
        target_link_options(shadps4 PRIVATE -Wl,--image-base=0x700000000000)
    endif()
endif()

if (WIN32)
    target_sources(shadps4 PRIVATE src/dist/shadps4.rc)
endif()

if (NOT MSVC)
    target_compile_options(shadps4 PRIVATE -Wno-invalid-offsetof)
endif()

add_compile_definitions(BOOST_ASIO_STANDALONE)

target_include_directories(shadps4 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# Shaders sources
set(HOST_SHADERS_INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/src/video_core/host_shaders)

add_subdirectory(${HOST_SHADERS_INCLUDE})
add_dependencies(shadps4 host_shaders)
target_include_directories(shadps4 PRIVATE ${HOST_SHADERS_INCLUDE})

target_link_libraries(shadps4 PRIVATE res::embedded)

# ImGui resources
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/src/imgui/renderer)
add_dependencies(shadps4 ImGui_Resources)
target_include_directories(shadps4 PRIVATE ${IMGUI_RESOURCES_INCLUDE})


# Discord RPC
if (ENABLE_DISCORD_RPC)
    target_link_libraries(shadps4 PRIVATE discord-rpc)
endif()

# Install rules
install(TARGETS shadps4 BUNDLE DESTINATION .)

elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
else()
    message(FATAL_ERROR "ENABLE_TESTS needs the tests folder, which this source tree does not include")
endif()
