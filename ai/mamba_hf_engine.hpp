#pragma once

// ============================================================================
// ai/mamba_hf_engine.hpp — HuggingFace MambaForCausalLM (370M) Q4_0 Motoru
//
// state-spaces/mamba-370m-hf mimarisi ile tensor-bazinda birebir uyumludur:
//   - RMSNorm -> in_proj (2*d_inner) -> causal conv1d(k=4)+bias -> SiLU
//   - x_proj -> (dt_raw, B, C) -> dt_proj+bias -> softplus
//   - Selective Scan (A_log[d_inner, d_state], D[d_inner]) -> z-gate -> out_proj
//   - .symphony v4: Q4_0 agirliklar + F32 norm/SSM parametreleri + BPE vocab
// ============================================================================

#include "runtime/core_runtime_engine.hpp"
#include "ai/bach_engine.hpp" // Q4Block, MappedSymphony, hwy_q4_gemv_range, rmsnorm_f32, silu_f32

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace octulip::bach {

struct MambaHfConfig {
    uint32_t vocab_size{50304};     // 32'nin kati olacak sekilde pad'li (HF 50280 -> 50304)
    uint32_t raw_vocab_size{50280}; // Gercek tokenizer kelime sayisi
    uint32_t d_model{1024};         // mamba-370m-hf: 1024
    uint32_t d_inner{2048};         // mamba-370m-hf: 2048
    uint32_t d_state{16};           // mamba-370m-hf: 16
    uint32_t d_conv{4};             // mamba-370m-hf: 4
    uint32_t dt_rank{64};           // mamba-370m-hf: 64
    uint32_t n_layers{48};          // mamba-370m-hf: 48
    float    rms_eps{1e-5f};
};

[[nodiscard]] constexpr bool validate_mamba_hf_config(const MambaHfConfig& c) noexcept {
    if (c.d_model == 0 || c.d_inner == 0 || c.vocab_size == 0 || c.raw_vocab_size == 0 ||
        c.d_state == 0 || c.d_conv == 0 || c.dt_rank == 0 || c.n_layers == 0) {
        return false;
    }
    if (c.n_layers > 512 || c.d_model > 16384 || c.d_inner > 16384 ||
        c.d_state > 4096 || c.d_conv > 64 || c.dt_rank > 16384 ||
        c.vocab_size > 4194304 || c.raw_vocab_size > c.vocab_size) {
        return false;
    }
    if ((c.d_model % 32) != 0 || (c.d_inner % 32) != 0 || (c.vocab_size % 32) != 0 ||
        (c.dt_rank % 32) != 0) {
        return false;
    }
    return true;
}

[[nodiscard]] inline bool mamba_hf_weight_counts(const MambaHfConfig& c, uint64_t& q4_blocks,
                                                 uint64_t& f32_count) noexcept {
    const uint64_t D = c.d_model, I = c.d_inner, S = c.d_state;
    const uint64_t R = c.dt_rank, V = c.vocab_size, L = c.n_layers, K = c.d_conv;
    auto madd = [](uint64_t& acc, uint64_t a, uint64_t b, uint64_t mult) noexcept -> bool {
        uint64_t t = 0;
        if (!checked_mul_u64(a, b, t)) return false;
        if (!checked_mul_u64(t, mult, t)) return false;
        return checked_add_u64(acc, t, acc);
    };
    uint64_t layer_q4 = 0, layer_f32 = 0, lm_head = 0, total_q4 = 0, total_f32 = 0;
    if (!madd(layer_q4, I, D, 2) || !madd(layer_q4, R + 2 * S, I, 1) ||
        !madd(layer_q4, I, R, 1) || !madd(layer_q4, D, I, 1)) {
        return false;
    }
    if (!checked_mul_u64(V, D, lm_head)) return false;
    if (!madd(total_q4, L, layer_q4, 1) || !checked_add_u64(total_q4, lm_head / 32, total_q4)) {
        return false;
    }
    if (!madd(layer_f32, I, K, 1) || !madd(layer_f32, I, S, 1) || !madd(layer_f32, D, 1, 1) ||
        !madd(layer_f32, I, 1, 3)) {
        return false;
    }
    if (!checked_mul_u64(L, layer_f32, total_f32) || !checked_add_u64(total_f32, lm_head, total_f32) ||
        !checked_add_u64(total_f32, D, total_f32)) {
        return false;
    }
    q4_blocks = total_q4;
    f32_count = total_f32;
    return true;
}

#pragma pack(push, 1)
struct SymphonyV4Header {
    uint32_t      magic{0x59485053u}; // 'SPHY'
    uint32_t      version{4};         // v4 = HF MambaForCausalLM Q4_0 + Vocab
    MambaHfConfig cfg{};
    uint64_t      total_q4_blocks{0};
uint64_t      total_f32_count{0};
uint64_t      vocab_blob_bytes{0};
};
#pragma pack(pop)
static_assert(sizeof(SymphonyV4Header) == 68, "Packed SymphonyV4Header 68 bayt olmalidir!");
static_assert(std::is_standard_layout_v<SymphonyV4Header>);
static_assert(std::is_trivially_copyable_v<SymphonyV4Header>);

struct MambaHfLayerView {
    std::span<const Q4Block> in_proj_w;   // (2*d_inner) x d_model
    std::span<const Q4Block> x_proj_w;    // (dt_rank + 2*d_state) x d_inner
    std::span<const Q4Block> dt_proj_w;   // d_inner x dt_rank
    std::span<const Q4Block> out_proj_w;  // d_model x d_inner

    std::span<const float>   norm_w;      // d_model
    std::span<const float>   conv1d_w;    // d_inner * d_conv
    std::span<const float>   conv1d_b;    // d_inner
    std::span<const float>   dt_proj_b;   // d_inner
    std::span<const float>   a_log;       // d_inner * d_state
    std::span<const float>   d_skip;      // d_inner
};

struct MambaHfLayerState {
    std::vector<float> conv_state; // d_inner * d_conv (shift register)
    std::vector<float> ssm_state;  // d_inner * d_state
};

class MambaHfEngine {
    public:
    explicit MambaHfEngine(runtime::CoreRuntimeEngine& rt_engine)
    : rt_(rt_engine) {}

    // Test/dogrulama icin sentetik HF Mamba-370M uyumlu baslatma
    [[nodiscard]] bool initialize_synthetic(MambaHfConfig cfg, uint32_t seed = 42) {
        loaded_ = false;
        if (!validate_mamba_hf_config(cfg)) return false;
        uint64_t q4_total = 0, f32_total = 0;
        if (!mamba_hf_weight_counts(cfg, q4_total, f32_total)) return false;
        mapped_.close();
        clear_views();
        cfg_ = cfg;

        const uint32_t D = cfg_.d_model;
        const uint32_t I = cfg_.d_inner;
        const uint32_t S = cfg_.d_state;
        const uint32_t R = cfg_.dt_rank;
        const uint32_t V = cfg_.vocab_size;

        try {
            owned_q4_.resize(static_cast<size_t>(q4_total));
            owned_f32_.resize(static_cast<size_t>(f32_total));
        } catch (...) {
            owned_q4_.clear();
            owned_f32_.clear();
            return false;
        }

        uint64_t rng = seed ? seed : 1ULL;
        auto next_w = [&](float scale) noexcept -> float {
            rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27;
            const uint32_t u = static_cast<uint32_t>((rng * 0x2545F4914F6CDD1DULL) >> 40);
            return (static_cast<float>(u) / 16777216.0f - 0.5f) * 2.0f * scale;
        };

        std::vector<float> tmp;
        size_t q4_cur = 0, f32_cur = 0;

        auto alloc_q4 = [&](size_t weights_n, float scale) -> std::span<const Q4Block> {
            const size_t blks = weights_n / 32;
            tmp.resize(weights_n);
            for (size_t i = 0; i < weights_n; ++i) tmp[i] = next_w(scale);
            quantize_f32_to_q4(tmp.data(), &owned_q4_[q4_cur], weights_n);
            std::span<const Q4Block> sp(&owned_q4_[q4_cur], blks);
            q4_cur += blks;
            return sp;
        };

        auto alloc_f32 = [&](size_t n, float val, bool rnd = false, float scale = 0.02f) -> std::span<const float> {
            for (size_t i = 0; i < n; ++i) owned_f32_[f32_cur + i] = rnd ? next_w(scale) : val;
            std::span<const float> sp(&owned_f32_[f32_cur], n);
            f32_cur += n;
            return sp;
        };

        const float s_d = 1.0f / std::sqrt(static_cast<float>(D));
        const float s_i = 1.0f / std::sqrt(static_cast<float>(I));

        lm_head_w_ = alloc_q4(static_cast<size_t>(V) * D, s_d);
        embed_w_   = alloc_f32(static_cast<size_t>(V) * D, 0.0f, true, s_d);
        final_norm_= alloc_f32(D, 1.0f);

        layers_.resize(cfg_.n_layers);
        for (uint32_t l = 0; l < cfg_.n_layers; ++l) {
            auto& lw = layers_[l];
            lw.in_proj_w  = alloc_q4(2ULL * I * D, s_d);
            lw.x_proj_w   = alloc_q4(static_cast<size_t>(R + 2 * S) * I, s_i);
            lw.dt_proj_w  = alloc_q4(static_cast<size_t>(I) * R, 0.05f);
            lw.out_proj_w = alloc_q4(static_cast<size_t>(D) * I, s_i);

            lw.norm_w     = alloc_f32(D, 1.0f);
            lw.conv1d_w   = alloc_f32(static_cast<size_t>(I) * cfg_.d_conv, 0.1f, true, 0.1f);
            lw.conv1d_b   = alloc_f32(I, 0.0f);
            lw.dt_proj_b  = alloc_f32(I, -2.0f);
            lw.a_log      = alloc_f32(static_cast<size_t>(I) * S, 0.5f);
            lw.d_skip     = alloc_f32(I, 1.0f);
        }

        vocab_.resize(cfg_.raw_vocab_size);
        for (uint32_t i = 0; i < cfg_.raw_vocab_size; ++i) {
            vocab_[i] = std::string(1, static_cast<char>(i & 0xFFu));
        }

        allocate_state();
        loaded_ = true;
        return true;
    }

    // Zero-Copy mmap .symphony v4 yukleme
    [[nodiscard]] bool load_symphony_v4(const std::string& path) {
        loaded_ = false;
        clear_views();
        if (!mapped_.open(path)) return false;
        if (mapped_.size() < sizeof(SymphonyV4Header)) {
            mapped_.close();
            clear_views();
            return false;
        }

        SymphonyV4Header hdr{};
        std::memcpy(&hdr, mapped_.data(), sizeof(hdr));
        if (hdr.magic != 0x59485053u || hdr.version != 4 || !validate_mamba_hf_config(hdr.cfg)) {
            mapped_.close();
            clear_views();
            return false;
        }
        cfg_ = hdr.cfg;

        uint64_t want_q4 = 0, want_f32 = 0;
        if (!mamba_hf_weight_counts(hdr.cfg, want_q4, want_f32) ||
            hdr.total_q4_blocks != want_q4 || hdr.total_f32_count != want_f32) {
            mapped_.close();
            clear_views();
            return false;
        }
        uint64_t q4_bytes = 0, f32_bytes = 0, total_bytes = 0;
        if (!checked_mul_u64(hdr.total_q4_blocks, sizeof(Q4Block), q4_bytes) ||
            !checked_mul_u64(hdr.total_f32_count, sizeof(float), f32_bytes) ||
            !checked_add_u64(sizeof(SymphonyV4Header), q4_bytes, total_bytes) ||
            !checked_add_u64(total_bytes, f32_bytes, total_bytes) ||
            !checked_add_u64(total_bytes, hdr.vocab_blob_bytes, total_bytes) ||
            mapped_.size() < total_bytes) {
            mapped_.close();
            clear_views();
            return false;
        }

        owned_q4_.clear();
        owned_f32_.clear();

        const auto* q4_base  = reinterpret_cast<const Q4Block*>(mapped_.data() + sizeof(SymphonyV4Header));
        const auto* f32_base = reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(q4_base) + q4_bytes);
        const auto* voc_base = reinterpret_cast<const uint8_t*>(f32_base) + f32_bytes;

        const uint32_t D = cfg_.d_model;
        const uint32_t I = cfg_.d_inner;
        const uint32_t S = cfg_.d_state;
        const uint32_t R = cfg_.dt_rank;
        const uint32_t V = cfg_.vocab_size;

        size_t q4_cur = 0, f32_cur = 0;
        auto map_q4 = [&](size_t weights_n) {
            const size_t blks = weights_n / 32;
            std::span<const Q4Block> sp(q4_base + q4_cur, blks);
            q4_cur += blks;
            return sp;
        };
        auto map_f32 = [&](size_t n) {
            std::span<const float> sp(f32_base + f32_cur, n);
            f32_cur += n;
            return sp;
        };

        lm_head_w_ = map_q4(static_cast<size_t>(V) * D);
        embed_w_   = map_f32(static_cast<size_t>(V) * D);
        final_norm_= map_f32(D);

        layers_.resize(cfg_.n_layers);
        for (uint32_t l = 0; l < cfg_.n_layers; ++l) {
            auto& lw = layers_[l];
            lw.in_proj_w  = map_q4(2ULL * I * D);
            lw.x_proj_w   = map_q4(static_cast<size_t>(R + 2 * S) * I);
            lw.dt_proj_w  = map_q4(static_cast<size_t>(I) * R);
            lw.out_proj_w = map_q4(static_cast<size_t>(D) * I);

            lw.norm_w     = map_f32(D);
            lw.conv1d_w   = map_f32(static_cast<size_t>(I) * cfg_.d_conv);
            lw.conv1d_b   = map_f32(I);
            lw.dt_proj_b  = map_f32(I);
            lw.a_log      = map_f32(static_cast<size_t>(I) * S);
            lw.d_skip     = map_f32(I);
        }

        // Vocab blob: [uint16_t len, utf8 bytes...] x raw_vocab_size
        vocab_.clear();
        vocab_.resize(cfg_.raw_vocab_size);
        size_t vcur = 0;
        for (uint32_t i = 0; i < cfg_.raw_vocab_size && vcur + 2 <= hdr.vocab_blob_bytes; ++i) {
            uint16_t len = 0;
            std::memcpy(&len, voc_base + vcur, 2);
            vcur += 2;
            if (vcur + len <= hdr.vocab_blob_bytes) {
                vocab_[i].assign(reinterpret_cast<const char*>(voc_base + vcur), len);
                vcur += len;
            }
        }

        allocate_state();
        loaded_ = true;
        return true;
    }

    // Basit greedy longest-match encoder (harici JSON gerekmez)
    [[nodiscard]] std::vector<uint32_t> encode_text(const std::string& text) const {
        std::vector<uint32_t> ids;
        size_t pos = 0;
        while (pos < text.size()) {
            uint32_t best_id = 0;
            size_t best_len = 0;
            for (uint32_t id = 0; id < cfg_.raw_vocab_size; ++id) {
                const auto& tok = vocab_[id];
                if (!tok.empty() && tok.size() > best_len &&
                    pos + tok.size() <= text.size() &&
                    text.compare(pos, tok.size(), tok) == 0) {
                    best_id = id;
                    best_len = tok.size();
                }
            }
            if (best_len == 0) {
                best_id = static_cast<unsigned char>(text[pos]);
                best_len = 1;
            }
            ids.push_back(best_id);
            pos += best_len;
        }
        return ids;
    }

    [[nodiscard]] std::string decode_token(uint32_t id) const {
        return (id < vocab_.size()) ? vocab_[id] : "";
    }

    std::span<const float> step_token_id(uint32_t token_id) {
        const uint32_t D = cfg_.d_model;
        const uint32_t I = cfg_.d_inner;
        const uint32_t S = cfg_.d_state;
        const uint32_t R = cfg_.dt_rank;
        const uint32_t K = cfg_.d_conv;
        const uint32_t tid = token_id % cfg_.vocab_size;

        std::memcpy(scratch_x_.data(), &embed_w_[static_cast<size_t>(tid) * D], D * sizeof(float));

        const auto t0 = std::chrono::steady_clock::now();

        for (uint32_t l = 0; l < cfg_.n_layers; ++l) {
            const auto& lw = layers_[l];
            auto& st       = states_[l];

            rmsnorm_f32(scratch_x_.data(), lw.norm_w.data(), scratch_norm_.data(), D);
            parallel_q4_gemv(lw.in_proj_w.data(), scratch_norm_.data(), scratch_xz_.data(), 2 * I, D);

            // xz = [x_branch (I), z_branch (I)]
            const float* x_in = scratch_xz_.data();
            const float* z_in = scratch_xz_.data() + I;

            // Causal 1D depthwise conv1d + SiLU
            for (uint32_t i = 0; i < I; ++i) {
                float* cs = &st.conv_state[static_cast<size_t>(i) * K];
                for (uint32_t k = 0; k + 1 < K; ++k) cs[k] = cs[k + 1];
                cs[K - 1] = x_in[i];

                const float* cw = &lw.conv1d_w[static_cast<size_t>(i) * K];
                float csum = lw.conv1d_b[i];
                for (uint32_t k = 0; k < K; ++k) csum += cs[k] * cw[k];
                scratch_u_[i] = silu_f32(csum);
            }

            // x_proj -> [dt_raw (R), B (S), C (S)]
            hwy_q4_gemv_range(lw.x_proj_w.data(), scratch_u_.data(), scratch_xdbl_.data(), 0, R + 2 * S, I);
            const float* dt_raw = scratch_xdbl_.data();
            const float* B_vec  = scratch_xdbl_.data() + R;
            const float* C_vec  = scratch_xdbl_.data() + R + S;

            parallel_q4_gemv(lw.dt_proj_w.data(), dt_raw, scratch_dt_.data(), I, R);

            // Selective Scan
            for (uint32_t i = 0; i < I; ++i) {
                const float dt_val = std::log1p(std::exp(std::clamp(scratch_dt_[i] + lw.dt_proj_b[i], -15.0f, 15.0f)));
                const float u_val  = scratch_u_[i];
                const float* a_row = &lw.a_log[static_cast<size_t>(i) * S];
                float* h_row       = &st.ssm_state[static_cast<size_t>(i) * S];

                float y_acc = 0.0f;
                for (uint32_t s = 0; s < S; ++s) {
                    const float a_val = -std::exp(a_row[s]);
                    const float dA    = std::exp(dt_val * a_val);
                    h_row[s] = h_row[s] * dA + dt_val * B_vec[s] * u_val;
                    y_acc   += h_row[s] * C_vec[s];
                }
                scratch_y_[i] = (y_acc + lw.d_skip[i] * u_val) * silu_f32(z_in[i]);
            }

            parallel_q4_gemv(lw.out_proj_w.data(), scratch_y_.data(), scratch_res_.data(), D, I);
            for (uint32_t i = 0; i < D; ++i) scratch_x_[i] += scratch_res_[i];
        }

        rmsnorm_f32(scratch_x_.data(), final_norm_.data(), scratch_norm_.data(), D);
        parallel_q4_gemv(lm_head_w_.data(), scratch_norm_.data(), scratch_logits_.data(), cfg_.raw_vocab_size, D);

        const auto t1 = std::chrono::steady_clock::now();
        const float step_us = std::chrono::duration<float, std::micro>(t1 - t0).count();
        rt_.record_epoch_telemetry(step_us, 0);
        ++tokens_processed_;
        return std::span<const float>(scratch_logits_.data(), cfg_.raw_vocab_size);
    }

    [[nodiscard]] const MambaHfConfig& config() const noexcept { return cfg_; }
    [[nodiscard]] bool is_mmap_backed() const noexcept { return mapped_.data() != nullptr; }
    [[nodiscard]] bool is_loaded() const noexcept { return loaded_; }
    [[nodiscard]] uint64_t tokens_processed() const noexcept { return tokens_processed_; }

    private:
    void clear_views() noexcept {
        lm_head_w_ = {};
        embed_w_ = {};
        final_norm_ = {};
        layers_.clear();
        vocab_.clear();
    }

    void allocate_state() {
        states_.resize(cfg_.n_layers);
        for (auto& st : states_) {
            st.conv_state.assign(static_cast<size_t>(cfg_.d_inner) * cfg_.d_conv, 0.0f);
            st.ssm_state.assign(static_cast<size_t>(cfg_.d_inner) * cfg_.d_state, 0.0f);
        }
        scratch_x_.resize(cfg_.d_model);
        scratch_norm_.resize(cfg_.d_model);
        scratch_res_.resize(cfg_.d_model);
        scratch_xz_.resize(2ULL * cfg_.d_inner);
        scratch_u_.resize(cfg_.d_inner);
        scratch_dt_.resize(cfg_.d_inner);
        scratch_y_.resize(cfg_.d_inner);
        scratch_xdbl_.resize(cfg_.dt_rank + 2ULL * cfg_.d_state);
        scratch_logits_.resize(cfg_.raw_vocab_size);
    }

    void parallel_q4_gemv(const Q4Block* W, const float* x, float* y,
                          uint32_t rows, uint32_t cols) noexcept {
        const uint32_t nw = std::min(std::max(1u, rt_.work_runtime().get_stats().active_workers), 64u);
        if (rows < 128 || nw <= 1) {
            hwy_q4_gemv_range(W, x, y, 0, rows, cols);
            return;
        }
        const uint32_t num_tasks = std::min(nw, (rows + 31u) / 32u);
        const uint32_t rows_per_task = (rows + num_tasks - 1u) / num_tasks;

        struct GemvSlice {
            const Q4Block* W;
            const float*   x;
            float*         y;
            uint32_t       r0, r1, cols;
            std::atomic<uint32_t>* rem;
        };
        std::array<GemvSlice, 64> slices{};
        std::atomic<uint32_t> rem{num_tasks};

        for (uint32_t t = 0; t < num_tasks; ++t) {
            const uint32_t r0 = t * rows_per_task;
            const uint32_t r1 = std::min(rows, r0 + rows_per_task);
            slices[t] = GemvSlice{W, x, y, r0, r1, cols, &rem};

            core::OctulipTask task{};
            task.fn = [](void* arg, uint32_t) noexcept {
                auto* s = static_cast<GemvSlice*>(arg);
                hwy_q4_gemv_range(s->W, s->x, s->y, s->r0, s->r1, s->cols);
                s->rem->fetch_sub(1, std::memory_order_release);
            };
            task.arg     = &slices[t];
            task.task_id = t;
            rt_.submit(task, t);
        }
        while (rem.load(std::memory_order_acquire) > 0) {
            core::cpu_relax();
        }
    }

    runtime::CoreRuntimeEngine& rt_;
    MambaHfConfig cfg_{};

    std::vector<Q4Block>         owned_q4_;
std::vector<float>           owned_f32_;
MappedSymphony               mapped_;
std::vector<std::string>     vocab_;

std::span<const Q4Block>     lm_head_w_;
std::span<const float>       embed_w_;
std::span<const float>       final_norm_;
std::vector<MambaHfLayerView> layers_;
std::vector<MambaHfLayerState> states_;

std::vector<float> scratch_x_, scratch_norm_, scratch_res_;
std::vector<float> scratch_xz_, scratch_u_, scratch_dt_, scratch_y_, scratch_xdbl_;
std::vector<float> scratch_logits_;
uint64_t tokens_processed_{0};
bool loaded_{false};
};

} // namespace octulip::bach
