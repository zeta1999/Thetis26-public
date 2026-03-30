# CMake toolchain file for NetBSD x86_64 cross-compilation from Linux.
#
# Requires a NetBSD sysroot. The Dockerfile.netbsd extracts one from
# NetBSD base.tar.xz + comp.tar.xz distribution archives.
#
# Usage:
#   cmake -B build-netbsd -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-netbsd-amd64.cmake
#   cmake --build build-netbsd
#
# Binaries are statically linked so they run on a minimal NetBSD
# environment (install kernel ramdisk) without shared library deps.

set(CMAKE_SYSTEM_NAME NetBSD)
set(CMAKE_SYSTEM_PROCESSOR amd64)

# Clang can cross-compile to NetBSD with --target and --sysroot.
set(NETBSD_SYSROOT "/opt/netbsd-sysroot" CACHE PATH "Path to NetBSD sysroot")

set(CMAKE_C_COMPILER   clang)
set(CMAKE_CXX_COMPILER clang++)

set(CMAKE_C_FLAGS_INIT   "--target=x86_64-unknown-netbsd10 --sysroot=${NETBSD_SYSROOT} -pthread")
set(CMAKE_CXX_FLAGS_INIT "--target=x86_64-unknown-netbsd10 --sysroot=${NETBSD_SYSROOT} -stdlib=libstdc++ -pthread")
set(CMAKE_EXE_LINKER_FLAGS_INIT "--target=x86_64-unknown-netbsd10 --sysroot=${NETBSD_SYSROOT} -fuse-ld=lld -static -stdlib=libstdc++ -pthread")

set(CMAKE_SYSROOT ${NETBSD_SYSROOT})

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
