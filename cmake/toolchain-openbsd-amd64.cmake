# CMake toolchain file for OpenBSD x86_64 cross-compilation from Linux.
#
# Requires an OpenBSD sysroot. The Dockerfile.openbsd extracts one from
# OpenBSD base76.tgz + comp76.tgz distribution archives.
#
# Usage:
#   cmake -B build-openbsd -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-openbsd-amd64.cmake
#   cmake --build build-openbsd
#
# Binaries are statically linked so they run on a minimal OpenBSD
# environment (miniroot ramdisk) without shared library deps.
#
# Note: OpenBSD does NOT support ASAN/TSAN. Only Release builds are validated.

set(CMAKE_SYSTEM_NAME OpenBSD)
set(CMAKE_SYSTEM_PROCESSOR amd64)

set(OPENBSD_SYSROOT "/opt/openbsd-sysroot" CACHE PATH "Path to OpenBSD sysroot")

set(CMAKE_C_COMPILER   clang)
set(CMAKE_CXX_COMPILER clang++)

set(CMAKE_C_FLAGS_INIT   "--target=x86_64-unknown-openbsd7.8 --sysroot=${OPENBSD_SYSROOT} -pthread")
set(CMAKE_CXX_FLAGS_INIT "--target=x86_64-unknown-openbsd7.8 --sysroot=${OPENBSD_SYSROOT} -pthread")
# OpenBSD's rcrt0.o references _DYNAMIC which breaks -static with lld.
# Use dynamic linking — the miniroot ramdisk has libc.so and libc++.so.
set(CMAKE_EXE_LINKER_FLAGS_INIT "--target=x86_64-unknown-openbsd7.8 --sysroot=${OPENBSD_SYSROOT} -fuse-ld=lld -pthread")

set(CMAKE_SYSROOT ${OPENBSD_SYSROOT})

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
