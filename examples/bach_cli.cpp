#include "ai/bach_engine.hpp"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

int main(int argc, char** argv) {
    using namespace octulip::runtime;
    using namespace octulip::bach;
    using namespace octulip::ai;

    std::string model_path;
    std::string prompt_text = "Octulip Bach:";
    uint32_t max_tokens = 32;
    bool deep_mode = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--model" && i + 1 < argc) {
            model_path = argv[++i];
        } else if (arg == "--prompt" && i + 1 < argc) {
            prompt_text = argv[++i];
        } else if (arg == "--tokens" && i + 1 < argc) {
            max_tokens = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--deep") {
            deep_mode = true;
        }
    }

    CoreEngineConfig rt_cfg{};
    rt_cfg.initial_slab_banks_per_pool = 16;
    rt_cfg.duckdb.db_path = ":memory:";
    rt_cfg.duckdb.memory_limit = "256MB";
    rt_cfg.duckdb.duckdb_threads = 1;

    CoreRuntimeEngine runtime(rt_cfg);
    if (!runtime.initialize()) {
        std::cerr << "HATA: CoreRuntimeEngine baslatilamadi!\n";
        return 1;
    }

    BachConfig cfg{};
    cfg.vocab_size = 256;
    cfg.d_model    = 512;
    cfg.d_inner    = 1024;
    cfg.n_heads    = 8;
    cfg.head_dim   = 64;
    cfg.ffn_hidden = 1024;
    cfg.n_layers   = 4;

    BachEngine bach(runtime, cfg);
    if (!model_path.empty()) {
        if (!bach.load_symphony_mmap(model_path)) {
            std::cerr << "HATA: .symphony modeli yuklenemedi: " << model_path << "\n";
            runtime.shutdown();
            return 2;
        }
    } else {
        if (!bach.initialize_weights(1337)) {
            std::cerr << "HATA: Demo Q4_0 agirliklari baslatilamadi!\n";
            runtime.shutdown();
            return 3;
        }
    }

    if (deep_mode) {
        (void)bach.maestro().try_switch_model(MaestroModel::DeepMoE);
    }

    std::cout << "=== Octulip Bach CLI (Mamba + RWKV-6 + Maestro Petri MoE) ===\n"
        << "Arena Kilitli : " << (runtime.is_memory_locked() ? "EVET" : "HAYIR")
        << " | RT clock-ovh: " << runtime.rt_start_ovh() << " tick"
        << " | Model: " << (bach.maestro().current_model() == MaestroModel::DeepMoE ? "DeepMoE (Top-2)" : "FastA400M (Top-1)")
        << "\nPrompt        : " << prompt_text << "\n";

    std::vector<uint32_t> prompt_ids;
    prompt_ids.reserve(prompt_text.size());
    for (unsigned char ch : prompt_text) prompt_ids.push_back(ch);

    const auto t0 = std::chrono::steady_clock::now();
    const auto out_ids = bach.generate_tokens(prompt_ids, max_tokens, 0.8f, 8);
    const auto t1 = std::chrono::steady_clock::now();

    const uint64_t total_toks = prompt_ids.size() + out_ids.size();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto summary = runtime.telemetry().query_recent_summary(100);

    std::cout << "Uretilen      : " << out_ids.size() << " token (" << (static_cast<double>(total_toks) / ms * 1000.0) << " tok/s)\n"
        << "Expert Hits   : ";
    for (uint32_t e = 0; e < 8; ++e) std::cout << "P" << e << "=" << bach.expert_hits()[e] << " ";
    std::cout << "\nDuckDB Rows   : " << summary.sample_count
        << " | Avg Step: " << summary.avg_p99_us << " us"
        << " | LinUCB Arm: " << runtime.bandit().last_arm() << "\n";

    runtime.shutdown();
    return 0;
}
