#pragma once

/// @file xdp_backend.hpp
/// @brief AF_XDP (XSK) kernel-bypass backend for TCP + UDP networking.
///
/// Strategy: AF_XDP sockets provide kernel-bypass networking while
/// keeping the NIC visible to the kernel. This allows multicast to work
/// (packets can be passed to kernel via XDP_PASS) and supports both
/// UDP and TCP through the kernel IP stack integration.
///
/// Requirements: Linux 5.4+, libbpf, libxdp, CAP_NET_ADMIN or root.
///
/// Architecture:
///   - BPF program (xsk_redirect.bpf.c) attached to NIC via XDP hook
///   - AF_XDP socket (XSK) receives redirected packets in userspace
///   - UMEM shared memory region for zero-copy packet I/O
///   - Poll-based completion model using xsk_ring_cons/xsk_ring_prod

#include "../completion.hpp"
#include "../endpoint.hpp"
#include "socket_ops.hpp"

#include <linux/if_xdp.h>
#include <linux/if_link.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <xdp/xsk.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <poll.h>
#include <net/if.h>
#include <netinet/ip.h>
#include <netinet/udp.h>
#include <netinet/tcp.h>
#include <linux/if_ether.h>
#include <vector>
#include <unordered_map>
#include <unordered_set>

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

class xdp_backend {
public:
    static constexpr int NUM_FRAMES       = 4096;
    static constexpr int FRAME_SIZE       = 4096;  // XDP_UMEM_MIN_CHUNK_SIZE
    static constexpr int BATCH_SIZE       = 64;
    static constexpr int FILL_RING_SIZE   = 2048;
    static constexpr int COMP_RING_SIZE   = 2048;
    static constexpr int RX_RING_SIZE     = 2048;
    static constexpr int TX_RING_SIZE     = 2048;

    explicit xdp_backend(int max_events)
        : max_events_(max_events)
    {
        // Determine interface — default to loopback for testing
        ifname_ = "lo";
        ifindex_ = if_nametoindex(ifname_);
        if (ifindex_ == 0) {
            xdp_ok_ = false;
            return;
        }

        // Allocate UMEM region
        umem_size_ = static_cast<std::size_t>(NUM_FRAMES) * FRAME_SIZE;
        umem_area_ = aligned_alloc(getpagesize(), umem_size_);
        if (!umem_area_) {
            xdp_ok_ = false;
            return;
        }
        std::memset(umem_area_, 0, umem_size_);

        // Create UMEM
        struct xsk_umem_config umem_cfg{};
        umem_cfg.fill_size      = FILL_RING_SIZE;
        umem_cfg.comp_size      = COMP_RING_SIZE;
        umem_cfg.frame_size     = FRAME_SIZE;
        umem_cfg.frame_headroom = XDP_PACKET_HEADROOM;
        umem_cfg.flags          = 0;

        int ret = xsk_umem__create(&umem_, umem_area_, umem_size_,
                                    &fill_ring_, &comp_ring_, &umem_cfg);
        if (ret < 0) {
            free(umem_area_);
            umem_area_ = nullptr;
            xdp_ok_ = false;
            return;
        }

        // Create XSK socket
        struct xsk_socket_config xsk_cfg{};
        xsk_cfg.rx_size = RX_RING_SIZE;
        xsk_cfg.tx_size = TX_RING_SIZE;
        xsk_cfg.xdp_flags = XDP_FLAGS_SKB_MODE;  // SKB mode for compatibility
        xsk_cfg.bind_flags = 0;

        ret = xsk_socket__create(&xsk_, ifname_, 0 /*queue_id*/,
                                  umem_, &rx_ring_, &tx_ring_, &xsk_cfg);
        if (ret < 0) {
            xsk_umem__delete(umem_);
            umem_ = nullptr;
            free(umem_area_);
            umem_area_ = nullptr;
            xdp_ok_ = false;
            return;
        }

        xsk_fd_ = xsk_socket__fd(xsk_);

        // Pre-populate fill ring with frame addresses
        populate_fill_ring();

        xdp_ok_ = true;
    }

