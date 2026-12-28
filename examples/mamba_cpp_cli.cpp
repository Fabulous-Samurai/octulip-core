#include "ai/mamba_hf_engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {
uint32_t sample_top_k_penalized(std::span<const float> logits,
                                const std::vector<uint32_t>& recent_tokens,
                                float rep_penalty,
                                float temperature,
                                uint32_t top_k,
                                uint64_t& rng) noexcept {
    // Repetition penalty kopyasini yalnizca top adaylari secmek icin uyguluyoruz
    const uint32_t vocab_n = static_cast<uint32_t>(logits.size());
    auto penalized_logit = [&](uint32_t id) noexcept -> float {
        float v = logits[id];
        if (rep_penalty > 1.0f) {
            for (uint32_t r : recent_tokens) {
                if (r == id) {
                    v = (v > 0.0f) ? (v / rep_penalty) : (v * rep_penalty);
                    break;
                }
            }
        }
        return v;
    };

    if (temperature <= 1e-4f || top_k <= 1) {
        uint32_t best_id = 0;
        float best_v = -1e30f;
        for (uint32_t i = 0; i < vocab_n; ++i) {
            const float v = penalized_logit(i);
            if (v > best_v) { best_v = v; best_id = i; }
        }
        return best_id;
    }

    const uint32_t k = std::min<uint32_t>(top_k, vocab_n);
    std::array<std::pair<float, uint32_t>, 32> best{};
    const uint32_t k_clamped = std::min<uint32_t>(k, 32);
    for (uint32_t i = 0; i < k_clamped; ++i) best[i] = {-1e30f, 0};

    for (uint32_t i = 0; i < vocab_n; ++i) {
        const float v = penalized_logit(i);
        if (v > best[k_clamped - 1].first) {
            best[k_clamped - 1] = {v, i};
            for (uint32_t j = k_clamped - 1; j > 0 && best[j].first > best[j - 1].first; --j) {
                std::swap(best[j], best[j - 1]);
            }
        }
    }

    const float max_l = best[0].first;
    float sum = 0.0f;
    for (uint32_t i = 0; i < k_clamped; ++i) {
        best[i].first = std::exp((best[i].first - max_l) / temperature);
        sum += best[i].first;
    }
    rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27;
    const float r = static_cast<float>((rng * 0x2545F4914F6CDD1DULL) >> 40) / 16777216.0f * sum;
    float acc = 0.0f;
    for (uint32_t i = 0; i < k_clamped; ++i) {
        acc += best[i].first;
        if (acc >= r) return best[i].second;
    }
    return best[0].second;
}
} // namespace

int main(int argc, char** argv) {
    using namespace octulip::runtime;
    using namespace octulip::bach;

    std::string model_path = "mamba370m_cpp.symphony";
    std::string prompt = "### human:\nWrite a C++20 thread-safe ring buffer.\n### gpt:\n";
    uint32_t max_tokens = 128;
    float temp = 0.55f;
    float rep_penalty = 1.15f;
    uint32_t top_k = 20;
    bool interactive = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--model" && i + 1 < argc) model_path = argv[++i];
        else if (a == "--prompt" && i + 1 < argc) prompt = argv[++i];
        else if (a == "--tokens" && i + 1 < argc) max_tokens = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--temp" && i + 1 < argc) temp = std::strtof(argv[++i], nullptr);
        else if (a == "--rep" && i + 1 < argc) rep_penalty = std::strtof(argv[++i], nullptr);
        else if (a == "--interactive") interactive = true;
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

    MambaHfEngine mamba(runtime);
    if (!mamba.load_symphony_v4(model_path)) {
        std::cerr << "HATA: .symphony v4 modeli yuklenemedi: " << model_path << "\n";
        runtime.shutdown();
        return 2;
    }

    std::cout << "=== Octulip Pool 0 (C++ Mamba-370M Q4_0 mmap) ===\n"
        << "Arena Kilitli: " << (runtime.is_memory_locked() ? "EVET" : "HAYIR")
        << " | d_model=" << mamba.config().d_model
        << " | layers=" << mamba.config().n_layers
        << " | rep_penalty=" << rep_penalty << "\n\n";

    uint64_t rng = 0x9E3779B97F4A7C15ULL;

    auto run_prompt = [&](const std::string& p) {
        const auto prompt_ids = mamba.encode_text(p);
        const auto t0 = std::chrono::steady_clock::now();

        std::span<const float> logits;
        std::vector<uint32_t> recent;
        recent.reserve(64);

        for (uint32_t id : prompt_ids) {
            logits = mamba.step_token_id(id);
            if (recent.size() >= 64) recent.erase(recent.begin());
            recent.push_back(id);
        }

        uint32_t generated = 0;
        for (uint32_t i = 0; i < max_tokens; ++i) {
            const uint32_t next_id = sample_top_k_penalized(logits, recent, rep_penalty, temp, top_k, rng);
            if (next_id == 0) break;
            std::cout << mamba.decode_token(next_id) << std::flush;
            if (recent.size() >= 64) recent.erase(recent.begin());
            recent.push_back(next_id);
            logits = mamba.step_token_id(next_id);
            ++generated;
        }

        const auto t1 = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const double tok_s = static_cast<double>(prompt_ids.size() + generated) / ms * 1000.0;
        std::cout << "\n\n[Perf] " << (prompt_ids.size() + generated) << " tok @ " << tok_s << " tok/s\n";
    };

    if (!interactive) {
        std::cout << prompt << std::flush;
        run_prompt(prompt);
    } else {
        std::string line;
        while (true) {
            std::cout << "\nC++ Istegi (cikis: quit)> " << std::flush;
            if (!std::getline(std::cin, line) || line == "quit") break;
            if (line.empty()) continue;
            run_prompt("### human:\n" + line + "\n### gpt:\n");
        }
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    const auto sum = runtime.telemetry().query_recent_summary(500);
    std::cout << "[DuckDB] Rows: " << sum.sample_count << " | Avg Step: " << sum.avg_p99_us << " us\n";

    runtime.shutdown();
    return 0;
}
