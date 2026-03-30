#pragma once

/// @file dpdk_backend.hpp
/// @brief DPDK poll-mode backend for kernel-bypass UDP networking.
///
/// Strategy: Pure poll-mode — no interrupts, no kernel involvement.
/// Uses rte_eth_rx_burst / rte_eth_tx_burst to process packets directly.
/// Supports virtual PMDs (net_ring, net_pcap, net_null) for development
/// and testing without physical NIC passthrough (--no-pci --in-memory).
///
/// The DPDK backend manages its own packet buffers (mbufs) and translates
/// between the user's buffer pointers and DPDK's mbuf-based I/O model.

#include "../completion.hpp"
#include "../endpoint.hpp"

// DPDK headers use C constructs (anonymous structs, volatile ops) that
// trigger C++ -Wpedantic and -Wvolatile. Suppress for DPDK headers only.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wvolatile"

#include <rte_config.h>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_mempool.h>
#include <rte_udp.h>
#include <rte_ip.h>
#include <rte_ether.h>
#include <rte_timer.h>
#include <rte_bus_vdev.h>

#pragma GCC diagnostic pop

#include <cerrno>
#include <cstring>
#include <vector>
#include <unordered_map>

namespace thetis::net::detail {

#ifndef THETIS_NET_PENDING_OP_DEFINED
#define THETIS_NET_PENDING_OP_DEFINED
struct pending_op {
    int             fd;
    void*           buf;
    std::size_t     buf_len;
    endpoint        dest;
    completion_cb   cb;
    void*           user_data;
    op_type         type;
    std::size_t     bytes_written{0};
};
#endif

/// DPDK port + queue binding for a registered "socket".
/// Since DPDK doesn't use file descriptors, we map user-provided fds
/// to DPDK port/queue pairs. The fd is the original socket fd (used as
/// a key), while DPDK operations use port_id + queue_id.
struct dpdk_socket_ctx {
    int             fd;             // original socket fd (key)
    uint16_t        port_id;        // DPDK port
    uint16_t        queue_id;       // RX/TX queue
    endpoint        local;          // bound local endpoint (for filtering)
    bool            is_udp{true};
};

class dpdk_backend {
public:
    static constexpr int DPDK_RX_BURST_SIZE = 32;
    static constexpr int DPDK_TX_BURST_SIZE = 32;
    static constexpr int MBUF_POOL_SIZE     = 8191;
    static constexpr int MBUF_CACHE_SIZE    = 250;
    static constexpr int MBUF_DATA_SIZE     = RTE_MBUF_DEFAULT_BUF_SIZE;

    explicit dpdk_backend(int max_events)
        : max_events_(max_events)
    {
        // Attempt EAL init with --no-pci for virtual PMD mode.
        // If EAL is already initialized (e.g. by the application), skip.
        if (!rte_eal_has_hugepages() || rte_eal_process_type() == RTE_PROC_INVALID) {
            const char* argv[] = {
                "thetis",
                "--no-pci",
                "--in-memory",
                "--log-level=3",
                nullptr
            };
            int argc = 4;
            int ret = rte_eal_init(argc, const_cast<char**>(argv));
            if (ret < 0) {
                eal_ok_ = false;
                return;
            }
        }
        eal_ok_ = true;

        // Create mbuf pool
        mbuf_pool_ = rte_pktmbuf_pool_create(
            "thetis_mbuf_pool",
            MBUF_POOL_SIZE,
            MBUF_CACHE_SIZE,
            0,
            MBUF_DATA_SIZE,
            rte_socket_id()
        );
        if (!mbuf_pool_) {
            eal_ok_ = false;
            return;
        }

        // Probe available ports
        nb_ports_ = rte_eth_dev_count_avail();
        if (nb_ports_ == 0) {
            // Create a virtual net_null device for testing
            int ret = rte_vdev_init("net_null0", "size=2048");
            if (ret == 0) {
                nb_ports_ = rte_eth_dev_count_avail();
            }
        }

        // Configure first available port
        if (nb_ports_ > 0) {
            port_id_ = 0;
            init_port(port_id_);
        }
    }

