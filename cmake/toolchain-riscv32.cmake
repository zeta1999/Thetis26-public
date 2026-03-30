# CMake toolchain file for RISC-V 32-bit cross-compilation.
#
# Usage (with riscv-gnu-toolchain built from source):
#   cmake -B build-rv32 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-riscv32.cmake
#   cmake --build build-rv32
#
# For QEMU-based test execution, set CMAKE_CROSSCOMPILING_EMULATOR:
#   cmake -B build-rv32 \
#     -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-riscv32.cmake \
#     -DCMAKE_CROSSCOMPILING_EMULATOR="qemu-riscv32-static;-L;/opt/riscv/sysroot"
#   ctest --test-dir build-rv32

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR riscv32)

# Compiler — riscv32-unknown-linux-gnu- prefix (riscv-gnu-toolchain convention).
# The Dockerfile builds the toolchain to /opt/riscv/bin/.
# Override with -DCMAKE_C_COMPILER / -DCMAKE_CXX_COMPILER as needed.
set(CMAKE_C_COMPILER   riscv32-unknown-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER riscv32-unknown-linux-gnu-g++)

# ISA: rv32gc (integer, multiply, atomics, float, double, compressed).
# Atomics (A extension) required for lr.w/sc.w used by thetis.
# ilp32d ABI: 32-bit int/long/pointer, hardware double-float.
set(CMAKE_C_FLAGS_INIT   "-march=rv32gc -mabi=ilp32d")
set(CMAKE_CXX_FLAGS_INIT "-march=rv32gc -mabi=ilp32d")

# Sysroot for cross-compiled libraries (headers + libc).
# Adjust if your toolchain is installed elsewhere.
set(CMAKE_SYSROOT /opt/riscv/sysroot)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
