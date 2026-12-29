#include "include/ipc/shm_arena.hpp"
#include "include/ipc/shm_seqlock_channel.hpp"
#include "include/ipc/shm_spsc_channel.hpp"
#include "include/telemetry/octulip_telemetry_abi.h"
#include "core/chase_lev_deque.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using octulip::ipc::ShmArena;
using octulip::ipc::ShmMode;
using octulip::ipc::ShmSeqlockChannel;
using octulip::ipc::ShmSpscChannel;

struct alignas(64) Msg64 {
    uint64_t seq;
    uint64_t tag;
    uint64_t payload[6];
};
static_assert(sizeof(Msg64) == 64);

std::string g_self_exe;

std::string unique_shm_name(const char* prefix) {
    static std::atomic<uint64_t> counter{0};
    const uint64_t id = counter.fetch_add(1, std::memory_order_relaxed);
#if defined(_WIN32)
    const uint64_t pid = static_cast<uint64_t>(GetCurrentProcessId());
#else
    const uint64_t pid = static_cast<uint64_t>(getpid());
#endif
    return std::string(prefix) + "_" + std::to_string(pid) + "_" + std::to_string(id);
}

int spawn_child_self(const std::string& flag, const std::string& shm_name) {
#if defined(_WIN32)
    std::string cmd = "\"" + g_self_exe + "\" " + flag + " " + shm_name;
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<char> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back('\0');
    if (!CreateProcessA(g_self_exe.c_str(), mutable_cmd.data(),
                        nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) {
        return -1;
    }
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(exit_code);
#else
    const pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        char* const argv[] = {
            const_cast<char*>(g_self_exe.c_str()),
            const_cast<char*>(flag.c_str()),
            const_cast<char*>(shm_name.c_str()),
            nullptr
        };
        execv(g_self_exe.c_str(), argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

int child_read_seqlock(const char* name) {
    ShmSeqlockChannel<OctulipTelemetrySnapshot> sub;
    if (!sub.attach_readonly(name)) return 2;
    if (!sub.arena().is_readonly()) return 3;

    uint64_t seen = 0;
    OctulipTelemetrySnapshot snap{};
    for (int spins = 0; spins < 5'000'000; ++spins) {
        if (sub.try_read(snap)) {
            if (snap.orders_processed != snap.epoch_id * 7ULL) return 4;
            if (snap.epoch_id > seen) seen = snap.epoch_id;
            if (snap.epoch_id == 10000ULL) return 0;
        }
    }
    return (seen > 0) ? 0 : 5;
}

int child_consume_spsc(const char* name) {
    ShmSpscChannel<Msg64, 1024> ch;
    if (!ch.attach(name)) return 2;
    constexpr uint64_t kCount = 50000;
    uint64_t expected = 1;
    Msg64 msg{};
    while (expected <= kCount) {
        if (ch.try_pop(msg)) {
            if (msg.seq != expected || msg.tag != expected * 13ULL) return 3;
            ++expected;
        }
    }
    return 0;
}

} // namespace

TEST(ShmIpc, ArenaLayoutHashAndHeartbeat) {
    const std::string name = unique_shm_name("oct_arena");
    ShmArena owner;
    ASSERT_TRUE(owner.open(name, 256, 0xCAFEBABE12345678ULL, ShmMode::OwnerCreate));
    owner.mark_ready();
    owner.touch_heartbeat(1'000'000ULL);

    ShmArena bad_hash;
    EXPECT_FALSE(bad_hash.open(name, 256, 0xDEADBEEFDEADBEEFULL, ShmMode::AttachReadOnly));

    ShmArena reader;
    ASSERT_TRUE(reader.open(name, 256, 0xCAFEBABE12345678ULL, ShmMode::AttachReadOnly));
    EXPECT_TRUE(reader.is_readonly());
    EXPECT_EQ(reader.payload_data(), nullptr);
    EXPECT_TRUE(reader.is_owner_alive(1'000'500ULL, 10'000ULL));
    EXPECT_TRUE(reader.is_owner_alive(999'900ULL, 10'000ULL)); // slight clock skew
    EXPECT_FALSE(reader.is_owner_alive(2'000'000ULL, 10'000ULL));
}

TEST(ShmIpc, OwnerCreateCollisionRejected) {
    const std::string name = unique_shm_name("oct_arena_dup");
    ShmArena first;
    ASSERT_TRUE(first.open(name, 256, 0xCAFEBABE12345678ULL, ShmMode::OwnerCreate));
    first.mark_ready();

    ShmArena duplicate;
    EXPECT_FALSE(duplicate.open(name, 256, 0xCAFEBABE12345678ULL, ShmMode::OwnerCreate));
    EXPECT_FALSE(duplicate.is_open());
}

TEST(ShmIpc, SeqlockUnopenedGuardsAndBoundedRead) {
    ShmSeqlockChannel<OctulipTelemetrySnapshot> unopened;
    OctulipTelemetrySnapshot out{};
    EXPECT_FALSE(unopened.try_read_bounded(out, 4));
    EXPECT_EQ(unopened.read().epoch_id, 0ULL);

    const std::string name = unique_shm_name("oct_seqlock_bnd");
    ShmSeqlockChannel<OctulipTelemetrySnapshot> pub;
    ASSERT_TRUE(pub.create(name));
    OctulipTelemetrySnapshot s{};
    s.epoch_id = 42ULL;
    pub.publish(s);
    ASSERT_TRUE(pub.try_read_bounded(out, 16));
    EXPECT_EQ(out.epoch_id, 42ULL);
}

TEST(ShmIpc, SeqlockChannelReadOnlyInProcess) {
    const std::string name = unique_shm_name("oct_seqlock");
    ShmSeqlockChannel<OctulipTelemetrySnapshot> pub;
    ASSERT_TRUE(pub.create(name));
    ShmSeqlockChannel<OctulipTelemetrySnapshot> sub;
    ASSERT_TRUE(sub.attach_readonly(name));

    std::atomic<bool> reader_started{false};
    std::atomic<bool> done{false};
    std::atomic<uint64_t> torn{0};
    std::atomic<uint64_t> reads{0};

    std::thread reader([&]() {
        reader_started.store(true, std::memory_order_release);
        OctulipTelemetrySnapshot s{};
        uint64_t ok = 0;
        while (!done.load(std::memory_order_acquire)) {
            if (sub.try_read(s)) {
                if (s.orders_processed != s.epoch_id * 5ULL) {
                    torn.fetch_add(1, std::memory_order_relaxed);
                }
                ++ok;
            }
        }
        // Final post-loop read guarantees verification even under extreme preemption.
        if (sub.try_read(s)) {
            if (s.orders_processed != s.epoch_id * 5ULL) {
                torn.fetch_add(1, std::memory_order_relaxed);
            }
            ++ok;
        }
        reads.store(ok, std::memory_order_relaxed);
    });

    while (!reader_started.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    for (uint64_t i = 1; i <= 50000; ++i) {
        OctulipTelemetrySnapshot s{};
        s.epoch_id = i;
        s.orders_processed = i * 5ULL;
        s.latency_p99_9_ns = 25.6;
        pub.publish(s);
    }
    done.store(true, std::memory_order_release);
    reader.join();

    EXPECT_EQ(torn.load(), 0ULL);
    EXPECT_GT(reads.load(), 0ULL);
}

TEST(ShmIpc, SpscChannelInProcess) {
    const std::string name = unique_shm_name("oct_spsc");
    ShmSpscChannel<Msg64, 1024> prod;
    ASSERT_TRUE(prod.create(name));
    ShmSpscChannel<Msg64, 1024> cons;
    ASSERT_TRUE(cons.attach(name));

    constexpr uint64_t kCount = 100000;
    std::atomic<uint64_t> bad{0};
    std::thread consumer([&]() {
        uint64_t expected = 1;
        Msg64 m{};
        while (expected <= kCount) {
            if (cons.try_pop(m)) {
                if (m.seq != expected || m.tag != expected * 11ULL) {
                    bad.fetch_add(1, std::memory_order_relaxed);
                }
                ++expected;
            }
        }
    });

    for (uint64_t i = 1; i <= kCount; ++i) {
        Msg64 m{};
        m.seq = i;
        m.tag = i * 11ULL;
        while (!prod.try_push(m)) {}
    }
    consumer.join();
    EXPECT_EQ(bad.load(), 0ULL);
}

TEST(ShmIpc, CrossProcessSeqlockAndSpsc) {
    // 1. Cross-process Seqlock (ReadOnly subscriber in separate OS process)
    {
        const std::string name = unique_shm_name("oct_xproc_seq");
        ShmSeqlockChannel<OctulipTelemetrySnapshot> pub;
        ASSERT_TRUE(pub.create(name));

        std::atomic<bool> stop{false};
        std::thread writer([&]() {
            for (uint64_t i = 1; i <= 10000; ++i) {
                OctulipTelemetrySnapshot s{};
                s.epoch_id = i;
                s.orders_processed = i * 7ULL;
                pub.publish(s);
                if (i == 10000) {
                    while (!stop.load(std::memory_order_acquire)) {
                        pub.publish(s);
                    }
                }
            }
        });

        const int rc = spawn_child_self("--child-seqlock", name);
        stop.store(true, std::memory_order_release);
        writer.join();
        EXPECT_EQ(rc, 0);
    }

    // 2. Cross-process SPSC (separate OS consumer process)
    {
        const std::string name = unique_shm_name("oct_xproc_spsc");
        ShmSpscChannel<Msg64, 1024> prod;
        ASSERT_TRUE(prod.create(name));

        std::thread producer([&]() {
            constexpr uint64_t kCount = 50000;
            for (uint64_t i = 1; i <= kCount; ++i) {
                Msg64 m{};
                m.seq = i;
                m.tag = i * 13ULL;
                while (!prod.try_push(m)) {}
            }
        });

        const int rc = spawn_child_self("--child-spsc", name);
        producer.join();
        EXPECT_EQ(rc, 0);
    }
}

TEST(ShmIpc, ChaseLevArenaSpanZeroHeap) {
    alignas(64) std::array<octulip::core::ChaseLevDeque::Cell, 16> backing{};
    octulip::core::ChaseLevDeque dq(std::span{backing});
    auto dummy = [](void*, uint32_t) {};
    for (size_t i = 1; i <= 12; ++i) {
        ASSERT_TRUE(dq.push({dummy, nullptr, i}));
    }
    octulip::core::OctulipTask out{};
    ASSERT_TRUE(dq.steal(out));
    EXPECT_EQ(out.task_id, 1u);
    ASSERT_TRUE(dq.pop(out));
    EXPECT_EQ(out.task_id, 12u);

    std::array<octulip::core::ChaseLevDeque::Cell, 6> bad_backing{};
    EXPECT_THROW(
        octulip::core::ChaseLevDeque(std::span{bad_backing}),
        std::invalid_argument);
}

int main(int argc, char** argv) {
    g_self_exe = (argc > 0 && argv[0]) ? argv[0] : "";
    if (argc == 3 && std::strcmp(argv[1], "--child-seqlock") == 0) {
        return child_read_seqlock(argv[2]);
    }
    if (argc == 3 && std::strcmp(argv[1], "--child-spsc") == 0) {
        return child_consume_spsc(argv[2]);
    }
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
