// Standalone external consumer smoke test for Octulip::octulip_core.
// Verifies header-only / FetchContent / installed package integration without
// DuckDB, SQLite3, Highway, or GTest dependencies.

#include "backend/memory_os.hpp"
#include "core/work_stealing_runtime.h"
#include "include/config.hpp"
#include "include/ipc/shm_seqlock_channel.hpp"
#include "include/payload.hpp"
#include "include/petal_slab_view.hpp"
#include "include/telemetry/seqlock.hpp"
#include "supervisor/memory_supervisor.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>

namespace {

struct TelemetrySample {
    std::uint64_t seq{0};
    double        value{0.0};
    std::uint32_t sensor_id{0};
    std::uint32_t flags{0};
};

struct ImuSnapshot {
    std::uint64_t tick{0};
    double        accel_x{0.0};
    double        accel_y{0.0};
    double        accel_z{0.0};
    std::uint32_t status{0};
    std::uint32_t reserved{0};
};

struct TaskContext {
    std::atomic<std::uint64_t> sum{0};
    std::atomic<std::uint32_t> completed{0};
};

void accumulate_task(void* arg, std::uint32_t /*worker_id*/) noexcept {
    auto* ctx{static_cast<TaskContext*>(arg)};
    const auto idx{ctx->completed.fetch_add(1u, std::memory_order_acq_rel) + 1u};
    ctx->sum.fetch_add(static_cast<std::uint64_t>(idx), std::memory_order_acq_rel);
}

[[nodiscard]] bool check(bool condition, const char* message) noexcept {
    if (!condition) {
        std::fprintf(stderr, "[consumer_smoke] FAIL: %s\n", message);
        return false;
    }
    return true;
}

[[nodiscard]] bool test_arena_supervisor_and_slab() noexcept {
    constexpr std::size_t kBanksPerPool{4};
    constexpr std::size_t kTotalBanks{
        (octulip::core::POOL_COUNT * octulip::core::PETALS_PER_POOL) +
        (octulip::core::POOL_COUNT * kBanksPerPool)
    };
    constexpr std::size_t kArenaBytes{kTotalBanks * sizeof(octulip::core::BankPayload)};

    octulip::backend::PinnedMemoryArena arena{};
    if (!check(arena.allocate(kArenaBytes), "PinnedMemoryArena::allocate")) return false;
    if (!check(arena.is_valid() && arena.data() != nullptr, "PinnedMemoryArena valid data")) return false;
    if (!check(arena.size() >= kArenaBytes, "PinnedMemoryArena size >= kArenaBytes")) return false;

    octulip::supervisor::OctahedralMemorySupervisor supervisor{};
    if (!check(supervisor.initialize_in_arena(arena.data(), arena.size(), kBanksPerPool),
               "OctahedralMemorySupervisor::initialize_in_arena")) {
        return false;
    }
    if (!check(supervisor.is_arena_backed(), "supervisor.is_arena_backed()")) return false;

    // 1) Basic feed -> grain -> harvest round-trip on pool 0.
    constexpr std::uint8_t kRawPool{0};
    constexpr std::uint64_t kMagicTag{0x4F4354554C4950ULL};
    constexpr std::uint32_t kExpectedWord{0xCAFEBABEu};

    auto* feed_bank{supervisor.grant_feed_slot(kRawPool)};
    if (!check(feed_bank != nullptr, "grant_feed_slot(pool 0)")) return false;
    feed_bank->header.tag = kMagicTag;
    std::memcpy(feed_bank->data, &kExpectedWord, sizeof(kExpectedWord));
    if (!check(supervisor.commit_feed(kRawPool, feed_bank, sizeof(kExpectedWord)),
               "commit_feed(pool 0)")) {
        return false;
    }

    auto* grain_bank{supervisor.grant_grain_slot(kRawPool)};
    if (!check(grain_bank != nullptr, "grant_grain_slot(pool 0)")) return false;
    std::uint32_t read_word{0};
    std::memcpy(&read_word, grain_bank->data, sizeof(read_word));
    if (!check(read_word == kExpectedWord && grain_bank->header.tag == kMagicTag,
               "grain payload/tag integrity")) {
        return false;
    }
    if (!check(supervisor.commit_grain(kRawPool, grain_bank), "commit_grain(pool 0)")) return false;

    auto* harvest_bank{supervisor.grant_harvest_slot(kRawPool)};
    if (!check(harvest_bank != nullptr, "grant_harvest_slot(pool 0)")) return false;
    if (!check(supervisor.release_harvest_slot(kRawPool, harvest_bank),
               "release_harvest_slot(pool 0)")) {
        return false;
    }

    // 2) PetalSlabView<TelemetrySample> zero-fragmentation batching on pool 1.
    constexpr std::uint8_t kSlabPool{1};
    auto* slab_feed{supervisor.grant_feed_slot(kSlabPool)};
    if (!check(slab_feed != nullptr, "grant_feed_slot(pool 1)")) return false;

    octulip::core::PetalSlabView<TelemetrySample> writer_view{*slab_feed};
    writer_view.reset();
    if (!check(writer_view.empty(), "PetalSlabView initially empty")) return false;

    const TelemetrySample first{1ULL, 1.5, 10u, 0x01u};
    if (!check(writer_view.try_push(first), "PetalSlabView::try_push")) return false;

    const std::array<TelemetrySample, 2> bulk{{
        {2ULL, 2.5, 11u, 0x02u},
        {3ULL, 3.5, 12u, 0x04u}
    }};
    if (!check(writer_view.push_bulk(bulk) == 2u, "PetalSlabView::push_bulk")) return false;
    if (!check(writer_view.size() == 3u && writer_view.utilization() > 0.0,
               "PetalSlabView size & utilization")) {
        return false;
    }
    if (!check(supervisor.commit_feed(kSlabPool, slab_feed, slab_feed->header.payload_bytes),
               "commit_feed(pool 1)")) {
        return false;
    }

    auto* slab_grain{supervisor.grant_grain_slot(kSlabPool)};
    if (!check(slab_grain != nullptr, "grant_grain_slot(pool 1)")) return false;
    octulip::core::PetalSlabView<TelemetrySample> grain_view{*slab_grain};
    auto mut_span{grain_view.mutable_span()};
    if (!check(mut_span.size() == 3u, "PetalSlabView::mutable_span size")) return false;
    for (auto& sample : mut_span) {
        sample.value += 10.0;
    }
    if (!check(supervisor.commit_grain(kSlabPool, slab_grain), "commit_grain(pool 1)")) return false;

    auto* slab_harvest{supervisor.grant_harvest_slot(kSlabPool)};
    if (!check(slab_harvest != nullptr, "grant_harvest_slot(pool 1)")) return false;
    const octulip::core::PetalSlabView<TelemetrySample> reader_view{*slab_harvest};
    const auto out_span{reader_view.span()};
    if (!check(out_span.size() == 3u &&
               out_span[0].seq == 1ULL && out_span[0].value == 11.5 &&
               out_span[2].seq == 3ULL && out_span[2].value == 13.5,
               "PetalSlabView harvested span values")) {
        return false;
    }
    if (!check(supervisor.release_harvest_slot(kSlabPool, slab_harvest),
               "release_harvest_slot(pool 1)")) {
        return false;
    }

    supervisor.reset();
    arena.emergency_release();
    return true;
}

[[nodiscard]] bool test_work_stealing_runtime() noexcept {
    constexpr std::uint32_t kWorkers{2u};
    constexpr std::size_t   kInboxCap{64u};
    constexpr std::uint32_t kTaskCount{64u};

    octulip::core::WorkStealingRuntime runtime{
        kWorkers,
        false,
        kInboxCap,
        octulip::core::IdlePolicy::Eco,
        false
    };
    runtime.start();
    if (!check(runtime.is_running(), "WorkStealingRuntime::is_running after start")) return false;

    TaskContext ctx{};
    for (std::uint32_t i{0}; i < kTaskCount; ++i) {
        const octulip::core::OctulipTask task{
            &accumulate_task,
            &ctx,
            static_cast<std::size_t>(i)
        };
        if (!check(runtime.submit(task), "WorkStealingRuntime::submit")) {
            runtime.stop();
            return false;
        }
    }

    constexpr std::uint64_t kFiveSecondsNs{5'000'000'000ULL};
    if (!check(runtime.wait_idle(kFiveSecondsNs), "WorkStealingRuntime::wait_idle")) {
        runtime.stop();
        return false;
    }

    runtime.stop();
    if (!check(!runtime.is_running(), "WorkStealingRuntime::is_running after stop")) return false;

    constexpr std::uint64_t kExpectedSum{
        (static_cast<std::uint64_t>(kTaskCount) * (static_cast<std::uint64_t>(kTaskCount) + 1ULL)) / 2ULL
    };
    const auto stats{runtime.get_stats()};
    return check(ctx.completed.load(std::memory_order_acquire) == kTaskCount,
                 "WorkStealingRuntime completed count") &&
           check(ctx.sum.load(std::memory_order_acquire) == kExpectedSum,
                 "WorkStealingRuntime accumulated sum") &&
           check(stats.total_tasks_executed == kTaskCount,
                 "WorkStealingRuntime stats total_tasks_executed");
}

[[nodiscard]] bool test_seqlock_and_shm_channel() noexcept {
    // 1) In-process Seqlock<ImuSnapshot> with concurrent reader consistency check.
    octulip::telemetry::Seqlock<ImuSnapshot> seqlock{
        ImuSnapshot{1ULL, 1.0, 2.0, 3.0, 1u, 0u}
    };
    ImuSnapshot snap{};
    if (!check(seqlock.try_read(snap) && snap.tick == 1ULL && snap.accel_z == 3.0,
               "Seqlock initial try_read")) {
        return false;
    }

    constexpr std::uint64_t kUpdates{200ULL};
    std::atomic<bool> torn_detected{false};
    std::atomic<bool> writer_done{false};

    {
        std::jthread reader{[&seqlock, &torn_detected, &writer_done]() noexcept {
            ImuSnapshot local{};
            while (!writer_done.load(std::memory_order_acquire)) {
                if (seqlock.try_read(local)) {
                    const auto expected{static_cast<double>(local.tick)};
                    if (local.accel_x != expected ||
                        local.accel_y != (expected * 2.0) ||
                        local.accel_z != (expected * 3.0) ||
                        local.status != static_cast<std::uint32_t>(local.tick & 0xFFFFULL)) {
                        torn_detected.store(true, std::memory_order_release);
                        return;
                    }
                }
            }
        }};

        for (std::uint64_t t{2ULL}; t <= kUpdates; ++t) {
            const auto d{static_cast<double>(t)};
            seqlock.publish(ImuSnapshot{
                t, d, d * 2.0, d * 3.0, static_cast<std::uint32_t>(t & 0xFFFFULL), 0u
            });
        }
        writer_done.store(true, std::memory_order_release);
    }

    if (!check(!torn_detected.load(std::memory_order_acquire), "Seqlock zero torn reads")) {
        return false;
    }
    const auto final_local{seqlock.read()};
    if (!check(final_local.tick == kUpdates &&
               final_local.accel_x == static_cast<double>(kUpdates),
               "Seqlock final read")) {
        return false;
    }

    // 2) Cross-process ShmSeqlockChannel<ImuSnapshot> (create + attach_readonly).
    const auto now_ns{
        static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count())
    };
    const auto tid_hash{
        static_cast<std::uint64_t>(
            std::hash<std::thread::id>{}(std::this_thread::get_id()))
    };
    const std::string shm_name{
        "oct_smoke_" + std::to_string(now_ns ^ tid_hash)
    };

    octulip::ipc::ShmSeqlockChannel<ImuSnapshot> producer{};
    if (!check(producer.create(shm_name, true), "ShmSeqlockChannel::create")) return false;

    octulip::ipc::ShmSeqlockChannel<ImuSnapshot> subscriber{};
    if (!check(subscriber.attach_readonly(shm_name), "ShmSeqlockChannel::attach_readonly")) {
        producer.close();
        return false;
    }

    if (!check(producer.is_open() && subscriber.is_open() && subscriber.arena().is_readonly(),
               "ShmSeqlockChannel open & readonly state")) {
        subscriber.close();
        producer.close();
        return false;
    }

    const ImuSnapshot s1{42ULL, 0.25, -0.5, 9.81, 0xAAu, 0u};
    producer.publish(s1);

    ImuSnapshot out1{};
    if (!check(subscriber.try_read_bounded(out1, 1024u) &&
               out1.tick == 42ULL && out1.accel_z == 9.81 && out1.status == 0xAAu,
               "ShmSeqlockChannel try_read_bounded")) {
        subscriber.close();
        producer.close();
        return false;
    }

    const ImuSnapshot s2{99ULL, 1.25, 2.5, 19.62, 0xBBu, 0u};
    producer.publish(s2);
    const auto out2{subscriber.read()};
    if (!check(out2.tick == 99ULL && out2.accel_x == 1.25 && out2.status == 0xBBu &&
               subscriber.sequence() >= 4ULL,
               "ShmSeqlockChannel read & sequence")) {
        subscriber.close();
        producer.close();
        return false;
    }

    subscriber.close();
    producer.close();
    return true;
}

} // namespace

int main() {
    const bool ok_arena{test_arena_supervisor_and_slab()};
    const bool ok_rt{test_work_stealing_runtime()};
    const bool ok_seq{test_seqlock_and_shm_channel()};

    if (!(ok_arena && ok_rt && ok_seq)) {
        return 1;
    }

    std::puts("[consumer_smoke] ALL CHECKS PASSED");
    return 0;
}
