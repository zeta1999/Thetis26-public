# doctest: header-only test framework
add_library(doctest INTERFACE)
target_include_directories(doctest INTERFACE ${PROJECT_SOURCE_DIR}/third_party)

# Helper: add a doctest-based test executable
function(thetis_add_test name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE thetis doctest)
    thetis_set_warnings(${name})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

# --- Existing tests ---
thetis_add_test(test_placeholder  test_placeholder.cpp)
thetis_add_test(test_atomic       test_atomic.cpp)

# --- Ring buffer ---
thetis_add_test(test_ring_buffer     test_ring_buffer.cpp)
thetis_add_test(test_ring_buffer_lf  test_ring_buffer_lf.cpp)
thetis_add_test(test_ring_buffer_wf  test_ring_buffer_wf.cpp)

# --- Ordered dictionary ---
thetis_add_test(test_ordered_dict     test_ordered_dict.cpp)
thetis_add_test(test_ordered_dict_lf  test_ordered_dict_lf.cpp)
thetis_add_test(test_ordered_dict_wf  test_ordered_dict_wf.cpp)

# --- RDCSS ---
thetis_add_test(test_rdcss         test_rdcss.cpp)
set_tests_properties(test_rdcss PROPERTIES RUN_SERIAL TRUE)

# --- Dense hashmap ---
thetis_add_test(test_dense_hashmap     test_dense_hashmap.cpp)
thetis_add_test(test_dense_hashmap_lf  test_dense_hashmap_lf.cpp)
thetis_add_test(test_dense_hashmap_wf  test_dense_hashmap_wf.cpp)

# --- Smart enum ---
thetis_add_test(test_smart_enum  test_smart_enum.cpp)

# --- Perf counters ---
thetis_add_test(test_perf_counters  test_perf_counters.cpp)

# --- v2 performance improvements ---
thetis_add_test(test_ring_buffer_spsc     test_ring_buffer_spsc.cpp)
thetis_add_test(test_ring_buffer_v2       test_ring_buffer_v2.cpp)
thetis_add_test(test_dense_hashmap_wf_v2  test_dense_hashmap_wf_v2.cpp)

# --- v3 wait-freedom verification ---
thetis_add_test(test_wf_verifier  test_wf_verifier.cpp)

# --- v3 SCQ ring buffer ---
thetis_add_test(test_ring_buffer_v3  test_ring_buffer_v3.cpp)

# --- v3 hashmap inline cleanup ---
thetis_add_test(test_dense_hashmap_wf_v3  test_dense_hashmap_wf_v3.cpp)

# --- v3 large-table scaling benchmarks ---
thetis_add_test(test_ring_buffer_scaling      test_ring_buffer_scaling.cpp)
thetis_add_test(test_dense_hashmap_scaling    test_dense_hashmap_scaling.cpp)
thetis_add_test(test_ordered_dict_scaling     test_ordered_dict_scaling.cpp)

# --- v4 MCAS ---
thetis_add_test(test_mcas  test_mcas.cpp)

# --- v4 Priority Queue ---
thetis_add_test(test_priority_queue     test_priority_queue.cpp)
thetis_add_test(test_priority_queue_lf  test_priority_queue_lf.cpp)
thetis_add_test(test_priority_queue_wf  test_priority_queue_wf.cpp)

# --- v4 Stack ---
thetis_add_test(test_stack     test_stack.cpp)
thetis_add_test(test_stack_lf  test_stack_lf.cpp)
thetis_add_test(test_stack_wf  test_stack_wf.cpp)

# --- v4 Hybrid ring buffer ---
thetis_add_test(test_ring_buffer_v4  test_ring_buffer_v4.cpp)
thetis_add_test(test_ring_buffer_v4_bug  test_ring_buffer_v4_bug.cpp)

# --- v4 LCRQ linked ring queue ---
thetis_add_test(test_ring_buffer_lrq  test_ring_buffer_lrq.cpp)