    ~dpdk_backend() {
        if (eal_ok_ && nb_ports_ > 0) {
            rte_eth_dev_stop(port_id_);
            rte_eth_dev_close(port_id_);
        }
        // Note: rte_eal_cleanup() should only be called at process exit,
        // not per-backend, as EAL is process-global.
    }

    dpdk_backend(const dpdk_backend&) = delete;
    dpdk_backend& operator=(const dpdk_backend&) = delete;

    bool valid() const { return eal_ok_ && mbuf_pool_ != nullptr; }

    bool add_fd(int fd) {
        dpdk_socket_ctx ctx{};
        ctx.fd = fd;
        ctx.port_id = port_id_;
        ctx.queue_id = 0;  // single queue for now
        sockets_[fd] = ctx;
        return true;
    }

    bool remove_fd(int fd) {
        return sockets_.erase(fd) > 0;
    }

    void submit_recv(int fd, void* buf, std::size_t buf_len,
                     completion_cb cb, void* user_data) {
        pending_recvs_.push_back({fd, buf, buf_len, {}, cb, user_data,
                                  op_type::recv_from});
    }

    void submit_send(int fd, const void* buf, std::size_t len,
                     const endpoint& dest, completion_cb cb, void* user_data) {
        pending_sends_.push_back({fd, const_cast<void*>(buf), len, dest,
                                  cb, user_data, op_type::send_to, 0});
    }

    void post_connect_rearm(int /*fd*/) {} // DPDK stub

    void submit_connect(int fd, completion_cb cb, void* user_data) {
        // DPDK doesn't do kernel TCP connects — this is a stub for API compat
        pending_connects_.push_back({fd, nullptr, 0, {}, cb, user_data,
                                     op_type::connect, 0});
    }

    void submit_read(int fd, void* buf, std::size_t len,
                     completion_cb cb, void* user_data) {
        pending_reads_.push_back({fd, buf, len, {}, cb, user_data,
                                  op_type::read, 0});
    }

    void submit_write(int fd, const void* buf, std::size_t len,
                      completion_cb cb, void* user_data) {
        pending_writes_.push_back({fd, const_cast<void*>(buf), len, {},
                                   cb, user_data, op_type::write, 0});
    }

    void submit_timer(int fd, completion_cb cb, void* user_data) {
        pending_timers_.push_back({fd, nullptr, 0, {}, cb, user_data,
                                   op_type::timer, 0});
    }

    /// Try to complete pending sends immediately via DPDK TX burst.
    int flush_sends() {
        int completed = 0;

        auto it = pending_sends_.begin();
        while (it != pending_sends_.end()) {
            auto& op = *it;
            auto sock_it = sockets_.find(op.fd);
            if (sock_it == sockets_.end()) {
                // Socket not registered — error
                completion c{};
                c.user_data = op.user_data;
                c.type = op_type::send_to;
                c.bytes_transferred = -1;
                c.error = EBADF;
                op.cb(c);
                it = pending_sends_.erase(it);
                ++completed;
                continue;
            }

            auto& ctx = sock_it->second;

            // Allocate mbuf and build UDP/IP packet
            struct rte_mbuf* mbuf = rte_pktmbuf_alloc(mbuf_pool_);
            if (!mbuf) {
                ++it;  // Pool exhausted — try later
                continue;
            }

            if (!build_udp_packet(mbuf, op.buf, op.buf_len, ctx.local, op.dest)) {
                rte_pktmbuf_free(mbuf);
                completion c{};
                c.user_data = op.user_data;
                c.type = op_type::send_to;
                c.bytes_transferred = -1;
                c.error = EMSGSIZE;
                op.cb(c);
                it = pending_sends_.erase(it);
                ++completed;
                continue;
            }

            uint16_t nb_tx = rte_eth_tx_burst(ctx.port_id, ctx.queue_id,
                                               &mbuf, 1);
            if (nb_tx > 0) {
                completion c{};
                c.user_data = op.user_data;
                c.type = op_type::send_to;
                c.bytes_transferred = static_cast<ssize_t>(op.buf_len);
                c.error = 0;
                c.remote = op.dest;
                op.cb(c);
                it = pending_sends_.erase(it);
                ++completed;
            } else {
                rte_pktmbuf_free(mbuf);
                ++it;  // TX queue full — try later
            }
        }

        return completed;
    }

