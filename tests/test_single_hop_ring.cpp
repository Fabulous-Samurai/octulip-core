#include "include/telemetry/octulip_telemetry_abi.h"
#include "include/telemetry/single_hop_ring.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <thread>
#include <type_traits>

namespace {

using octulip::telemetry::SingleHopRing;

TEST(SingleHopRingTest, EdgeCapacities) {
    SingleHopRing<std::uint64_t> zero_ring(0);
    EXPECT_EQ(zero_ring.capacity(), 0u);
    EXPECT_FALSE(zero_ring.push(42));
    std::uint64_t out = 0;
    EXPECT_FALSE(zero_ring.pop(out));

    SingleHopRing<std::uint64_t> max_ring(std::numeric_limits<std::size_t>::max());
    EXPECT_EQ(max_ring.capacity(), 0u);
    EXPECT_FALSE(max_ring.push(99));
    EXPECT_FALSE(max_ring.pop(out));

    constexpr std::size_t kOverflow =
        (std::size_t{1} << (std::numeric_limits<std::size_t>::digits - 1)) + 1;
    SingleHopRing<std::uint64_t> overflow_ring(kOverflow);
    EXPECT_EQ(overflow_ring.capacity(), 0u);
    EXPECT_FALSE(overflow_ring.push(1));
    EXPECT_FALSE(overflow_ring.pop(out));

    constexpr std::size_t kByteOverflow =
        (std::size_t{1} << (std::numeric_limits<std::size_t>::digits - 1));
    SingleHopRing<std::uint64_t> byte_overflow_ring(kByteOverflow);
    EXPECT_EQ(byte_overflow_ring.capacity(), 0u);
    EXPECT_FALSE(byte_overflow_ring.push(1));
    EXPECT_FALSE(byte_overflow_ring.pop(out));

    SingleHopRing<std::uint64_t> pow2_ring(3);
    EXPECT_EQ(pow2_ring.capacity(), 4u);
    EXPECT_TRUE(pow2_ring.push(10));
    EXPECT_TRUE(pow2_ring.push(20));
    EXPECT_TRUE(pow2_ring.push(30));
    EXPECT_TRUE(pow2_ring.push(40));
    EXPECT_FALSE(pow2_ring.push(50));
    EXPECT_TRUE(pow2_ring.pop(out));
    EXPECT_EQ(out, 10u);
}

TEST(SingleHopRingTest, TelemetrySnapshot56BAbi) {
    static_assert(sizeof(OctulipTelemetrySnapshot) == 56);
    static_assert(alignof(OctulipTelemetrySnapshot) == 8);
    static_assert(std::is_trivially_copyable_v<OctulipTelemetrySnapshot>);

    SingleHopRing<OctulipTelemetrySnapshot> ring(8);
    EXPECT_EQ(ring.capacity(), 8u);

    OctulipTelemetrySnapshot in{};
    in.epoch_id = 77ULL;
    in.orders_processed = 123456ULL;
    in.petal_slab_utilization_pct = 42.5;
    in.buffer_shield_hwm_pct = 86.25;
    in.lob_throughput_m_ord_s = 12.75;
    in.latency_p99_9_ns = 185.0;
    in.lob_mode = 1U;
    in.shield_active = 1U;

    ASSERT_TRUE(ring.push(in));

    OctulipTelemetrySnapshot out{};
    ASSERT_TRUE(ring.pop(out));
    EXPECT_EQ(out.epoch_id, in.epoch_id);
    EXPECT_EQ(out.orders_processed, in.orders_processed);
    EXPECT_DOUBLE_EQ(out.petal_slab_utilization_pct, in.petal_slab_utilization_pct);
    EXPECT_DOUBLE_EQ(out.buffer_shield_hwm_pct, in.buffer_shield_hwm_pct);
    EXPECT_DOUBLE_EQ(out.lob_throughput_m_ord_s, in.lob_throughput_m_ord_s);
    EXPECT_DOUBLE_EQ(out.latency_p99_9_ns, in.latency_p99_9_ns);
    EXPECT_EQ(out.lob_mode, in.lob_mode);
    EXPECT_EQ(out.shield_active, in.shield_active);
}

TEST(SingleHopRingTest, BackpressureAndWrapAround) {
    SingleHopRing<std::uint64_t> ring(1);
    EXPECT_EQ(ring.capacity(), 1u);

    std::uint64_t out = 0;
    EXPECT_FALSE(ring.pop(out));
    for (std::uint64_t i = 1; i <= 32; ++i) {
        ASSERT_TRUE(ring.push(i));
        EXPECT_FALSE(ring.push(i + 1000));
        ASSERT_TRUE(ring.pop(out));
        EXPECT_EQ(out, i);
        EXPECT_FALSE(ring.pop(out));
    }

    SingleHopRing<std::uint64_t> ring4(4);
    ASSERT_EQ(ring4.capacity(), 4u);
    for (std::uint64_t gen = 0; gen < 10; ++gen) {
        const std::uint64_t base = gen * 100;
        for (std::uint64_t i = 0; i < 4; ++i) {
            ASSERT_TRUE(ring4.push(base + i));
        }
        EXPECT_FALSE(ring4.push(base + 99));
        for (std::uint64_t i = 0; i < 4; ++i) {
            ASSERT_TRUE(ring4.pop(out));
            EXPECT_EQ(out, base + i);
        }
        EXPECT_FALSE(ring4.pop(out));
    }
}

TEST(SingleHopRingTest, ConcurrentFifoWrapAround) {
    constexpr std::uint64_t kCount = 100'000ULL;
    SingleHopRing<OctulipTelemetrySnapshot> ring(16);
    ASSERT_EQ(ring.capacity(), 16u);

    std::atomic<bool> start{false};

    std::jthread producer([&]() {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        for (std::uint64_t i = 1; i <= kCount; ++i) {
            OctulipTelemetrySnapshot s{};
            s.epoch_id = i;
            s.orders_processed = i * 3ULL;
            s.petal_slab_utilization_pct = static_cast<double>(i % 100ULL);
            s.buffer_shield_hwm_pct = static_cast<double>((i * 7ULL) % 100ULL);
            s.lob_throughput_m_ord_s = static_cast<double>(i) * 0.25;
            s.latency_p99_9_ns = static_cast<double>(i % 512ULL);
            s.lob_mode = static_cast<std::uint32_t>(i & 1ULL);
            s.shield_active = static_cast<std::uint32_t>((i >> 1U) & 1ULL);
            while (!ring.push(s)) {
                std::this_thread::yield();
            }
        }
    });

    std::jthread consumer([&]() {
        while (!start.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        OctulipTelemetrySnapshot s{};
        for (std::uint64_t i = 1; i <= kCount; ++i) {
            while (!ring.pop(s)) {
                std::this_thread::yield();
            }
            ASSERT_EQ(s.epoch_id, i);
            ASSERT_EQ(s.orders_processed, i * 3ULL);
            ASSERT_DOUBLE_EQ(s.petal_slab_utilization_pct, static_cast<double>(i % 100ULL));
            ASSERT_DOUBLE_EQ(s.buffer_shield_hwm_pct, static_cast<double>((i * 7ULL) % 100ULL));
            ASSERT_DOUBLE_EQ(s.lob_throughput_m_ord_s, static_cast<double>(i) * 0.25);
            ASSERT_DOUBLE_EQ(s.latency_p99_9_ns, static_cast<double>(i % 512ULL));
            ASSERT_EQ(s.lob_mode, static_cast<std::uint32_t>(i & 1ULL));
            ASSERT_EQ(s.shield_active, static_cast<std::uint32_t>((i >> 1U) & 1ULL));
        }
    });

    start.store(true, std::memory_order_release);
    producer.join();
    consumer.join();

    OctulipTelemetrySnapshot extra{};
    EXPECT_FALSE(ring.pop(extra));
}

} // namespace
