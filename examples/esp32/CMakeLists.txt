# ESP-IDF project for Thetis26 runtime validation on ESP32-C3.
#
# Targets: esp32c3 (RV32IMC, worst-case: no A extension)
#           esp32s3 (Xtensa LX7, dual-core, optional)
#
# Build:
#   cd examples/esp32
#   idf.py set-target esp32c3
#   idf.py build
#
# QEMU simulation:
#   ./run_qemu.sh              # 5-minute timeout
#   ./run_qemu.sh 600          # custom timeout
#
# Docker (no local ESP-IDF needed):
#   docker build -f docker/Dockerfile.esp32 -t thetis26-esp32 ../../
#   docker run --rm thetis26-esp32

cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(thetis_esp32)
