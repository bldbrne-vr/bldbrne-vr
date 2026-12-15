# SPDX-FileCopyrightText: 2026 BB-VR contributors
# SPDX-License-Identifier: GPL-2.0-or-later
# Toolchain file: builds with this system's Clang for older ones, on the headers and libraries
# scripts/linux_sysroot.py unpacks (glibc 2.35: Ubuntu 22.04, Debian 12 and later). The C++ library
# is linked in, as theirs is too old.
#   cmake -DCMAKE_TOOLCHAIN_FILE=cmake/LinuxPortable.cmake -DBBVR_LINUX_SYSROOT=<folder> ...
set(BBVR_LINUX_SYSROOT "$ENV{BBVR_LINUX_SYSROOT}" CACHE PATH "Folder made by scripts/linux_sysroot.py")
if(NOT EXISTS "${BBVR_LINUX_SYSROOT}/packages.txt")
    message(FATAL_ERROR "Set BBVR_LINUX_SYSROOT to a folder made by scripts/linux_sysroot.py")
endif()
set(ENV{BBVR_LINUX_SYSROOT} "${BBVR_LINUX_SYSROOT}") # for CMake's own test builds
set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_SYSROOT "${BBVR_LINUX_SYSROOT}")
file(GLOB bbvr_gcc LIST_DIRECTORIES true "${BBVR_LINUX_SYSROOT}/usr/lib/gcc/x86_64-linux-gnu/*")
list(GET bbvr_gcc -1 bbvr_gcc)
# (The map: no name of this computer's folders in the programs, as the main CMakeLists for its own.)
foreach(language C CXX)
    string(APPEND CMAKE_${language}_FLAGS_INIT
        " --gcc-install-dir=${bbvr_gcc} -ffile-prefix-map=${BBVR_LINUX_SYSROOT}=")
endforeach()
# Kept to itself (--exclude-libs): a program here also loads graphics drivers and VR runtimes, which
# bring the system's C++ library. Parts of one answering for the other crashed the launcher as it met
# the headset (std::ostream found the other one's locale numbers).
foreach(kind EXE SHARED MODULE)
    string(APPEND CMAKE_${kind}_LINKER_FLAGS_INIT
        " -fuse-ld=lld -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL")
endforeach()
set(CMAKE_FIND_ROOT_PATH "${BBVR_LINUX_SYSROOT}")
set(CMAKE_LIBRARY_ARCHITECTURE x86_64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER) # the build's programs are this system's
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${BBVR_LINUX_SYSROOT}")
set(ENV{PKG_CONFIG_LIBDIR} "${BBVR_LINUX_SYSROOT}/usr/lib/x86_64-linux-gnu/pkgconfig:${BBVR_LINUX_SYSROOT}/usr/share/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")
