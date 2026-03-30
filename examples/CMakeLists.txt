add_executable(echo_server echo_server.cpp)
target_link_libraries(echo_server PRIVATE thetis)
thetis_set_warnings(echo_server)

add_executable(concepts_demo concepts_demo.cpp)
target_link_libraries(concepts_demo PRIVATE thetis)
thetis_set_warnings(concepts_demo)

if(THETIS_NET_BACKEND)
    add_executable(multicast_demo multicast_demo.cpp)
    target_link_libraries(multicast_demo PRIVATE thetis)
    thetis_set_warnings(multicast_demo)

    add_executable(udp_bench udp_bench.cpp)
    target_link_libraries(udp_bench PRIVATE thetis)
    thetis_set_warnings(udp_bench)

    # --- CEX WebSocket demo (WIP — skip with -DTHETIS_BUILD_CEX=OFF) ---
    option(THETIS_BUILD_CEX "Build CEX exchange connectors" ON)
    if(THETIS_BUILD_CEX)
        add_executable(binance_orderbook cex_ws/binance_orderbook.cpp)
        target_link_libraries(binance_orderbook PRIVATE thetis mbedtls_vendor yyjson)
        thetis_set_warnings(binance_orderbook)

        # --- Arbitrage demo ---
        add_executable(arb_demo cex_arb/arb_demo.cpp)
        target_link_libraries(arb_demo PRIVATE thetis mbedtls_vendor yyjson)
        thetis_set_warnings(arb_demo)
    endif()

    add_executable(demo_udp
        demo_udp/main.cpp
        demo_udp/sensor_node.cpp
        demo_udp/decision_node.cpp
        demo_udp/motion_detect.cpp
        demo_udp/analysis_node.cpp
    )
    target_include_directories(demo_udp PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/demo_udp
        ${PROJECT_SOURCE_DIR}/include
    )
    target_link_libraries(demo_udp PRIVATE thetis monocypher pqclean_common pqclean_mldsa65)
    thetis_set_warnings(demo_udp)
endif()

# --- VDF-DB demo (STM composability showcase) ---
# STM requires DWCAS — x86_64 or AArch64 only (same guard as STM tests).
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|aarch64|arm64|ARM64")
    add_executable(vdf_db vdf_db/main.cpp)
    target_include_directories(vdf_db PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/vdf_db
        ${PROJECT_SOURCE_DIR}/include
    )
    target_link_libraries(vdf_db PRIVATE thetis monocypher pqclean_common)
    thetis_set_warnings(vdf_db)
endif()
