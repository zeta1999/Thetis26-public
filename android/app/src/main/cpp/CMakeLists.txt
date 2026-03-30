cmake_minimum_required(VERSION 3.22.1)
project(thetis_sensor_jni CXX C)

# THETIS_ROOT passed from Gradle via -DTHETIS_ROOT=...
if(NOT DEFINED THETIS_ROOT)
    message(FATAL_ERROR "THETIS_ROOT must be set (path to Thetis26 repo root)")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ── Monocypher (vendored crypto) ─────────────────────────────────────────────

add_library(monocypher STATIC
    ${THETIS_ROOT}/third_party/monocypher/monocypher.c
)
target_include_directories(monocypher PUBLIC
    ${THETIS_ROOT}/third_party/monocypher
)

# ── PQClean common ──────────────────────────────────────────────────────────

file(GLOB PQCLEAN_COMMON_SRCS
    ${THETIS_ROOT}/third_party/pqclean/common/*.c
)
add_library(pqclean_common STATIC ${PQCLEAN_COMMON_SRCS})
target_include_directories(pqclean_common PUBLIC
    ${THETIS_ROOT}/third_party/pqclean/common
)

# ── PQClean ML-DSA-65 ───────────────────────────────────────────────────────

file(GLOB PQCLEAN_MLDSA65_SRCS
    ${THETIS_ROOT}/third_party/pqclean/ml-dsa-65/*.c
)
add_library(pqclean_mldsa65 STATIC ${PQCLEAN_MLDSA65_SRCS})
target_include_directories(pqclean_mldsa65 PUBLIC
    ${THETIS_ROOT}/third_party/pqclean/ml-dsa-65
)
target_link_libraries(pqclean_mldsa65 PRIVATE pqclean_common)

# ── NCNN (prebuilt for Android, on-device ML inference) ──────────────────────

set(NCNN_DIR ${THETIS_ROOT}/third_party/ncnn-android/${ANDROID_ABI})
if(EXISTS ${NCNN_DIR}/lib/libncnn.a)
    add_library(ncnn STATIC IMPORTED)
    set_target_properties(ncnn PROPERTIES
        IMPORTED_LOCATION ${NCNN_DIR}/lib/libncnn.a
    )
    target_include_directories(ncnn INTERFACE ${NCNN_DIR}/include)
    set(HAS_NCNN TRUE)
    message(STATUS "NCNN found: ${NCNN_DIR}")
else()
    set(HAS_NCNN FALSE)
    message(STATUS "NCNN not found at ${NCNN_DIR}, ML detector disabled")
endif()

# ── Thetis headers (header-only for data structures + crypto wrappers) ──────

add_library(thetis_headers INTERFACE)
target_include_directories(thetis_headers INTERFACE
    ${THETIS_ROOT}/include
    ${THETIS_ROOT}/third_party/monocypher
    ${THETIS_ROOT}/third_party/pqclean/common
    ${THETIS_ROOT}/third_party/pqclean/ml-dsa-65
)

# ── Thetis net (epoll backend for Android/Linux) ────────────────────────────

add_library(thetis_net STATIC
    ${THETIS_ROOT}/src/net_epoll.cpp
    ${THETIS_ROOT}/src/thetis.cpp
)
target_include_directories(thetis_net PUBLIC
    ${THETIS_ROOT}/include
)
target_compile_definitions(thetis_net PUBLIC THETIS_NET_BACKEND_CMAKE_EPOLL=1)

# ── JNI bridge library ──────────────────────────────────────────────────────

set(JNI_SOURCES
    sensor_bridge.cpp
    ${THETIS_ROOT}/examples/demo_udp/sensor_node.cpp
    ${THETIS_ROOT}/examples/demo_udp/decision_node.cpp
    ${THETIS_ROOT}/examples/demo_udp/motion_detect.cpp
)

# Add NCNN detector source if available
if(HAS_NCNN)
    list(APPEND JNI_SOURCES
        ${THETIS_ROOT}/examples/demo_udp/ncnn_detector.cpp
        ${THETIS_ROOT}/examples/demo_udp/plate_ocr.cpp
        ${THETIS_ROOT}/examples/demo_udp/pose_estimator.cpp
        ${THETIS_ROOT}/examples/demo_udp/dbnet_detector.cpp
    )
endif()

add_library(thetis_sensor_jni SHARED ${JNI_SOURCES})
target_include_directories(thetis_sensor_jni PRIVATE
    ${THETIS_ROOT}/include
    ${THETIS_ROOT}/examples/demo_udp
    ${THETIS_ROOT}/third_party/stb
)

set(JNI_LIBS
    thetis_headers
    thetis_net
    monocypher
    pqclean_common
    pqclean_mldsa65
    log       # Android __android_log_print
    android   # AAssetManager
)

if(HAS_NCNN)
    # NCNN uses OpenMP for multi-threaded inference
    find_package(OpenMP)
    list(APPEND JNI_LIBS ncnn)
    if(OpenMP_CXX_FOUND)
        list(APPEND JNI_LIBS OpenMP::OpenMP_CXX)
    else()
        # NDK ships -static-openmp for the clang runtime
        target_compile_options(thetis_sensor_jni PRIVATE -fopenmp)
        target_link_options(thetis_sensor_jni PRIVATE -fopenmp -static-openmp)
    endif()
    target_compile_definitions(thetis_sensor_jni PRIVATE THETIS_HAS_NCNN=1)
endif()

target_link_libraries(thetis_sensor_jni PRIVATE ${JNI_LIBS})
