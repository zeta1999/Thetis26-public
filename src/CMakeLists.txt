add_library(thetis STATIC thetis.cpp)

target_include_directories(thetis PUBLIC
    ${PROJECT_SOURCE_DIR}/include
)

thetis_set_warnings(thetis)

# Pthreads: required on all platforms (NetBSD needs explicit -lpthread)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(thetis PUBLIC Threads::Threads)

# x86_64: enable cmpxchg16b for 128-bit atomics
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|amd64|AMD64")
    target_compile_options(thetis PUBLIC -mcx16)
endif()

# RISC-V / Xtensa: double-width atomics require libatomic
# RV64: 128-bit CAS via libatomic.  RV32/Xtensa: 64-bit CAS via libatomic.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "riscv|xtensa")
    target_link_libraries(thetis PUBLIC atomic)
endif()

# --- Networking backend (compile-time selection) ---
# Use -DTHETIS_NET_FORCE_BACKEND=epoll|iouring|dpdk|xdp to override auto-detection
set(THETIS_NET_FORCE_BACKEND "" CACHE STRING "Force networking backend (epoll, iouring, dpdk, xdp)")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(THETIS_NET_FORCE_BACKEND STREQUAL "dpdk")
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(DPDK REQUIRED libdpdk)
        set(THETIS_NET_BACKEND "dpdk")
        target_sources(thetis PRIVATE net_dpdk.cpp)
        target_include_directories(thetis PUBLIC ${DPDK_INCLUDE_DIRS})
        target_link_libraries(thetis PUBLIC ${DPDK_LIBRARIES} rte_bus_vdev rte_net_ring rte_net_null numa)
        target_compile_options(thetis PUBLIC ${DPDK_CFLAGS_OTHER})
    elseif(THETIS_NET_FORCE_BACKEND STREQUAL "xdp")
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(LIBBPF REQUIRED libbpf)
        pkg_check_modules(LIBXDP REQUIRED libxdp)
        set(THETIS_NET_BACKEND "xdp")
        target_sources(thetis PRIVATE net_xdp.cpp)
        target_include_directories(thetis PUBLIC ${LIBBPF_INCLUDE_DIRS} ${LIBXDP_INCLUDE_DIRS})
        target_link_libraries(thetis PUBLIC ${LIBBPF_LIBRARIES} ${LIBXDP_LIBRARIES})

        # Build BPF program if clang is available
        find_program(CLANG_BPF clang)
        if(CLANG_BPF)
            set(BPF_SRC "${PROJECT_SOURCE_DIR}/bpf/xsk_redirect.bpf.c")
            set(BPF_OBJ "${CMAKE_BINARY_DIR}/bpf/xsk_redirect.bpf.o")
            file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/bpf")
            add_custom_command(
                OUTPUT ${BPF_OBJ}
                COMMAND ${CLANG_BPF} -O2 -g -target bpf
                    -I${LIBBPF_INCLUDE_DIRS}
                    -I/usr/include/${CMAKE_SYSTEM_PROCESSOR}-linux-gnu
                    -c ${BPF_SRC} -o ${BPF_OBJ}
                DEPENDS ${BPF_SRC}
                COMMENT "Building XDP BPF program"
            )
            add_custom_target(xsk_bpf ALL DEPENDS ${BPF_OBJ})
        endif()
    elseif(THETIS_NET_FORCE_BACKEND STREQUAL "epoll")
        set(THETIS_NET_BACKEND "epoll")
        target_sources(thetis PRIVATE net_epoll.cpp)
    elseif(THETIS_NET_FORCE_BACKEND STREQUAL "iouring")
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(LIBURING REQUIRED liburing)
        set(THETIS_NET_BACKEND "iouring")
        target_sources(thetis PRIVATE net_iouring.cpp)
        target_link_libraries(thetis PUBLIC ${LIBURING_LIBRARIES})
    else()
        # Auto-detect: prefer io_uring if available
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(LIBURING QUIET liburing)
        endif()
        if(LIBURING_FOUND)
            set(THETIS_NET_BACKEND "iouring")
            target_sources(thetis PRIVATE net_iouring.cpp)
            target_link_libraries(thetis PUBLIC ${LIBURING_LIBRARIES})
        else()
            set(THETIS_NET_BACKEND "epoll")
            target_sources(thetis PRIVATE net_epoll.cpp)
        endif()
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
    set(THETIS_NET_BACKEND "kqueue")
    target_sources(thetis PRIVATE net_kqueue.cpp)
elseif(ESP_PLATFORM)
    set(THETIS_NET_BACKEND "lwip")
    target_sources(thetis PRIVATE net_lwip.cpp)
endif()

if(THETIS_NET_BACKEND)
    message(STATUS "Thetis net backend: ${THETIS_NET_BACKEND}")
    string(TOUPPER "${THETIS_NET_BACKEND}" _BACKEND_UPPER)
    target_compile_definitions(thetis PUBLIC "THETIS_NET_BACKEND_CMAKE_${_BACKEND_UPPER}=1")
    set(THETIS_NET_BACKEND "${THETIS_NET_BACKEND}" PARENT_SCOPE)
endif()
