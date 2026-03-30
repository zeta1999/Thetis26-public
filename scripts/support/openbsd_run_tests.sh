#!/bin/sh
echo "=== Thetis26 OpenBSD Runtime Tests ==="
echo "OpenBSD $(uname -r) on $(uname -m)"
echo ""

pass=0
fail=0
skip=0

# Smoke test mode: skip heavy multi-threaded tests (for QEMU without KVM).
if [ "${THETIS_SMOKE_TEST:-0}" = "1" ]; then
    smoke=1
    echo "Mode: SMOKE TEST (reduced test set)"
else
    smoke=0
    echo "Mode: FULL"
fi
echo ""

cd /mnt/tests
for t in test_*; do
    # Skip networking tests (no loopback setup in minimal VM)
    case "$t" in
        test_udp_*|test_event_loop|test_udp_bench|test_tcp_socket|test_tls_stream|test_ws_client)
            echo "SKIP  $t (networking)"
            skip=$((skip + 1))
            continue
            ;;
    esac

    # In smoke mode, skip heavy tests
    if [ "$smoke" = "1" ]; then
        case "$t" in
            *_scaling*|*_bench*|*_perf_*|test_fuzz_*|test_constant_time)
                echo "SKIP  $t (smoke mode: heavy)"
                skip=$((skip + 1))
                continue
                ;;
            test_ring_buffer_v4|test_ring_buffer_lrq|test_ring_buffer_lrq_v2|test_ordered_dict_wf_v2)
                echo "SKIP  $t (smoke mode: slow concurrent)"
                skip=$((skip + 1))
                continue
                ;;
        esac
    fi

    echo -n "RUN   $t ... "
    # OpenBSD miniroot may not have 'timeout' command; use a subshell with
    # background kill as fallback.
    if command -v timeout >/dev/null 2>&1; then
        timeout 120 ./"$t" > /tmp/test_output.txt 2>&1
        rc=$?
    else
        ./"$t" > /tmp/test_output.txt 2>&1 &
        pid=$!
        ( sleep 120; kill $pid 2>/dev/null ) &
        watchdog=$!
        wait $pid
        rc=$?
        kill $watchdog 2>/dev/null
        wait $watchdog 2>/dev/null
    fi

    if [ "$rc" -eq 0 ]; then
        echo "PASS"
        pass=$((pass + 1))
    else
        if [ "$rc" -eq 124 ]; then
            echo "TIMEOUT"
        else
            echo "FAIL (exit $rc)"
        fi
        fail=$((fail + 1))
        tail -20 /tmp/test_output.txt
    fi
done

echo ""
echo "=== Results: $pass passed, $fail failed, $skip skipped ==="
if [ "$fail" -eq 0 ]; then
    echo "Thetis26 OpenBSD: ALL TESTS PASS"
else
    echo "Thetis26 OpenBSD: FAILURES DETECTED"
fi
exit $fail