# --- v4 Hashmap fibonacci hash ---
thetis_add_test(test_dense_hashmap_v4  test_dense_hashmap_v4.cpp)

# --- v4 Ordered dict WF v2 ---
thetis_add_test(test_ordered_dict_wf_v2  test_ordered_dict_wf_v2.cpp)

# --- v5 Epoch-based reclamation ---
thetis_add_test(test_ebr  test_ebr.cpp)
thetis_add_test(test_ring_buffer_lrq_v2  test_ring_buffer_lrq_v2.cpp)
thetis_add_test(test_ordered_dict_ebr    test_ordered_dict_ebr.cpp)
thetis_add_test(test_dense_hashmap_v5    test_dense_hashmap_v5.cpp)

# --- v6 Pointer-to-pair hashmap (no CAS2) ---
thetis_add_test(test_dense_hashmap_v6    test_dense_hashmap_v6.cpp)

# --- WF v6 Pointer-to-pair + Kogan-Petrank helping ---
thetis_add_test(test_dense_hashmap_wf_v6  test_dense_hashmap_wf_v6.cpp)

# --- C++20 concepts compile-time verification ---
thetis_add_test(test_concepts         test_concepts.cpp)

# --- Pool allocator ---
thetis_add_test(test_pool_allocator   test_pool_allocator.cpp)

# --- STM (Software Transactional Memory) ---
# STM requires DWCAS (128-bit CAS): x86_64 cmpxchg16b or AArch64 LDXP/STXP.
# Not available on RISC-V (no 128-bit atomic instructions in RV32/RV64).
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|aarch64|arm64|ARM64")
    thetis_add_test(test_stm              test_stm.cpp)
    thetis_add_test(test_stm_retry        test_stm_retry.cpp)
    thetis_add_test(test_ordered_dict_stm test_ordered_dict_stm.cpp)
    thetis_add_test(test_stack_stm        test_stack_stm.cpp)

    # VDF-DB demo tests
    add_executable(test_vdf_db test_vdf_db.cpp)
    target_link_libraries(test_vdf_db PRIVATE thetis doctest monocypher pqclean_common)
    target_include_directories(test_vdf_db PRIVATE
        ${PROJECT_SOURCE_DIR}/examples/vdf_db
        ${PROJECT_SOURCE_DIR}/include)
    thetis_set_warnings(test_vdf_db)
    add_test(NAME test_vdf_db COMMAND test_vdf_db)
endif()

# --- Fuzz tests (longer timeout: 10 min for EBR/epoch overhead) ---
thetis_add_test(test_fuzz_ring_buffer      test_fuzz_ring_buffer.cpp)
thetis_add_test(test_fuzz_dense_hashmap    test_fuzz_dense_hashmap.cpp)
thetis_add_test(test_fuzz_ordered_dict     test_fuzz_ordered_dict.cpp)
thetis_add_test(test_fuzz_stack            test_fuzz_stack.cpp)
thetis_add_test(test_fuzz_priority_queue   test_fuzz_priority_queue.cpp)

set_tests_properties(
    test_fuzz_ring_buffer
    test_fuzz_dense_hashmap
    test_fuzz_ordered_dict
    test_fuzz_stack
    test_fuzz_priority_queue
    PROPERTIES TIMEOUT 600
)
# Skip-list fuzz is the slowest (multi-level CAS retries) and can OOM or abort
# under ASAN when running in parallel with 75 other tests.
# Needs extra timeout under high-parallelism ctest -j32 (CAS spin contention).
set_tests_properties(test_fuzz_ordered_dict PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE)

# Scaling benchmarks can take 3+ minutes.  RUN_SERIAL prevents spin-loop
# benchmarks from starving each other on limited-CPU VMs.
set_tests_properties(
    test_ordered_dict_scaling
    test_dense_hashmap_scaling
    test_ring_buffer_scaling
    PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE
)

