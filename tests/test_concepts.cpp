/// @file test_concepts.cpp
/// @brief Compile-time verification that all data structures satisfy their concepts.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <thetis/concepts.hpp>

// ── Ring buffers ─────────────────────────────────────────────────────────────
#include <thetis/ring_buffer.hpp>
#include <thetis/ring_buffer_lf.hpp>
#include <thetis/ring_buffer_wf.hpp>
#include <thetis/ring_buffer_spsc.hpp>
#include <thetis/ring_buffer_lf_v2.hpp>
#include <thetis/ring_buffer_wf_v2.hpp>
#include <thetis/ring_buffer_lf_v3.hpp>
#include <thetis/ring_buffer_wf_v3.hpp>
#include <thetis/ring_buffer_v4.hpp>
#include <thetis/ring_buffer_wf_v4.hpp>
#include <thetis/ring_buffer_lrq.hpp>
#include <thetis/ring_buffer_lrq_v2.hpp>
#include <thetis/ring_buffer_lrq_wf.hpp>

static_assert(thetis::RingBuffer<thetis::ring_buffer<int, 64>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_lf<int, 64>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_wf<int, 64>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_spsc<int, 64>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_lf_v2<int, 64>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_wf_v2<int, 64>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_lf_v3<int, 64>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_wf_v3<int, 64>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_v4<int, 64>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_wf_v4<int, 64>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_lrq<int>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_lrq_v2<int>>);
static_assert(thetis::RingBuffer<thetis::ring_buffer_lrq_wf<int>>);

// ── Dense hashmaps ──────────────────────────────────────────────────────────
#include <thetis/dense_hashmap.hpp>
#include <thetis/dense_hashmap_lf.hpp>
#include <thetis/dense_hashmap_wf.hpp>
#include <thetis/dense_hashmap_wf_v2.hpp>
#include <thetis/dense_hashmap_wf_v3.hpp>
#include <thetis/dense_hashmap_v4.hpp>
#include <thetis/dense_hashmap_wf_v4.hpp>
#include <thetis/dense_hashmap_v5.hpp>
#include <thetis/dense_hashmap_v6.hpp>
#include <thetis/dense_hashmap_wf_v6.hpp>

static_assert(thetis::Hashmap<thetis::dense_hashmap<int, int, 64>>);
static_assert(thetis::Hashmap<thetis::dense_hashmap_lf<int, int, 64>>);
static_assert(thetis::Hashmap<thetis::dense_hashmap_wf<int, int, 64>>);
static_assert(thetis::Hashmap<thetis::dense_hashmap_wf_v2<int, int, 64>>);
static_assert(thetis::Hashmap<thetis::dense_hashmap_wf_v3<int, int, 64>>);
static_assert(thetis::Hashmap<thetis::dense_hashmap_v4<int, int, 64>>);
static_assert(thetis::Hashmap<thetis::dense_hashmap_wf_v4<int, int, 64>>);
static_assert(thetis::Hashmap<thetis::dense_hashmap_v5<int, int>>);
static_assert(thetis::Hashmap<thetis::dense_hashmap_v6<int, int>>);
static_assert(thetis::Hashmap<thetis::dense_hashmap_wf_v6<int, int>>);

// ── Ordered dicts ───────────────────────────────────────────────────────────
#include <thetis/ordered_dict.hpp>
#include <thetis/ordered_dict_lf.hpp>
#include <thetis/ordered_dict_wf.hpp>
#include <thetis/ordered_dict_wf_v2.hpp>
#include <thetis/ordered_dict_wf_v3.hpp>
#include <thetis/ordered_dict_lf_v2.hpp>

static_assert(thetis::OrderedDict<thetis::ordered_dict<int, int>>);
static_assert(thetis::OrderedDict<thetis::ordered_dict_lf<int, int>>);
static_assert(thetis::OrderedDict<thetis::ordered_dict_wf<int, int>>);
static_assert(thetis::OrderedDict<thetis::ordered_dict_wf_v2<int, int>>);
static_assert(thetis::OrderedDict<thetis::ordered_dict_wf_v3<int, int>>);
static_assert(thetis::OrderedDict<thetis::ordered_dict_lf_v2<int, int>>);

// ── Stacks ──────────────────────────────────────────────────────────────────
#include <thetis/stack.hpp>
#include <thetis/stack_lf.hpp>
#include <thetis/stack_wf.hpp>

static_assert(thetis::Stack<thetis::stack<int>>);
static_assert(thetis::Stack<thetis::stack_lf<int>>);
static_assert(thetis::Stack<thetis::stack_wf<int>>);

// ── Priority queues ─────────────────────────────────────────────────────────
#include <thetis/priority_queue.hpp>
#include <thetis/priority_queue_lf.hpp>
#include <thetis/priority_queue_wf.hpp>

static_assert(thetis::PriorityQueue<thetis::priority_queue<int, int>>);
static_assert(thetis::PriorityQueue<thetis::priority_queue_lf<int, int>>);
static_assert(thetis::PriorityQueue<thetis::priority_queue_wf<int, int>>);

// ── Element concepts ────────────────────────────────────────────────────────

static_assert(thetis::AtomicElement<int>);
static_assert(thetis::AtomicElement<uint32_t>);
static_assert(!thetis::AtomicElement<std::string>);  // not trivially copyable

static_assert(thetis::QueueElement<int>);
static_assert(thetis::QueueElement<std::string>);  // nothrow move
struct throwing_move {
    throwing_move(throwing_move&&) {}  // may throw
    throwing_move& operator=(throwing_move&&) { return *this; }  // may throw
};
static_assert(!thetis::QueueElement<throwing_move>);

// ── Negative tests (must NOT satisfy concepts) ──────────────────────────────

static_assert(!thetis::RingBuffer<std::vector<int>>);
static_assert(!thetis::Hashmap<std::vector<int>>);
static_assert(!thetis::Stack<std::vector<int>>);

// ── Runtime test (just to have at least one doctest case) ───────────────────

TEST_CASE("concepts: all static_asserts passed") {
    CHECK(true);
}
