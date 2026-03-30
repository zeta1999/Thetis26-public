cmake_minimum_required(VERSION 3.20)
project(Thetis26 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Export compile_commands.json for clangd / IDE support
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ccache auto-detection with workspace-isolated cache dir
find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
    set(CCACHE_DIR "${CMAKE_BINARY_DIR}/.ccache")
    set(CMAKE_C_COMPILER_LAUNCHER ${CMAKE_COMMAND} -E env CCACHE_DIR=${CCACHE_DIR} ${CCACHE_PROGRAM})
    set(CMAKE_CXX_COMPILER_LAUNCHER ${CMAKE_COMMAND} -E env CCACHE_DIR=${CCACHE_DIR} ${CCACHE_PROGRAM})
    message(STATUS "ccache found: ${CCACHE_PROGRAM} (cache dir: ${CCACHE_DIR})")
endif()

include(cmake/CompilerWarnings.cmake)

enable_testing()

# Vendored crypto libraries
add_subdirectory(third_party/monocypher)
add_subdirectory(third_party/pqclean)

# Vendored TLS library (mbedTLS v3.6.3 LTS)
add_subdirectory(third_party/mbedtls)

# Vendored JSON parser (yyjson v0.10.0)
add_subdirectory(third_party/yyjson)

add_subdirectory(src)
add_subdirectory(examples)
add_subdirectory(tests)

# Fuzz targets (opt-in: -DTHETIS_FUZZ=ON)
option(THETIS_FUZZ "Build AFL++/libFuzzer fuzz harnesses" OFF)
set(THETIS_FUZZ_ENGINE "afl" CACHE STRING "Fuzz engine: afl or libfuzzer")
add_subdirectory(fuzz)