# v4 MPMC benchmarks can be slow under contention/TSAN.
# LRQ and ordered_dict_wf_v2 benchmarks use reduced workloads (100K / 10K ops)
# to stay within CI timeouts.  For full-scale benchmarks, run manually.
# RUN_SERIAL prevents spin-loop benchmarks from starving each other when
# CTest runs many multi-threaded tests in parallel on limited-CPU VMs.
set_tests_properties(
    test_ring_buffer_v4
    test_ring_buffer_lrq
    test_ordered_dict_wf_v2
    PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE
)

# v4 bug reproducer runs 2000 iterations of 1p1c with spin loops — needs a
# timeout to prevent runaway processes if a spin loop gets stuck.
# LRQ v2 has EBR overhead + spin loops.
set_tests_properties(
    test_ring_buffer_v4_bug
    test_ring_buffer_lrq_v2
    PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE
)

# --- UDP networking ---
if(THETIS_NET_BACKEND)
    thetis_add_test(test_udp_socket    test_udp_socket.cpp)
    thetis_add_test(test_event_loop    test_event_loop.cpp)
    thetis_add_test(test_udp_bench     test_udp_bench.cpp)

    set_tests_properties(test_udp_bench PROPERTIES TIMEOUT 120)

    # Skip networking tests gracefully when the backend can't initialise
    # (e.g. DPDK without hugepages/EAL, XDP without CAP_NET_ADMIN).
    set_tests_properties(
        test_event_loop test_udp_bench
        PROPERTIES SKIP_REGULAR_EXPRESSION "backend not available"
    )

    # --- TCP networking ---
    thetis_add_test(test_tcp_socket    test_tcp_socket.cpp)

    # --- Timers ---
    thetis_add_test(test_timer         test_timer.cpp)

    # --- TLS + crypto ---
    add_executable(test_tls_stream test_tls_stream.cpp)
    target_link_libraries(test_tls_stream PRIVATE thetis doctest mbedtls_vendor)
    thetis_set_warnings(test_tls_stream)
    add_test(NAME test_tls_stream COMMAND test_tls_stream)

    # --- WebSocket frame + HTTP + URL ---
    add_executable(test_ws_frame test_ws_frame.cpp)
    target_link_libraries(test_ws_frame PRIVATE thetis doctest mbedtls_vendor)
    thetis_set_warnings(test_ws_frame)
    add_test(NAME test_ws_frame COMMAND test_ws_frame)

    # --- WebSocket frame fuzz test ---
    thetis_add_test(test_fuzz_ws_frame  test_fuzz_ws_frame.cpp)
    set_tests_properties(test_fuzz_ws_frame PROPERTIES TIMEOUT 600)

    # --- WebSocket client ---
    add_executable(test_ws_client test_ws_client.cpp)
    target_link_libraries(test_ws_client PRIVATE thetis doctest mbedtls_vendor)
    thetis_set_warnings(test_ws_client)
    add_test(NAME test_ws_client COMMAND test_ws_client)

    set_tests_properties(
        test_tcp_socket test_timer test_tls_stream
        test_ws_client
        PROPERTIES SKIP_REGULAR_EXPRESSION "backend not available"
    )
    # Networking tests use real sockets and event loops — timing-sensitive
    # under ASAN/TSAN parallel load.  Run them serially to avoid flakes.
    set_tests_properties(
        test_udp_socket test_event_loop test_udp_bench
        test_tcp_socket test_timer test_tls_stream
        PROPERTIES RUN_SERIAL TRUE
    )

    # --- CEX connectors (WIP — skip with -DTHETIS_BUILD_CEX=OFF) ---
    if(THETIS_BUILD_CEX)
        add_executable(test_cex_binance test_cex_binance.cpp)
        target_link_libraries(test_cex_binance PRIVATE thetis doctest mbedtls_vendor yyjson)
        thetis_set_warnings(test_cex_binance)
        add_test(NAME test_cex_binance COMMAND test_cex_binance)
        set_tests_properties(test_cex_binance
            PROPERTIES SKIP_REGULAR_EXPRESSION "backend not available")
    endif()

    # --- DPDK backend benchmark (requires -DTHETIS_NET_FORCE_BACKEND=dpdk) ---
    if(THETIS_NET_BACKEND STREQUAL "dpdk")
        thetis_add_test(test_dpdk_bench  test_dpdk_bench.cpp)
        set_tests_properties(test_dpdk_bench PROPERTIES TIMEOUT 120)
    endif()

    # --- XDP backend benchmark (requires -DTHETIS_NET_FORCE_BACKEND=xdp) ---
    if(THETIS_NET_BACKEND STREQUAL "xdp")
        thetis_add_test(test_xdp_bench   test_xdp_bench.cpp)
        set_tests_properties(test_xdp_bench PROPERTIES TIMEOUT 120)
    endif()

    # Demo protocol tests (needs demo_udp include path)
    add_executable(test_demo_protocol test_demo_protocol.cpp)
    target_link_libraries(test_demo_protocol PRIVATE thetis doctest)
    target_include_directories(test_demo_protocol PRIVATE
        ${PROJECT_SOURCE_DIR}/examples/demo_udp)
    thetis_set_warnings(test_demo_protocol)
    add_test(NAME test_demo_protocol COMMAND test_demo_protocol)

    # Motion detection unit tests
    add_executable(test_motion_detect test_motion_detect.cpp
        ${PROJECT_SOURCE_DIR}/examples/demo_udp/motion_detect.cpp)
    target_link_libraries(test_motion_detect PRIVATE thetis doctest)
    target_include_directories(test_motion_detect PRIVATE
        ${PROJECT_SOURCE_DIR}/examples/demo_udp)
    thetis_set_warnings(test_motion_detect)
    add_test(NAME test_motion_detect COMMAND test_motion_detect)

    # Video buffer unit tests
    add_executable(test_video_buffer test_video_buffer.cpp)
    target_link_libraries(test_video_buffer PRIVATE thetis doctest)
    target_include_directories(test_video_buffer PRIVATE
        ${PROJECT_SOURCE_DIR}/examples/demo_udp)
    thetis_set_warnings(test_video_buffer)
    add_test(NAME test_video_buffer COMMAND test_video_buffer)

    # Wire protocol fuzz tests
    add_executable(test_fuzz_protocol test_fuzz_protocol.cpp)
    target_link_libraries(test_fuzz_protocol PRIVATE thetis doctest)
    target_include_directories(test_fuzz_protocol PRIVATE
        ${PROJECT_SOURCE_DIR}/examples/demo_udp
        ${PROJECT_SOURCE_DIR}/tests)
    thetis_set_warnings(test_fuzz_protocol)
    add_test(NAME test_fuzz_protocol COMMAND test_fuzz_protocol)

    # Integration test (desktop end-to-end pipeline)
    add_executable(test_integration test_integration.cpp
        ${PROJECT_SOURCE_DIR}/examples/demo_udp/motion_detect.cpp
        ${PROJECT_SOURCE_DIR}/examples/demo_udp/analysis_node.cpp)
    target_link_libraries(test_integration PRIVATE thetis doctest
        monocypher pqclean_common pqclean_mldsa65)
    target_include_directories(test_integration PRIVATE
        ${PROJECT_SOURCE_DIR}/examples/demo_udp
        ${PROJECT_SOURCE_DIR}/include)
    thetis_set_warnings(test_integration)
    add_test(NAME test_integration COMMAND test_integration)

    # Simulated camera + motion pipeline (task 16)
    add_executable(test_sim_camera test_sim_camera.cpp
        ${PROJECT_SOURCE_DIR}/examples/demo_udp/motion_detect.cpp)
    target_link_libraries(test_sim_camera PRIVATE thetis doctest)
    target_include_directories(test_sim_camera PRIVATE
        ${PROJECT_SOURCE_DIR}/examples/demo_udp)
    thetis_set_warnings(test_sim_camera)
    add_test(NAME test_sim_camera COMMAND test_sim_camera)

    # Zone workflow simulation (task 17)
    add_executable(test_sim_zone_workflow test_sim_zone_workflow.cpp
        ${PROJECT_SOURCE_DIR}/examples/demo_udp/motion_detect.cpp
        ${PROJECT_SOURCE_DIR}/examples/demo_udp/analysis_node.cpp)
    target_link_libraries(test_sim_zone_workflow PRIVATE thetis doctest
        monocypher pqclean_common pqclean_mldsa65)
    target_include_directories(test_sim_zone_workflow PRIVATE
        ${PROJECT_SOURCE_DIR}/examples/demo_udp
        ${PROJECT_SOURCE_DIR}/include)
    thetis_set_warnings(test_sim_zone_workflow)
    add_test(NAME test_sim_zone_workflow COMMAND test_sim_zone_workflow)

    # Analysis node report + protocol extension tests
    add_executable(test_analysis_report test_analysis_report.cpp
        ${PROJECT_SOURCE_DIR}/examples/demo_udp/analysis_node.cpp)
    target_link_libraries(test_analysis_report PRIVATE thetis doctest
        monocypher pqclean_common pqclean_mldsa65)
    target_include_directories(test_analysis_report PRIVATE
        ${PROJECT_SOURCE_DIR}/examples/demo_udp
        ${PROJECT_SOURCE_DIR}/include)
    thetis_set_warnings(test_analysis_report)
    add_test(NAME test_analysis_report COMMAND test_analysis_report)