    ~xdp_backend() {
        if (xsk_) xsk_socket__delete(xsk_);
        if (umem_) xsk_umem__delete(umem_);
        if (umem_area_) free(umem_area_);
    }

    xdp_backend(const xdp_backend&) = delete;
    xdp_backend& operator=(const xdp_backend&) = delete;

    bool valid() const { return xdp_ok_; }

    bool add_fd(int fd) {
        registered_fds_.insert(fd);
        return true;
    }

    bool remove_fd(int fd) {
        return registered_fds_.erase(fd) > 0;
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

    void post_connect_rearm(int /*fd*/) {} // XDP uses kernel TCP stack

    void submit_connect(int fd, completion_cb cb, void* user_data) {
        // XDP supports TCP via kernel stack passthrough (XDP_PASS).
        // For TCP connect, delegate to standard POSIX connect and use
        // epoll-style readiness tracking on the kernel socket.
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

    /// Flush pending sends via XDP TX ring.
    int flush_sends() {
        int completed = 0;

        auto it = pending_sends_.begin();
        while (it != pending_sends_.end()) {
            auto& op = *it;

            // Pre-check: need a free frame before reserving TX slot
            if (free_frames_.empty()) break;

            // Get a TX slot
            uint32_t tx_idx = 0;
            unsigned int n = xsk_ring_prod__reserve(&tx_ring_, 1, &tx_idx);
            if (n == 0) {
                // TX ring full
                break;
            }

            // Get a free frame (guaranteed available from pre-check)
            uint64_t frame_addr = alloc_frame();

            // Build UDP packet in frame
            auto* frame_ptr = frame_at(frame_addr);
            std::size_t pkt_len = build_udp_frame(
                frame_ptr, FRAME_SIZE, op.buf, op.buf_len, op.dest);

            if (pkt_len == 0) {
                // Payload too large — submit a zero-length frame (NOP) to
                // consume the reserved TX slot, then return frame to pool.
                struct xdp_desc* desc = xsk_ring_prod__tx_desc(&tx_ring_, tx_idx);
                desc->addr = frame_addr;
                desc->len = 0;
                xsk_ring_prod__submit(&tx_ring_, 1);
                // Frame will be reclaimed when TX completion fires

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

            // Fill TX descriptor
            struct xdp_desc* desc = xsk_ring_prod__tx_desc(&tx_ring_, tx_idx);
            desc->addr = frame_addr;
            desc->len = static_cast<uint32_t>(pkt_len);

            xsk_ring_prod__submit(&tx_ring_, 1);

            // Kick the kernel to transmit
            sendto(xsk_fd_, nullptr, 0, MSG_DONTWAIT, nullptr, 0);

            completion c{};
            c.user_data = op.user_data;
            c.type = op_type::send_to;
            c.bytes_transferred = static_cast<ssize_t>(op.buf_len);
            c.error = 0;
            c.remote = op.dest;
            op.cb(c);
            it = pending_sends_.erase(it);
            ++completed;
        }

        // Reclaim completed TX frames
        reclaim_tx_frames();

        return completed;
    }

    /// Poll for RX packets and dispatch completions.
    int poll(int timeout_ms) {
        int dispatched = 0;

        // Use poll() on XSK fd for blocking wait if needed
        if (timeout_ms != 0 && xsk_ring_prod__needs_wakeup(&fill_ring_)) {
            struct pollfd pfd{};
            pfd.fd = xsk_fd_;
            pfd.events = POLLIN;
            ::poll(&pfd, 1, timeout_ms);
        }

        // Receive packets from RX ring
        uint32_t rx_idx = 0;
        unsigned int nb_rx = xsk_ring_cons__peek(&rx_ring_, BATCH_SIZE, &rx_idx);

        for (unsigned int i = 0; i < nb_rx; ++i) {
            const struct xdp_desc* desc = xsk_ring_cons__rx_desc(&rx_ring_,
                                                                  rx_idx + i);
            auto* pkt = frame_at(desc->addr);
            std::size_t pkt_len = desc->len;

            dispatched += handle_rx_packet(pkt, pkt_len);

            // Return frame to fill ring
            free_frame(desc->addr);
        }

        if (nb_rx > 0) {
            xsk_ring_cons__release(&rx_ring_, nb_rx);
            replenish_fill_ring();
        }

        // Handle TCP operations via kernel sockets (XDP_PASS path)
        dispatched += drain_tcp_ops();

        // Handle timers
        dispatched += drain_timers();

        return dispatched;
    }

    bool has_pending() const {
        return !pending_recvs_.empty() || !pending_sends_.empty() ||
               !pending_connects_.empty() || !pending_reads_.empty() ||
               !pending_writes_.empty() || !pending_timers_.empty();
    }

private:
    void populate_fill_ring() {
        uint32_t idx = 0;
        unsigned int n = xsk_ring_prod__reserve(&fill_ring_, NUM_FRAMES / 2, &idx);
        for (unsigned int i = 0; i < n; ++i) {
            *xsk_ring_prod__fill_addr(&fill_ring_, idx + i) =
                static_cast<uint64_t>(i) * FRAME_SIZE;
        }
        xsk_ring_prod__submit(&fill_ring_, n);

        // Track remaining frames as free
        for (int i = static_cast<int>(n); i < NUM_FRAMES; ++i) {
            free_frames_.push_back(static_cast<uint64_t>(i) * FRAME_SIZE);
        }
    }

    uint64_t alloc_frame() {
        if (free_frames_.empty()) return UINT64_MAX;
        uint64_t addr = free_frames_.back();
        free_frames_.pop_back();
        return addr;
    }

    void free_frame(uint64_t addr) {
        free_frames_.push_back(addr);
    }

    uint8_t* frame_at(uint64_t addr) {
        return static_cast<uint8_t*>(umem_area_) + addr;
    }

    void reclaim_tx_frames() {
        uint32_t comp_idx = 0;
        unsigned int n = xsk_ring_cons__peek(&comp_ring_, BATCH_SIZE, &comp_idx);
        for (unsigned int i = 0; i < n; ++i) {
            free_frame(*xsk_ring_cons__comp_addr(&comp_ring_, comp_idx + i));
        }
        if (n > 0) xsk_ring_cons__release(&comp_ring_, n);
    }

    void replenish_fill_ring() {
        uint32_t idx = 0;
        std::size_t avail = free_frames_.size();
        if (avail == 0) return;

        unsigned int n = xsk_ring_prod__reserve(&fill_ring_,
            static_cast<unsigned int>(avail < BATCH_SIZE ? avail : BATCH_SIZE),
            &idx);
        for (unsigned int i = 0; i < n; ++i) {
            *xsk_ring_prod__fill_addr(&fill_ring_, idx + i) = alloc_frame();
        }
        xsk_ring_prod__submit(&fill_ring_, n);
    }

    /// Build a complete UDP/IP/Ethernet frame in the given buffer.
    std::size_t build_udp_frame(uint8_t* frame, std::size_t frame_capacity,
                                const void* payload, std::size_t payload_len,
                                const endpoint& dst) {
        std::size_t hdr_size = sizeof(struct ethhdr) + sizeof(struct iphdr) +
                               sizeof(struct udphdr);
        std::size_t total = hdr_size + payload_len;
        if (total > frame_capacity) return 0;

        // Ethernet header
        auto* eth = reinterpret_cast<struct ethhdr*>(frame);
        std::memset(eth->h_dest, 0xFF, ETH_ALEN);    // broadcast
        std::memset(eth->h_source, 0x00, ETH_ALEN);
        eth->h_proto = htons(ETH_P_IP);

        // IPv4 header
        auto* ip = reinterpret_cast<struct iphdr*>(frame + sizeof(struct ethhdr));
        ip->ihl = 5;
        ip->version = 4;
        ip->tos = 0;
        ip->tot_len = htons(static_cast<uint16_t>(sizeof(struct iphdr) +
                                                    sizeof(struct udphdr) +
                                                    payload_len));
        ip->id = 0;
        ip->frag_off = 0;
        ip->ttl = 64;
        ip->protocol = IPPROTO_UDP;
        ip->check = 0;
        ip->saddr = htonl(INADDR_LOOPBACK);
        ip->daddr = dst.ip;
        // Compute IP checksum
        ip->check = ip_checksum(ip, sizeof(struct iphdr));

        // UDP header
        auto* udp = reinterpret_cast<struct udphdr*>(
            frame + sizeof(struct ethhdr) + sizeof(struct iphdr));
        udp->source = htons(0);  // ephemeral
        udp->dest = dst.port;
        udp->len = htons(static_cast<uint16_t>(sizeof(struct udphdr) + payload_len));
        udp->check = 0;

        // Payload
        std::memcpy(frame + hdr_size, payload, payload_len);

        return total;
    }

    static uint16_t ip_checksum(const void* data, std::size_t len) {
        auto* ptr = static_cast<const uint16_t*>(data);
        uint32_t sum = 0;
        while (len > 1) {
            sum += *ptr++;
            len -= 2;
        }
        if (len == 1) {
            sum += *reinterpret_cast<const uint8_t*>(ptr);
        }
        sum = (sum >> 16) + (sum & 0xFFFF);
        sum += (sum >> 16);
        return static_cast<uint16_t>(~sum);
    }

    /// Parse RX packet and dispatch to matching pending recv.
    int handle_rx_packet(const uint8_t* pkt, std::size_t pkt_len) {
        if (pkt_len < sizeof(struct ethhdr) + sizeof(struct iphdr))
            return 0;

        auto* eth = reinterpret_cast<const struct ethhdr*>(pkt);
        if (ntohs(eth->h_proto) != ETH_P_IP) return 0;

        auto* ip = reinterpret_cast<const struct iphdr*>(
            pkt + sizeof(struct ethhdr));
        if (ip->protocol != IPPROTO_UDP) return 0;

        std::size_t ip_hdr_len = static_cast<std::size_t>(ip->ihl) * 4;
        if (pkt_len < sizeof(struct ethhdr) + ip_hdr_len + sizeof(struct udphdr))
            return 0;

        auto* udp = reinterpret_cast<const struct udphdr*>(
            pkt + sizeof(struct ethhdr) + ip_hdr_len);

        std::size_t payload_off = sizeof(struct ethhdr) + ip_hdr_len +
                                  sizeof(struct udphdr);
        std::size_t udp_payload_len = ntohs(udp->len) - sizeof(struct udphdr);
        if (payload_off + udp_payload_len > pkt_len)
            udp_payload_len = pkt_len - payload_off;

        const uint8_t* payload = pkt + payload_off;

        endpoint src{};
        src.ip = ip->saddr;
        src.port = udp->source;

        // Find matching pending recv
        for (auto it = pending_recvs_.begin(); it != pending_recvs_.end(); ++it) {
            std::size_t copy_len = (udp_payload_len < it->buf_len)
                                    ? udp_payload_len : it->buf_len;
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

        return 0;
    }

    /// Handle TCP operations via kernel path (poll on kernel socket fds).
    int drain_tcp_ops() {
        int completed = 0;

        // Drain pending connects
        auto cit = pending_connects_.begin();
        while (cit != pending_connects_.end()) {
            struct pollfd pfd{};
            pfd.fd = cit->fd;
            pfd.events = POLLOUT;
            int ret = ::poll(&pfd, 1, 0);

            if (ret > 0 && (pfd.revents & POLLOUT)) {
                int err = get_socket_error(cit->fd);
                completion c{};
                c.user_data = cit->user_data;
                c.type = op_type::connect;
                if (err == 0) {
                    c.bytes_transferred = 0;
                    c.error = 0;
                } else {
                    c.bytes_transferred = -1;
                    c.error = err;
                }
                auto cb = cit->cb;
                cit = pending_connects_.erase(cit);
                cb(c);
                ++completed;
            } else if (ret > 0 && (pfd.revents & (POLLERR | POLLHUP))) {
                int err = get_socket_error(cit->fd);
                if (err == 0) err = ECONNREFUSED;
                completion c{};
                c.user_data = cit->user_data;
                c.type = op_type::connect;
                c.bytes_transferred = -1;
                c.error = err;
                auto cb = cit->cb;
                cit = pending_connects_.erase(cit);
                cb(c);
                ++completed;
            } else {
                ++cit;
            }
        }

        // Drain pending TCP reads
        auto rit = pending_reads_.begin();
        while (rit != pending_reads_.end()) {
            ssize_t n = ::recv(rit->fd, rit->buf, rit->buf_len, MSG_DONTWAIT);
            if (n > 0 || n == 0) {
                completion c{};
                c.user_data = rit->user_data;
                c.type = op_type::read;
                c.bytes_transferred = n;
                c.error = 0;
                auto cb = rit->cb;
                rit = pending_reads_.erase(rit);
                cb(c);
                ++completed;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                ++rit;
            } else {
                completion c{};
                c.user_data = rit->user_data;
                c.type = op_type::read;
                c.bytes_transferred = -1;
                c.error = errno;
                auto cb = rit->cb;
                rit = pending_reads_.erase(rit);
                cb(c);
                ++completed;
            }
        }

        // Drain pending TCP writes (partial write tracking)
        auto wit = pending_writes_.begin();
        while (wit != pending_writes_.end()) {
            auto* ptr = static_cast<const uint8_t*>(wit->buf) + wit->bytes_written;
            std::size_t remaining = wit->buf_len - wit->bytes_written;
            ssize_t n = ::send(wit->fd, ptr, remaining, MSG_DONTWAIT | MSG_NOSIGNAL);

            if (n > 0) {
                wit->bytes_written += static_cast<std::size_t>(n);
                if (wit->bytes_written >= wit->buf_len) {
                    completion c{};
                    c.user_data = wit->user_data;
                    c.type = op_type::write;
                    c.bytes_transferred = static_cast<ssize_t>(wit->buf_len);
                    c.error = 0;
                    auto cb = wit->cb;
                    wit = pending_writes_.erase(wit);
                    cb(c);
                    ++completed;
                } else {
                    ++wit;
                }
            } else if (n == 0 || errno == EAGAIN || errno == EWOULDBLOCK) {
                ++wit;
            } else {
                completion c{};
                c.user_data = wit->user_data;
                c.type = op_type::write;
                c.bytes_transferred = -1;
                c.error = errno;
                auto cb = wit->cb;
                wit = pending_writes_.erase(wit);
                cb(c);
                ++completed;
            }
        }

        return completed;
    }

    int drain_timers() {
        int completed = 0;
        auto it = pending_timers_.begin();
        while (it != pending_timers_.end()) {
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

    bool                    xdp_ok_{false};
    int                     max_events_;
    const char*             ifname_{nullptr};
    unsigned int            ifindex_{0};
    int                     xsk_fd_{-1};

    void*                   umem_area_{nullptr};
    std::size_t             umem_size_{0};
    struct xsk_umem*        umem_{nullptr};
    struct xsk_socket*      xsk_{nullptr};

    struct xsk_ring_prod    fill_ring_{};
    struct xsk_ring_cons    comp_ring_{};
    struct xsk_ring_cons    rx_ring_{};
    struct xsk_ring_prod    tx_ring_{};

    std::vector<uint64_t>   free_frames_;

    std::unordered_set<int> registered_fds_;
    std::vector<pending_op> pending_recvs_;
    std::vector<pending_op> pending_sends_;
    std::vector<pending_op> pending_connects_;
    std::vector<pending_op> pending_reads_;
    std::vector<pending_op> pending_writes_;
    std::vector<pending_op> pending_timers_;
};

} // namespace thetis::net::detail
