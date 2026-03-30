# CMake toolchain file for AArch64 (ARM64) Linux cross-compilation.
#
# Usage (with aarch64-linux-gnu toolchain):
#   cmake -B build-arm64 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64.cmake
#   cmake --build build-arm64
#
# For QEMU-based test execution:
#   cmake -B build-arm64 \
#     -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-aarch64.cmake \
#     -DCMAKE_CROSSCOMPILING_EMULATOR="qemu-aarch64-static;-L;/usr/aarch64-linux-gnu"
#   ctest --test-dir build-arm64

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

# Compiler — aarch64-linux-gnu- prefix (standard Ubuntu/Debian cross toolchain).
# Override with -DCMAKE_C_COMPILER / -DCMAKE_CXX_COMPILER as needed.
set(CMAKE_C_COMPILER   aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)

# AArch64 has native 128-bit atomics (CASP, LDXP/STXP) — no libatomic needed.
# LSE atomics (ARMv8.1-A) are used by default on newer toolchains.

set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