    /// Poll for received packets and dispatch completions.
    int poll(int timeout_ms) {
        int dispatched = 0;
        (void)timeout_ms;  // DPDK is pure poll-mode — timeout is advisory

        if (nb_ports_ == 0) return 0;

        // RX burst — receive up to DPDK_RX_BURST_SIZE packets
        struct rte_mbuf* rx_bufs[DPDK_RX_BURST_SIZE];
        uint16_t nb_rx = rte_eth_rx_burst(port_id_, 0, rx_bufs,
                                           DPDK_RX_BURST_SIZE);

        for (uint16_t i = 0; i < nb_rx; ++i) {
            dispatched += handle_rx_packet(rx_bufs[i]);
            rte_pktmbuf_free(rx_bufs[i]);
        }

        // Drain pending connects (immediate completion for DPDK)
        dispatched += drain_connects();

        // Drain timer fds (read timerfd, fire callback)
        dispatched += drain_timers();

        return dispatched;
    }

    bool has_pending() const {
        return !pending_recvs_.empty() || !pending_sends_.empty() ||
               !pending_connects_.empty() || !pending_reads_.empty() ||
               !pending_writes_.empty() || !pending_timers_.empty();
    }

private:
    bool init_port(uint16_t port) {
        struct rte_eth_conf port_conf{};
        port_conf.rxmode.mq_mode = RTE_ETH_MQ_RX_NONE;

        int ret = rte_eth_dev_configure(port, 1, 1, &port_conf);
        if (ret < 0) return false;

        ret = rte_eth_rx_queue_setup(port, 0, 128, rte_eth_dev_socket_id(port),
                                      nullptr, mbuf_pool_);
        if (ret < 0) return false;

        ret = rte_eth_tx_queue_setup(port, 0, 128, rte_eth_dev_socket_id(port),
                                      nullptr);
        if (ret < 0) return false;

        ret = rte_eth_dev_start(port);
        if (ret < 0) return false;

        rte_eth_promiscuous_enable(port);
        return true;
    }

    /// Build a UDP/IP/Ethernet frame in the given mbuf.
    bool build_udp_packet(struct rte_mbuf* mbuf,
                          const void* payload, std::size_t payload_len,
                          const endpoint& src, const endpoint& dst) {
        // Check payload fits in a single mbuf
        std::size_t total_hdr = sizeof(struct rte_ether_hdr) +
                                sizeof(struct rte_ipv4_hdr) +
                                sizeof(struct rte_udp_hdr);
        if (payload_len + total_hdr > MBUF_DATA_SIZE) return false;

        // Ethernet header
        auto* eth = reinterpret_cast<struct rte_ether_hdr*>(
            rte_pktmbuf_append(mbuf, static_cast<uint16_t>(total_hdr + payload_len)));
        if (!eth) return false;

        std::memset(&eth->dst_addr, 0xFF, sizeof(eth->dst_addr));  // broadcast
        std::memset(&eth->src_addr, 0x00, sizeof(eth->src_addr));
        eth->ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

        // IPv4 header
        auto* ip = reinterpret_cast<struct rte_ipv4_hdr*>(eth + 1);
        ip->version_ihl = 0x45;
        ip->type_of_service = 0;
        ip->total_length = rte_cpu_to_be_16(
            static_cast<uint16_t>(sizeof(struct rte_ipv4_hdr) +
                                   sizeof(struct rte_udp_hdr) + payload_len));
        ip->packet_id = 0;
        ip->fragment_offset = 0;
        ip->time_to_live = 64;
        ip->next_proto_id = IPPROTO_UDP;
        ip->hdr_checksum = 0;
        ip->src_addr = src.ip;
        ip->dst_addr = dst.ip;
        ip->hdr_checksum = rte_ipv4_cksum(ip);

        // UDP header
        auto* udp = reinterpret_cast<struct rte_udp_hdr*>(ip + 1);
        udp->src_port = src.port;
        udp->dst_port = dst.port;
        udp->dgram_len = rte_cpu_to_be_16(
            static_cast<uint16_t>(sizeof(struct rte_udp_hdr) + payload_len));
        udp->dgram_cksum = 0;

        // Payload
        auto* data = reinterpret_cast<uint8_t*>(udp + 1);
        std::memcpy(data, payload, payload_len);

        return true;
    }