endif()

# --- Crypto ---
add_executable(test_crypto test_crypto.cpp)
target_link_libraries(test_crypto PRIVATE thetis doctest monocypher pqclean_common pqclean_mlkem768 pqclean_mldsa65)
thetis_set_warnings(test_crypto)
add_test(NAME test_crypto COMMAND test_crypto)

# --- Constant-time verification (dudect methodology) ---
add_executable(test_constant_time test_constant_time.cpp)
target_link_libraries(test_constant_time PRIVATE thetis doctest monocypher pqclean_common pqclean_mlkem768 pqclean_mldsa65)
thetis_set_warnings(test_constant_time)
add_test(NAME test_constant_time COMMAND test_constant_time)

# --- TIMECOP constant-time verification (Valgrind memcheck taint tracking) ---
# Run with: valgrind --tool=memcheck --track-origins=yes build/tests/test_timecop
add_executable(test_timecop test_timecop.cpp)
target_link_libraries(test_timecop PRIVATE thetis doctest monocypher pqclean_common)
thetis_set_warnings(test_timecop)
# Enable TIMECOP annotations when Valgrind headers are available
find_path(VALGRIND_INCLUDE_DIR valgrind/memcheck.h)
if(VALGRIND_INCLUDE_DIR)
    target_compile_definitions(test_timecop PRIVATE THETIS_TIMECOP)
    message(STATUS "Valgrind headers found — TIMECOP annotations enabled")
endif()
add_test(NAME test_timecop COMMAND test_timecop)

# --- Allocator benchmark ---
# Not a CTest target — run manually with optional LD_PRELOAD/DYLD_INSERT_LIBRARIES
# for jemalloc/mimalloc comparison.
thetis_add_test(bench_allocator  bench_allocator.cpp)

# --- Crypto benchmark (not a test, just a bench binary) ---
add_executable(bench_crypto bench_crypto.cpp)
target_link_libraries(bench_crypto PRIVATE thetis monocypher pqclean_common pqclean_mlkem768 pqclean_mldsa65)
thetis_set_warnings(bench_crypto)
