# CMake toolchain file for FreeBSD x86_64 cross-compilation from Linux.
#
# Requires a FreeBSD sysroot. The Dockerfile.freebsd extracts one from
# a FreeBSD base.txz distribution archive.
#
# Usage:
#   cmake -B build-freebsd -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-freebsd-amd64.cmake
#   cmake --build build-freebsd
#
# This is compile-only (no QEMU runtime — FreeBSD user-mode emulation
# is not widely available). Validates kqueue backend compiles correctly.

set(CMAKE_SYSTEM_NAME FreeBSD)
set(CMAKE_SYSTEM_PROCESSOR amd64)

# Clang can cross-compile to FreeBSD with --target and --sysroot.
# Override these if your sysroot is in a different location.
set(FREEBSD_SYSROOT "/opt/freebsd-sysroot" CACHE PATH "Path to FreeBSD sysroot")

set(CMAKE_C_COMPILER   clang)
set(CMAKE_CXX_COMPILER clang++)

set(CMAKE_C_FLAGS_INIT   "--target=x86_64-unknown-freebsd14 --sysroot=${FREEBSD_SYSROOT} -pthread")
set(CMAKE_CXX_FLAGS_INIT "--target=x86_64-unknown-freebsd14 --sysroot=${FREEBSD_SYSROOT} -pthread")
set(CMAKE_EXE_LINKER_FLAGS_INIT "--target=x86_64-unknown-freebsd14 --sysroot=${FREEBSD_SYSROOT} -fuse-ld=lld -pthread")

set(CMAKE_SYSROOT ${FREEBSD_SYSROOT})

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