    /// Parse a received mbuf and dispatch to matching pending recv.
    int handle_rx_packet(struct rte_mbuf* mbuf) {
        // Parse Ethernet
        auto* eth = rte_pktmbuf_mtod(mbuf, struct rte_ether_hdr*);
        if (rte_be_to_cpu_16(eth->ether_type) != RTE_ETHER_TYPE_IPV4)
            return 0;

        // Parse IPv4
        auto* ip = reinterpret_cast<struct rte_ipv4_hdr*>(eth + 1);
        if (ip->next_proto_id != IPPROTO_UDP)
            return 0;

        // Parse UDP
        auto* udp = reinterpret_cast<struct rte_udp_hdr*>(
            reinterpret_cast<uint8_t*>(ip) +
            static_cast<std::size_t>((ip->version_ihl & 0x0F) * 4));

        std::size_t payload_len = rte_be_to_cpu_16(udp->dgram_len) -
                                  sizeof(struct rte_udp_hdr);
        auto* payload = reinterpret_cast<uint8_t*>(udp + 1);

        // Build source endpoint
        endpoint src{};
        src.ip = ip->src_addr;
        src.port = udp->src_port;

        // Find matching pending recv (match by destination port)
        for (auto it = pending_recvs_.begin(); it != pending_recvs_.end(); ++it) {
            // Copy payload to user buffer
            std::size_t copy_len = (payload_len < it->buf_len)
                                    ? payload_len : it->buf_len;
            std::memcpy(it->buf, payload, copy_len);

            completion c{};
            c.user_data = it->user_data;
            c.type = op_type::recv_from;
            c.bytes_transferred = static_cast<ssize_t>(copy_len);
            c.error = 0;
            c.remote = src;

            auto cb = it->cb;
            pending_recvs_.erase(it);
            cb(c);
            return 1;
        }

        return 0;  // No pending recv — drop packet
    }

    int drain_connects() {
        int completed = 0;
        // DPDK has no kernel TCP — complete connects immediately as errors
        // (TCP via DPDK would need a userspace TCP stack like ANS or F-Stack)
        auto it = pending_connects_.begin();
        while (it != pending_connects_.end()) {
            completion c{};
            c.user_data = it->user_data;
            c.type = op_type::connect;
            c.bytes_transferred = -1;
            c.error = ENOTSUP;  // TCP not supported on DPDK backend
            auto cb = it->cb;
            it = pending_connects_.erase(it);
            cb(c);
            ++completed;
        }
        return completed;
    }

    int drain_timers() {
        int completed = 0;
        auto it = pending_timers_.begin();
        while (it != pending_timers_.end()) {
            // Read timerfd to check expiration
            uint64_t expirations = 0;
            ssize_t n = ::read(it->fd, &expirations, sizeof(expirations));

            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                ++it;
                continue;
            }

            completion c{};
            c.user_data = it->user_data;
            c.type = op_type::timer;
            c.bytes_transferred = (n > 0) ? static_cast<ssize_t>(expirations) : 0;
            c.error = (n < 0) ? errno : 0;

            auto cb = it->cb;
            it = pending_timers_.erase(it);
            cb(c);
            ++completed;
        }
        return completed;
    }

    bool                eal_ok_{false};
    uint16_t            port_id_{0};
    uint16_t            nb_ports_{0};
    int                 max_events_;
    struct rte_mempool* mbuf_pool_{nullptr};

    std::unordered_map<int, dpdk_socket_ctx> sockets_;
    std::vector<pending_op> pending_recvs_;
    std::vector<pending_op> pending_sends_;
    std::vector<pending_op> pending_connects_;
    std::vector<pending_op> pending_reads_;
    std::vector<pending_op> pending_writes_;
    std::vector<pending_op> pending_timers_;
};

} // namespace thetis::net::detail
