#include "runtime/core_runtime_engine.hpp"
#include "ai/bach_engine.hpp"
#include "ai/maestro_petri.hpp"
#include "core/cellular_allocator.hpp"
#include "simd/math_kernel.hpp"
#include "c_api/octulip_c_api.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <thread>
#include <vector>

int main() {
    using namespace octulip::runtime;
    using namespace octulip::bach;
    using namespace octulip::ai;
    namespace ch = std::chrono;

    std::cout << "====================================================================\n"
        << "  OCTULIP v1.9.x FULL-STACK SHOWCASE (Core + Bach + Maestro + DB)\n"
        << "====================================================================\n\n";

    // ------------------------------------------------------------------------
    // 1. OS IZOLASYONU & BELLEK SUPERVIZORU
    // ------------------------------------------------------------------------
    CoreEngineConfig rt_cfg{};
    rt_cfg.initial_slab_banks_per_pool = 16;
    rt_cfg.duckdb.db_path = ":memory:";
    rt_cfg.duckdb.memory_limit = "256MB";
    rt_cfg.duckdb.duckdb_threads = 1;

    CoreRuntimeEngine engine(rt_cfg);
    if (!engine.initialize()) {
        std::cerr << "HATA: CoreRuntimeEngine baslatilamadi!\n";
        return 1;
    }

    octulip::core::CellularAllocator<4096> cell_alloc;
    constexpr int kAllocIters = 100'000;
    std::vector<double> alloc_ns(kAllocIters);
    for (int i = 0; i < 10'000; ++i) {
        volatile void* p = cell_alloc.allocate(64);
        (void)p;
        cell_alloc.swap_banks(false);
    }
    for (int i = 0; i < kAllocIters; ++i) {
        const auto t0 = ch::steady_clock::now();
        volatile void* p = cell_alloc.allocate(64);
        (void)p;
        cell_alloc.swap_banks(false);
        const auto t1 = ch::steady_clock::now();
        alloc_ns[i] = ch::duration<double, std::nano>(t1 - t0).count();
    }
    std::sort(alloc_ns.begin(), alloc_ns.end());

    std::cout << "[1/4] BELLEK SUPERVIZORU & OS IZOLASYONU\n"
        << "  - VirtualLock Arena      : " << (engine.is_memory_locked() ? "KILITLI (EVET)" : "HAYIR")
        << " (" << (engine.pinned_arena().size() / 1024) << " KB)\n"
        << "  - Supervisor Arena-Backed: " << (engine.is_arena_backed() ? "EVET (Sifir OS Heap)" : "HAYIR") << "\n"
        << "  - RT Guard clock-ovh     : " << engine.rt_start_ovh() << " tick\n"
        << "  - CellularAllocator      : p50=" << alloc_ns[kAllocIters / 2]
        << " ns | p99=" << alloc_ns[(kAllocIters * 99) / 100] << " ns\n\n";

    // ------------------------------------------------------------------------
    // 2. WORK-STEALING (1M GOREV) + GOOGLE HIGHWAY SIMD (1M ENTITY)
    // ------------------------------------------------------------------------
    constexpr uint64_t kWsTasks = 1'000'000;
    std::atomic<uint64_t> done{0};
    const auto ws_t0 = ch::steady_clock::now();
    for (uint64_t i = 0; i < kWsTasks; ++i) {
        octulip::core::OctulipTask t{};
        t.fn = [](void* arg, uint32_t) noexcept {
            static_cast<std::atomic<uint64_t>*>(arg)->fetch_add(1, std::memory_order_relaxed);
        };
        t.arg = &done;
        t.task_id = i;
        engine.submit(t);
    }
    engine.work_runtime().wait_idle(10'000'000'000ULL);
    const auto ws_t1 = ch::steady_clock::now();
    const double ws_ms = ch::duration<double, std::milli>(ws_t1 - ws_t0).count();
    const auto st = engine.work_runtime().get_stats();

    constexpr size_t kEntities = 1'000'000;
    std::vector<float> vx(kEntities, 1.5f), vy(kEntities, -2.25f), vz(kEntities, 3.75f);
    octulip::math::Vec3SOA soa{vx.data(), vy.data(), vz.data(), kEntities};
    const auto simd_t0 = ch::steady_clock::now();
    octulip::math::NormalizeVec3SOA(soa, kEntities);
    const auto simd_t1 = ch::steady_clock::now();
    const double simd_ms = ch::duration<double, std::milli>(simd_t1 - simd_t0).count();

    std::cout << "[2/4] WORK-STEALING & GOOGLE HIGHWAY SIMD\n"
        << "  - 1M Gorev Tutarliligi   : " << done.load() << " / " << kWsTasks
        << " (" << (static_cast<double>(kWsTasks) / ws_ms / 1000.0) << " M gorev/sn, "
        << st.active_workers << " worker, calinan=" << st.total_tasks_stolen << ")\n"
        << "  - Highway Vec3 Normalize : " << (static_cast<double>(kEntities) / simd_ms / 1000.0)
        << " M entity/sn (" << (simd_ms * 1e6 / static_cast<double>(kEntities)) << " ns/entity)\n\n";

    // ------------------------------------------------------------------------
    // 3. HARDENED CODEC (AES-NI) + SENTINEL T-CELL + MAESTRO PETRI NET
    // ------------------------------------------------------------------------
    OctulipPacket pkt{};
    pkt.id = 42;
    constexpr int kCryptIters = 100'000;
    const auto cr_t0 = ch::steady_clock::now();
    for (int i = 0; i < kCryptIters; ++i) {
        octulip_encrypt_packet(&pkt, 0xAAAAAAAABBBBBBBBULL, 0xCCCCCCCCDDDDDDDDULL);
    }
    const auto cr_t1 = ch::steady_clock::now();
    const double cr_ns = ch::duration<double, std::nano>(cr_t1 - cr_t0).count() / kCryptIters;

    const bool iso_ok = engine.inspect_and_defend_pool(3, true);
    MaestroPetriNet maestro;
    maestro.set_expert_isolated(3, true);
    std::array<float, 8> scores{0.1f, 0.2f, 0.3f, 9.9f, 0.4f, 0.5f, 8.8f, 0.0f};
    const auto dec = maestro.route_token(scores, 400.0f);
    maestro.complete_token(dec);

    std::cout << "[3/4] GUVENLIK, SENTINEL & MAESTRO PETRI NET\n"
        << "  - HardenedCodec AES-NI   : " << cr_ns << " ns / paket\n"
        << "  - SentinelTCell Izolasyon: " << (iso_ok ? "OK" : "NO")
        << " (toplam=" << engine.sentinel_isolations() << ")\n"
        << "  - Maestro Inhibitor/Route: Pool 3 izole -> Lagrange Pool "
        << static_cast<int>(dec.primary_expert) << "\n\n";

    // ------------------------------------------------------------------------
    // 4. BACH (MAMBA + RWKV-6 + 8-EXPERT MoE) Q4_0 .symphony v3 + DUCKDB
    // ------------------------------------------------------------------------
    BachConfig mcfg{};
    mcfg.vocab_size = 256;
    mcfg.d_model    = 512;
    mcfg.d_inner    = 1024;
    mcfg.n_heads    = 8;
    mcfg.head_dim   = 64;
    mcfg.ffn_hidden = 1024;
    mcfg.n_layers   = 4;

    BachEngine bach(engine, mcfg);
    (void)bach.initialize_weights(1337);
    const std::string sym_path = "octulip_showcase_tmp.symphony";
    (void)bach.save_symphony(sym_path);
    (void)bach.load_symphony_mmap(sym_path);

    std::vector<uint32_t> prompt{'O', 'c', 't', 'u', 'l', 'i', 'p', ':'};
    const auto b_t0 = ch::steady_clock::now();
    auto out_fast = bach.generate_tokens(prompt, 56, 0.8f, 8);
    (void)bach.maestro().try_switch_model(MaestroModel::DeepMoE);
    auto out_deep = bach.generate_tokens(prompt, 56, 0.8f, 8);
    const auto b_t1 = ch::steady_clock::now();

    const uint64_t total_toks = (prompt.size() + out_fast.size()) + (prompt.size() + out_deep.size());
    const double b_ms = ch::duration<double, std::milli>(b_t1 - b_t0).count();
    const double tok_s = static_cast<double>(total_toks) / b_ms * 1000.0;

    std::this_thread::sleep_for(ch::milliseconds(60));
    const auto db_sum = engine.telemetry().query_recent_summary(500);

    std::cout << "[4/4] BACH (MAMBA + RWKV-6 + MoE Q4_0) & DUCKDB TELEMETRI\n"
        << "  - A400M-2.5B Hedef Profil: " << (BachConfig::a400m_2_5b().total_params() / 1'000'000.0)
        << " M toplam / " << (BachConfig::a400m_2_5b().active_params_per_token() / 1'000'000.0) << " M aktif\n"
        << "  - Zero-Copy mmap Uretim  : " << total_toks << " token @ " << tok_s
        << " tok/s (Fast + DeepMoE)\n"
        << "  - 8 Uzman Daginimi (P0-7): ";
    for (uint32_t e = 0; e < 8; ++e) std::cout << "P" << e << "=" << bach.expert_hits()[e] << " ";
    std::cout << "\n  - DuckDB Telemetry       : Persisted=" << engine.telemetry().persisted_count()
        << " | Dropped=" << engine.telemetry().dropped_count()
        << " | Rows=" << db_sum.sample_count
        << " | Isolations=" << db_sum.total_isolations << "\n"
        << "  - LinUCB Bandit Arm      : " << engine.bandit().last_arm()
        << " (chunk=" << engine.active_tuning_profile().ecs_chunk_size << ")\n\n"
        << "====================================================================\n";

    engine.shutdown();
    return 0;
}
