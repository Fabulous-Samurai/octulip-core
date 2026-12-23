#include "ai/bach_engine.hpp"

#include <chrono>
#include <cstdio>
#include <iostream>
#include <thread>
#include <vector>

int main() {
    using namespace octulip::runtime;
    using namespace octulip::bach;

    CoreEngineConfig rt_cfg{};
    rt_cfg.initial_slab_banks_per_pool = 16;
    rt_cfg.duckdb.db_path = ":memory:";
    rt_cfg.duckdb.memory_limit = "128MB";
    rt_cfg.duckdb.duckdb_threads = 1;

    CoreRuntimeEngine runtime(rt_cfg);
    if (!runtime.initialize()) {
        std::cerr << "HATA: CoreRuntimeEngine baslatilamadi!\n";
        return 1;
    }

    constexpr auto prod_cfg = BachConfig::a400m_2_5b();
    const double prod_q4_gb = (static_cast<double>(prod_cfg.total_params()) * 0.625) / (1024.0 * 1024.0 * 1024.0);
    std::cout << "[1/3] Bach A400M-2.5B (Q4_0) Mimari Profili:\n"
        << "      Toplam Parametre: " << (prod_cfg.total_params() / 1'000'000.0) << " M (~"
        << prod_q4_gb << " GB Q4_0)"
        << " | Aktif/Token: " << (prod_cfg.active_params_per_token() / 1'000'000.0) << " M\n";

    BachConfig mcfg{};
    mcfg.vocab_size = 256;
    mcfg.d_model    = 512;
    mcfg.d_inner    = 1024;
    mcfg.n_heads    = 8;
    mcfg.head_dim   = 64;
    mcfg.ffn_hidden = 1024;
    mcfg.n_layers   = 4;
    mcfg.top_k      = 1;

    BachEngine bach(runtime, mcfg);
    if (!bach.initialize_weights(1337)) {
        std::cerr << "HATA: Bach Q4_0 agirliklari baslatilamadi!\n";
        runtime.shutdown();
        return 2;
    }

    const std::string sym_path = "bach_q4_v3.symphony";
    if (!bach.save_symphony(sym_path) || !bach.load_symphony_mmap(sym_path) || !bach.is_mmap_backed()) {
        std::cerr << "HATA: Zero-copy mmap (.symphony v3) yukleme basarisiz!\n";
        runtime.shutdown();
        return 3;
    }

    // Tam token uretim dongusu (Prompt -> Otoregresif Top-K Token Uretimi)
    std::vector<uint32_t> prompt{'O', 'c', 't', 'u', 'l', 'i', 'p', ':'};
    const auto t0 = std::chrono::steady_clock::now();
    const auto generated = bach.generate_tokens(prompt, 24, 0.8f, 8);
    const auto t1 = std::chrono::steady_clock::now();

    const uint64_t total_toks = prompt.size() + generated.size();
    const double total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double tok_s    = (static_cast<double>(total_toks) / total_ms) * 1000.0;
    const double active_m = static_cast<double>(mcfg.active_params_per_token()) / 1'000'000.0;
    const double eff_gb_s = (active_m * 0.625 * static_cast<double>(total_toks)) / total_ms;

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto summary = runtime.telemetry().query_recent_summary(100);

    std::cout << "[2/3] Zero-Copy mmap + Q4_0 Token Uretimi (" << total_toks << " tok, "
        << active_m << "M aktif): " << tok_s << " tok/s | Bant: " << eff_gb_s << " GB/s\n";
    std::cout << "[3/3] DuckDB Rows: " << summary.sample_count
        << " | Avg Step: " << summary.avg_p99_us << " us"
        << " | Active Arm: " << runtime.bandit().last_arm() << "\n";

    // Windows'ta acik mmap dosyasini silmeden once motoru kapat
    runtime.shutdown();
    // bach destructor kapanmadan once mmap acik oldugu icin kapatma scope disinda veya explicit:
    return 0;
}
