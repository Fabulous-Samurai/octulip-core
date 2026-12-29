// ============================================================================
// tests/test_work_stealing.cpp — v1.8.0 Work-Stealing regresyon sigortasi
//
// v1.8.0 gecmisi: ChaseLevDeque pop() fantom-bottom duplikasyon bug'i
// (CAS-kayip dalinda bottom = t+1 restore) WCET 3b EXPECT_EQ ile yakalandi
// ve duzeltildi. Timing kapilari benchmark_wcet.cpp'de yasar; DOGRULUK
// regresyonu bu dosyada yasar. Iki yeni test:
//
//   BulkStress_NoDuplication_1M : per-task-id execution sayaci. Her gorev
//                                 TAM 1 kez calismali (0 = kayip, >1 = dup).
//   PingPong_NoDuplication      : tek-gorev submit->wait dongusu — deque'i
//                                 surekli tek elemanli tutar; son-eleman
//                                 CAS yarisi (fantom tetikleyicisi) her
//                                 turda maksimum olasilikla yasanir.
// ============================================================================

#include <gtest/gtest.h>
#include "../core/work_stealing_runtime.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <vector>

using namespace octulip::core;

// ---------------------------------------------------------------------------
// Ortak yardimci: bitis bekleme + timeout (liveness korumasi).
// Askida kalan test, FAIL mesajinda ilerlemeyi gosterir.
// ---------------------------------------------------------------------------
template <typename Pred>
static bool wait_until(Pred&& pred, std::chrono::seconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

// ---------------------------------------------------------------------------
// MEVCUT TEST 1: Yuksek hacim + tam sayim (kayip/dup toplam seviyede yakalanir)
// ---------------------------------------------------------------------------
TEST(WorkStealingValidation, HighThroughputTaskExecution) {
    constexpr uint32_t WORKERS = 8;
    constexpr size_t TOTAL_TASKS = 80000;
    std::atomic<size_t> executed_count{0};

    WorkStealingRuntime runtime(WORKERS);
    runtime.start();

    auto task_fn = [](void* arg, uint32_t) {
        auto* counter = static_cast<std::atomic<size_t>*>(arg);
        counter->fetch_add(1, std::memory_order_release);
    };

    // Bilincli olarak TUM isler worker 0'a gider: sicak inbox + hirsizlik
    // yolu + ring backpressure (80k > 16384 slot) ayni testte taranir.
    for (size_t i = 0; i < TOTAL_TASKS; ++i) {
        OctulipTask task;
        task.fn = task_fn;
        task.arg = &executed_count;
        task.task_id = i;
        runtime.submit(task, 0);
    }

    ASSERT_TRUE(wait_until([&] {
        return executed_count.load(std::memory_order_acquire) >= TOTAL_TASKS;
    }, std::chrono::seconds(10)))
        << "Work-stealing execution timed out! Executed: "
        << executed_count.load(std::memory_order_acquire) << "/" << TOTAL_TASKS;

    runtime.stop();

    // KESIN esitlik: fazla execution = duplikasyon, eksik = kayip.
    EXPECT_EQ(executed_count.load(std::memory_order_acquire), TOTAL_TASKS);
}

// ---------------------------------------------------------------------------
// MEVCUT TEST 2: Hirsizligin gercekten gerceklestiginin kaniti
// ---------------------------------------------------------------------------
TEST(WorkStealingValidation, WorkStealingActuallyOccurs) {
    constexpr uint32_t WORKERS = 8;
    constexpr size_t TOTAL_TASKS = 1000;

    std::atomic<size_t> executed_count{0};
    std::atomic<size_t> steal_count{0};
    std::vector<std::atomic<bool>> worker_executed(WORKERS);
    for (auto& w : worker_executed) w.store(false, std::memory_order_relaxed);

    WorkStealingRuntime runtime(WORKERS);
    runtime.start();

    auto task_fn = [](void* arg, uint32_t worker_id) {
        auto* data = static_cast<
            std::tuple<std::atomic<size_t>*, std::atomic<size_t>*,
                       std::vector<std::atomic<bool>>*>*>(arg);
        auto* exec_cnt     = std::get<0>(*data);
        auto* steal_cnt    = std::get<1>(*data);
        auto* worker_flags = std::get<2>(*data);

        // Worker 0'in kuyrugunda is biriksin diye yapay gecikme:
        // hirsizlar uyanip steal etmeden onceisans verir.
        std::this_thread::sleep_for(std::chrono::milliseconds(1));

        exec_cnt->fetch_add(1, std::memory_order_release);
        worker_flags->at(worker_id).store(true, std::memory_order_release);

        if (worker_id != 0) {
            steal_cnt->fetch_add(1, std::memory_order_release);
        }
    };

    std::tuple<std::atomic<size_t>*, std::atomic<size_t>*,
               std::vector<std::atomic<bool>>*>
        test_data{&executed_count, &steal_count, &worker_executed};

    for (size_t i = 0; i < TOTAL_TASKS; ++i) {
        OctulipTask task;
        task.fn = task_fn;
        task.arg = &test_data;
        task.task_id = i;
        runtime.submit(task, 0);
    }

    ASSERT_TRUE(wait_until([&] {
        return executed_count.load(std::memory_order_acquire) >= TOTAL_TASKS;
    }, std::chrono::seconds(10)))
        << "Work-stealing execution timed out!";

    runtime.stop();

    EXPECT_EQ(executed_count.load(std::memory_order_acquire), TOTAL_TASKS);
    EXPECT_GT(steal_count.load(std::memory_order_acquire), 0) << "Work stealing didn't occur!";

    size_t active_workers = 0;
    for (uint32_t i = 0; i < WORKERS; ++i) {
        if (worker_executed[i].load(std::memory_order_acquire)) {
            active_workers++;
        }
    }
    EXPECT_GE(active_workers, 2) << "Only one worker executed tasks!";
}

// ---------------------------------------------------------------------------
// YENI TEST 3 (v1.8.0): 1M gorev, per-task-id duplikasyon/kayip taramasi.
//
// ChaseLev fantom-bottom fix'inin kalici regresyon sigortasi. Toplam sayac
// tek basina yetmez (kayip + dup birbirini dengeleyebilir); bu test HER
// gorevin execution sayisini ayri ayri dogrular:
//   count == 0  -> kayip gorev
//   count  > 1  -> duplike execution (double-exec)
// ---------------------------------------------------------------------------
TEST(WorkStealingValidation, BulkStress_NoDuplication_1M) {
    constexpr uint32_t WORKERS = 8;
    constexpr size_t TOTAL_TASKS = 1'000'000;

    // Slot: per-task sayac + ortak bitis sayacina gosterge.
    // (arg tek void* oldugu icin ikisini birlikte tasiyoruz.)
    // 16B/slot x 1M = 16MB. Komsu slotlar ayni cache line'i paylasir
    // (false-sharing) — dogruluk testi icinde kabul edilebilir maliyet;
    // perf olcumu benchmark_wcet.cpp'de padding'li yapilir.
    struct Slot {
        std::atomic<uint16_t>  count{0};
        std::atomic<uint64_t>* done;
    };

    std::atomic<uint64_t> done{0};
    std::vector<Slot> slots(TOTAL_TASKS);
    for (auto& s : slots) s.done = &done;

    WorkStealingRuntime runtime(WORKERS);
    runtime.start();

    auto task_fn = [](void* arg, uint32_t) {
        auto* s = static_cast<Slot*>(arg);
        s->count.fetch_add(1, std::memory_order_release);
        s->done->fetch_add(1, std::memory_order_release);
    };

    for (size_t i = 0; i < TOTAL_TASKS; ++i) {
        OctulipTask task;
        task.fn = task_fn;
        task.arg = &slots[i];
        task.task_id = i;
        // Round-robin: tum inbox ring'leri ve tum deque'ler taranir.
        runtime.submit(task, WorkStealingRuntime::kRoundRobin);
    }

    // 1) Ilerleme (kayip gorevde askida kalma): >= yeterli, sonra stop.
    ASSERT_TRUE(wait_until([&] {
        return done.load(std::memory_order_acquire) >= TOTAL_TASKS;
    }, std::chrono::seconds(30)))
        << "Bulk stress timed out! Executed: " << done.load(std::memory_order_acquire)
        << "/" << TOTAL_TASKS;

    // 2) Quiesce: stop() join eder -> tum execution'lar biter.
    //    Dopru siralama: once stop, sonra tarama (yarisi kalmis dup
    //    execution'in sayaclari kirletmemesi icin).
    runtime.stop();

    // 3) KESIN toplam: dup = fazla execution burada gorunur.
    EXPECT_EQ(done.load(std::memory_order_acquire), static_cast<uint64_t>(TOTAL_TASKS))
        << "Toplam execution sayisi submitted gorevden farkli!";

    // 4) Per-task tarama: 0 = kayip, >1 = dup. Ilk 8 anomaliyi raporla.
    size_t lost = 0, duplicated = 0;
    std::vector<size_t> sample_lost, sample_dup;
    for (size_t i = 0; i < TOTAL_TASKS; ++i) {
        const uint16_t c = slots[i].count.load(std::memory_order_acquire);
        if (c == 0) {
            ++lost;
            if (sample_lost.size() < 8) sample_lost.push_back(i);
        } else if (c > 1) {
            ++duplicated;
            if (sample_dup.size() < 8) sample_dup.push_back(i);
        }
    }

    std::printf("\n[WorkStealing] BulkStress 1M: lost=%zu duplicated=%zu "
                "(total_exec=%llu)\n",
                lost, duplicated,
                static_cast<unsigned long long>(done.load(std::memory_order_acquire)));
    if (!sample_lost.empty()) {
        std::printf("  ornek kayip id'ler : ");
        for (const size_t id : sample_lost) std::printf("%zu ", id);
        std::printf("\n");
    }
    if (!sample_dup.empty()) {
        std::printf("  ornek dup id'ler  : ");
        for (const size_t id : sample_dup) std::printf("%zu ", id);
        std::printf("\n");
    }

    EXPECT_EQ(lost, 0u) << "Kayip gorevler var (count==0)!";
    EXPECT_EQ(duplicated, 0u) << "Duplike execution var (count>1)!";
}

// ---------------------------------------------------------------------------
// YENI TEST 4 (v1.8.0): Ping-pong fantom regresyonu.
//
// Tek gorev submit -> tamamlanma bekle -> tekrar. Deque surekli tek
// elemanli kalir: pop()'un son-eleman CAS yarisi (thief ile) HER turda
// yasanir. Fantom-bottom bug'i tam olarak bu desende tetiklenmisti.
// Round-robin hedef: 8 deque'in hepsi tek-eleman durumunda taranir.
// ---------------------------------------------------------------------------
TEST(WorkStealingValidation, PingPong_NoDuplication) {
    constexpr uint32_t WORKERS = 8;
    constexpr uint32_t ROUNDS  = 20000;

    std::atomic<uint64_t> done{0};

    WorkStealingRuntime runtime(WORKERS);
    runtime.start();

    auto task_fn = [](void* arg, uint32_t) {
        static_cast<std::atomic<uint64_t>*>(arg)->fetch_add(
            1, std::memory_order_release);
    };

    for (uint32_t i = 0; i < ROUNDS; ++i) {
        OctulipTask task;
        task.fn = task_fn;
        task.arg = &done;
        task.task_id = i;
        runtime.submit(task, WorkStealingRuntime::kRoundRobin);

        // Bu turun tamamlanmasini bekle (5s timeout). Dup olursa done
        // fazlada ilerler — sonraki turlar yine `<` ile ilerler ve NİHAİ
        // EXPECT_EQ toplam sapmayi yakalar.
    ASSERT_TRUE(wait_until([&] {
        return done.load(std::memory_order_acquire) >= i + 1;
    }, std::chrono::seconds(5)))
            << "Ping-pong round " << i << " stalled at done="
            << done.load(std::memory_order_acquire) << " (kayip gorev?).";
    }

    runtime.stop();

    // KESIN esitlik: tek fazla execution bile burada patlar.
    EXPECT_EQ(done.load(std::memory_order_acquire), static_cast<uint64_t>(ROUNDS));
}

// ---------------------------------------------------------------------------
// Branch coverage: BoundedMpmcRing contract + empty/idle runtime paths.
// ---------------------------------------------------------------------------
TEST(WorkStealingBranches, RingValidationAndEmptyIdle) {
    EXPECT_THROW((BoundedMpmcRing<int>{3}), std::invalid_argument);
    EXPECT_THROW((BoundedMpmcRing<int>{0}), std::invalid_argument);

    BoundedMpmcRing<int> ring(2);
    EXPECT_TRUE(ring.empty());
    int out = 0;
    EXPECT_FALSE(ring.pop(out));
    EXPECT_TRUE(ring.push(1));
    EXPECT_TRUE(ring.push(2));
    EXPECT_FALSE(ring.push(3)); // ring full branch
    EXPECT_FALSE(ring.empty());
    EXPECT_TRUE(ring.pop(out));
    EXPECT_EQ(out, 1);
    EXPECT_TRUE(ring.pop(out));
    EXPECT_EQ(out, 2);
    EXPECT_TRUE(ring.empty());

    // core_map set/clear variants
    WorkStealingRuntime rt(2);
    EXPECT_TRUE(rt.core_map().empty());
    rt.set_core_map(nullptr, 4);
    EXPECT_TRUE(rt.core_map().empty());
    const uint32_t map[] = {0, 1};
    rt.set_core_map(map, 2);
    ASSERT_EQ(rt.core_map().size(), 2u);
    EXPECT_EQ(rt.core_map()[0], 0u);
    rt.set_core_map(map, 0);
    EXPECT_TRUE(rt.core_map().empty());
    rt.set_core_map(nullptr, 0);
    EXPECT_TRUE(rt.core_map().empty());

    // Empty idle runtime: timeout=0 (infinite) and finite timeout both return true.
    EXPECT_TRUE(rt.wait_idle());
    EXPECT_TRUE(rt.wait_idle(1'000'000));

    // Empty stop is a no-op; double stop must be safe.
    rt.stop();
    rt.stop();

    // Zero-worker runtime: start/stop/wait_idle must not touch workers.
    WorkStealingRuntime zero(0);
    zero.start();
    EXPECT_TRUE(zero.wait_idle(1'000'000));
    EXPECT_EQ(zero.get_stats().active_workers, 0u);
    zero.stop();
    zero.stop();
}

// ---------------------------------------------------------------------------
// Branch coverage: submit out-of-range wrap, busy wait_idle timeout, null fn.
// ---------------------------------------------------------------------------
TEST(WorkStealingBranches, BusyWaitIdleTimeoutAndNullTask) {
    // Unstarted runtime rejects submit().
    WorkStealingRuntime busy(2, false, 8, IdlePolicy::Adaptive, false);
    OctulipTask queued{};
    queued.fn = nullptr;
    EXPECT_FALSE(busy.submit(queued, 1))
        << "submit() must return false while runtime is not running";

    // A started runtime executing a blocking task must time out in wait_idle().
    struct BlockCtx {
        std::atomic<bool> started{false};
        std::atomic<bool> release{false};
    } block_ctx;
    OctulipTask blocker{};
    blocker.fn = [](void* arg, uint32_t) {
        auto* ctx = static_cast<BlockCtx*>(arg);
        ctx->started.store(true, std::memory_order_release);
        while (!ctx->release.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    };
    blocker.arg = &block_ctx;
    busy.start();
    EXPECT_TRUE(busy.submit(blocker, 1));
    ASSERT_TRUE(wait_until([&] {
        return block_ctx.started.load(std::memory_order_acquire);
    }, std::chrono::seconds(5)));
    EXPECT_FALSE(busy.wait_idle(5'000'000))
        << "Finite timeout must report false while a task is executing";
    block_ctx.release.store(true, std::memory_order_release);
    EXPECT_TRUE(busy.wait_idle(5'000'000'000ULL));
    busy.stop();

    // Out-of-range submit (not kRoundRobin sentinel) wraps via round-robin.
    WorkStealingRuntime rt(2, false, 8, IdlePolicy::Adaptive, false);
    rt.start();
    constexpr uint32_t kTasks = 64;
    std::atomic<uint32_t> executed{0};
    auto fn = [](void* arg, uint32_t) {
        static_cast<std::atomic<uint32_t>*>(arg)->fetch_add(
            1, std::memory_order_release);
    };
    // First a null-fn task: execute_task's if(task.fn) false branch.
    OctulipTask null_task{};
    null_task.fn = nullptr;
    rt.submit(null_task, 99);
    for (uint32_t i = 0; i < kTasks; ++i) {
        OctulipTask task{};
        task.fn = fn;
        task.arg = &executed;
        task.task_id = i;
        rt.submit(task, 2 + (i % 3));
    }
    ASSERT_TRUE(wait_until([&] {
        return executed.load(std::memory_order_acquire) >= kTasks;
    }, std::chrono::seconds(5)));
    ASSERT_TRUE(wait_until([&] {
        return rt.get_stats().total_tasks_executed >= kTasks + 1u;
    }, std::chrono::seconds(5)));
    rt.stop();
    rt.stop();
    EXPECT_EQ(executed.load(), kTasks);
}

// ---------------------------------------------------------------------------
// Branch coverage: idle policy variants, pin/core_map bounds, backpressure.
// ---------------------------------------------------------------------------
TEST(WorkStealingBranches, IdlePoliciesCoreMapAndBackpressure) {
    const IdlePolicy policies[] = {
        IdlePolicy::Hot, IdlePolicy::Adaptive, IdlePolicy::Eco};
    for (const IdlePolicy policy : policies) {
        std::atomic<uint32_t> executed{0};
        auto fn = [](void* arg, uint32_t) {
            static_cast<std::atomic<uint32_t>*>(arg)->fetch_add(
                1, std::memory_order_release);
        };

        WorkStealingRuntime rt(2, false, 8, policy, false);
        rt.start();
        // Let workers idle long enough to exercise each handle_idle branch
        // (Adaptive grace ramp, Eco yield after 16 spins, Hot fixed pauses).
        std::this_thread::sleep_for(std::chrono::milliseconds(30));

        constexpr uint32_t kTasks = 200;
        for (uint32_t i = 0; i < kTasks; ++i) {
            OctulipTask task{};
            task.fn = fn;
            task.arg = &executed;
            task.task_id = i;
            rt.submit(task, WorkStealingRuntime::kRoundRobin);
        }
        ASSERT_TRUE(wait_until([&] {
            return executed.load(std::memory_order_acquire) >= kTasks;
        }, std::chrono::seconds(5)))
            << "Idle policy run timed out at policy "
            << static_cast<int>(policy);
        rt.stop();
        EXPECT_EQ(executed.load(), kTasks);
    }

    // Pinning with a core map smaller than worker count hits the bounds return.
    {
        std::atomic<uint32_t> executed{0};
        WorkStealingRuntime pinned(2, true, 8, IdlePolicy::Hot, false);
        const uint32_t map[] = {0};
        pinned.set_core_map(map, 1);
        pinned.start();
        OctulipTask task{};
        task.fn = [](void* arg, uint32_t) {
            static_cast<std::atomic<uint32_t>*>(arg)->fetch_add(
                1, std::memory_order_release);
        };
        task.arg = &executed;
        pinned.submit(task, 1);
        ASSERT_TRUE(wait_until([&] {
            return executed.load(std::memory_order_acquire) >= 1u;
        }, std::chrono::seconds(5)));
        pinned.stop();
        EXPECT_EQ(executed.load(), 1u);
    }

    // Pinning without a core map uses worker index directly.
    {
        std::atomic<uint32_t> executed{0};
        WorkStealingRuntime pinned(1, true, 8, IdlePolicy::Hot, false);
        pinned.start();
        OctulipTask task{};
        task.fn = [](void* arg, uint32_t) {
            static_cast<std::atomic<uint32_t>*>(arg)->fetch_add(
                1, std::memory_order_release);
        };
        task.arg = &executed;
        pinned.submit(task, 0);
        ASSERT_TRUE(wait_until([&] {
            return executed.load(std::memory_order_acquire) >= 1u;
        }, std::chrono::seconds(5)));
        pinned.stop();
        EXPECT_EQ(executed.load(), 1u);
    }

    // Tiny inbox + one worker: producer outruns consumer -> push failure,
    // spin (<64) then yield (>=64) backpressure path.
    {
        std::atomic<uint32_t> executed{0};
        WorkStealingRuntime rt(1, false, 2, IdlePolicy::Adaptive, false);
        rt.start();
        constexpr uint32_t kTasks = 500;
        for (uint32_t i = 0; i < kTasks; ++i) {
            OctulipTask task{};
            task.fn = [](void* arg, uint32_t) {
                static_cast<std::atomic<uint32_t>*>(arg)->fetch_add(
                    1, std::memory_order_release);
            };
            task.arg = &executed;
            task.task_id = i;
            rt.submit(task, 0);
        }
        ASSERT_TRUE(wait_until([&] {
            return executed.load(std::memory_order_acquire) >= kTasks;
        }, std::chrono::seconds(10)));
        rt.stop();
        EXPECT_EQ(executed.load(), kTasks);
    }
}
