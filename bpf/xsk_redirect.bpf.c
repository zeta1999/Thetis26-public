// SPDX-License-Identifier: GPL-2.0
/// @file xsk_redirect.bpf.c
/// @brief XDP BPF program for AF_XDP socket redirection.
///
/// This program is attached to a network interface via the XDP hook.
/// It redirects incoming packets to an AF_XDP socket (XSK) for
/// userspace processing. Packets not matching the XSK map entry
/// are passed to the kernel stack via XDP_PASS.
///
/// Build:
///   clang -O2 -g -target bpf -c xsk_redirect.bpf.c -o xsk_redirect.bpf.o

#include <linux/bpf.h>
#include <bpf/bpf_helpers.h>

/// XSKMAP — kernel routes packets to AF_XDP sockets indexed by RX queue.
struct {
    __uint(type, BPF_MAP_TYPE_XSKMAP);
    __uint(max_entries, 64);
    __type(key, __u32);
    __type(value, __u32);
} xsks_map SEC(".maps");

/// Per-queue packet counter for observability.
struct {
    __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
    __uint(max_entries, 64);
    __type(key, __u32);
    __type(value, __u64);
} rx_cnt SEC(".maps");

SEC("xdp")
int xsk_redirect_prog(struct xdp_md *ctx)
{
    __u32 index = ctx->rx_queue_index;

    // Update per-queue counter
    __u64 *count = bpf_map_lookup_elem(&rx_cnt, &index);
    if (count)
        (*count)++;

    // Redirect to XSK if a socket is registered for this queue.
    // If no XSK is registered (bpf_redirect_map returns XDP_ABORTED on miss),
    // fall through to XDP_PASS to let the kernel stack handle the packet.
    // This is critical for multicast: the kernel needs to see IGMP joins.
    if (bpf_map_lookup_elem(&xsks_map, &index))
        return bpf_redirect_map(&xsks_map, index, XDP_PASS);

    return XDP_PASS;
}

char _license[] SEC("license") = "GPL";
