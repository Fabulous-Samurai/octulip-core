#pragma once

// ============================================================================
// ai/bach_engine.hpp — Bach Neuro-Symbolic Mamba + RWKV-6 Symbiosis MoE (v4)
//
// Hedef Mimari: ~2.5B Toplam / ~400M Aktif (A400M) — 8 Oktahedral Uzman
//   - Kuantizasyon : Q4_0 (20B / 32 agirlik = 0.625 B/param; ~1.4 GB)
//   - Hesaplama    : Google Highway SIMD (AVX2/FMA) Q4_0 GEMV + RMSNorm +
//                    satir-dilimli WorkStealingRuntime paralel dagitimi
//   - Depolama     : .symphony v2 (CreateFileMapping/mmap zero-copy yukleme)
//   - Cikarim      : Embedding + LM-Head + Top-K Sampling + Byte/Token uretimi
// ============================================================================

#include "runtime/core_runtime_engine.hpp"
#include "ai/maestro_petri.hpp"
#include <hwy/highway.h>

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

#if defined(_WIN32)
#include "core/win_compat.h"
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace octulip::bach {

namespace hw = hwy::HWY_NAMESPACE;

struct alignas(4) Q4Block {
    float   scale{1.0f};
uint8_t qs[16]{};
};
static_assert(sizeof(Q4Block) == 20);
static_assert(std::is_standard_layout_v<Q4Block>);
static_assert(std::is_trivially_copyable_v<Q4Block>);

struct BachConfig {
    uint32_t vocab_size{256};   // Byte-level test: 256 | A400M-2.5B: 32768 / 65536
    uint32_t d_model{512};      // A400M-2.5B: 768
    uint32_t d_inner{1024};     // A400M-2.5B: 1024
    uint32_t d_state{16};       // Mamba SSM state boyutu
    uint32_t n_heads{8};        // A400M-2.5B: 12
    uint32_t head_dim{64};      // RWKV-6 kafa boyutu
    uint32_t ffn_hidden{1024};  // A400M-2.5B: 8192
    uint32_t n_layers{4};       // A400M-2.5B: 22
    uint32_t n_experts{8};      // Octulip POOL_COUNT = 8 ile birebir
    uint32_t top_k{1};          // 8 uzmandan aktif uzman sayisi (1 veya 2)

    static constexpr BachConfig a400m_2_5b() noexcept {
        BachConfig c{};
        c.vocab_size = 65536;
        c.d_model    = 768;
        c.d_inner    = 1024;
        c.d_state    = 16;
        c.n_heads    = 12;
        c.head_dim   = 64;
        c.ffn_hidden = 8192;
        c.n_layers   = 22;
        c.n_experts  = 8;
        c.top_k      = 1;
        return c;
    }

    [[nodiscard]] uint64_t active_params_per_token() const noexcept {
        const uint64_t rwkv_p  = 5ULL * d_model * d_model;
        const uint64_t mamba_p = 2ULL * d_model * d_inner + d_inner * d_inner + 2ULL * d_inner * d_state;
        const uint64_t moe_p   = static_cast<uint64_t>(top_k) * (2ULL * d_model * ffn_hidden) + n_experts * d_model;
        const uint64_t head_p  = static_cast<uint64_t>(vocab_size) * d_model;
        return static_cast<uint64_t>(n_layers) * (rwkv_p + mamba_p + moe_p) + head_p;
    }

    [[nodiscard]] uint64_t total_params() const noexcept {
        const uint64_t rwkv_p  = 5ULL * d_model * d_model;
        const uint64_t mamba_p = 2ULL * d_model * d_inner + d_inner * d_inner + 2ULL * d_inner * d_state;
        const uint64_t moe_p   = static_cast<uint64_t>(n_experts) * (2ULL * d_model * ffn_hidden) + n_experts * d_model;
        const uint64_t emb_p   = 2ULL * static_cast<uint64_t>(vocab_size) * d_model;
        return static_cast<uint64_t>(n_layers) * (rwkv_p + mamba_p + moe_p) + emb_p;
    }
};

struct SymphonyHeader {
    uint32_t   magic{0x59485053u}; // 'SPHY'
    uint32_t   version{3};         // v3 = Q4_0 + Embedding + LM-Head
    BachConfig cfg{};
    uint64_t   total_q4_blocks{0};
};
static_assert(std::is_standard_layout_v<SymphonyHeader>);
static_assert(std::is_trivially_copyable_v<SymphonyHeader>);

// --- Guvenli aritmetik ve dosya basligi dogrulamasi ---
// Model dosyalari guvenilmeyen girdi sayilir: tum boyutlar tasma kontrollu
// hesaplanir ve dosya boyutuna karsi sinirlandirilir.
[[nodiscard]] constexpr bool checked_mul_u64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a != 0 && b > UINT64_MAX / a) return false;
    out = a * b;
    return true;
}

[[nodiscard]] constexpr bool checked_add_u64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) return false;
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool validate_bach_config(const BachConfig& c) noexcept {
    if (c.d_model == 0 || c.d_inner == 0 || c.ffn_hidden == 0 || c.vocab_size == 0 ||
        c.n_layers == 0 || c.n_heads == 0 || c.d_state == 0 || c.n_experts == 0) {
        return false;
    }
    if (c.n_layers > 512 || c.n_experts > core::POOL_COUNT || c.n_heads > 4096) return false;
    if (c.d_model > 16384 || c.d_inner > 16384 || c.ffn_hidden > 32768 ||
        c.d_state > 4096 || c.vocab_size > 4194304) {
        return false;
    }
    if ((c.d_model % 32) != 0 || (c.d_inner % 32) != 0 || (c.ffn_hidden % 32) != 0) return false;
    if (static_cast<uint64_t>(c.n_heads) * c.head_dim != c.d_model) return false;
    if (c.top_k == 0 || c.top_k > c.n_experts) return false;
    return true;
}

[[nodiscard]] inline bool bach_weight_counts(const BachConfig& c, uint64_t& q4_blocks,
                                             uint64_t& f32_count) noexcept {
    const uint64_t D = c.d_model, I = c.d_inner, S = c.d_state;
    const uint64_t F = c.ffn_hidden, V = c.vocab_size, E = c.n_experts, L = c.n_layers;
    auto madd = [](uint64_t& acc, uint64_t a, uint64_t b, uint64_t mult) noexcept -> bool {
        uint64_t t = 0;
        if (!checked_mul_u64(a, b, t)) return false;
        if (!checked_mul_u64(t, mult, t)) return false;
        return checked_add_u64(acc, t, acc);
    };
    uint64_t layer_q4 = 0;
    if (!madd(layer_q4, D, D, 5) || !madd(layer_q4, I, D, 1) || !madd(layer_q4, I, I, 1) ||
        !madd(layer_q4, S, I, 2) || !madd(layer_q4, D, I, 1) ||
        !madd(layer_q4, E, D, 1) || !madd(layer_q4, E, F, 2 * D)) {
        return false;
    }
    uint64_t total_q4 = 0, lm_head = 0, layer_f32 = 0, total_f32 = 0;
    if (!madd(total_q4, L, layer_q4, 1) || !checked_mul_u64(V, D, lm_head) ||
        !checked_add_u64(total_q4, lm_head / 32, total_q4)) {
        return false;
    }
    if (!checked_add_u64(layer_f32, c.n_heads, layer_f32) || !madd(layer_f32, I, 1, 2) ||
        !madd(layer_f32, D, 1, 3)) {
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

// ============================================================================
// Zero-Copy .symphony Bellek Esleme (Windows MapViewOfFile / Linux mmap)
// ============================================================================
class MappedSymphony {
    public:
    MappedSymphony() = default;
    ~MappedSymphony() { close(); }

    MappedSymphony(const MappedSymphony&)            = delete;
    MappedSymphony& operator=(const MappedSymphony&) = delete;

    [[nodiscard]] bool open(const std::string& path) noexcept {
        close();
        #if defined(_WIN32)
        hFile_ = ::CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile_ == INVALID_HANDLE_VALUE) { hFile_ = nullptr; return false; }

        LARGE_INTEGER sz{};
        if (!::GetFileSizeEx(hFile_, &sz) || sz.QuadPart < static_cast<LONGLONG>(sizeof(SymphonyHeader))) {
            close();
            return false;
        }
        size_ = static_cast<size_t>(sz.QuadPart);

        hMap_ = ::CreateFileMappingA(hFile_, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!hMap_) { close(); return false; }

        view_ = ::MapViewOfFile(hMap_, FILE_MAP_READ, 0, 0, 0);
        if (!view_) { close(); return false; }
        return true;
        #elif defined(__linux__)
        fd_ = ::open(path.c_str(), O_RDONLY);
        if (fd_ < 0) return false;
        struct stat st{};
        if (::fstat(fd_, &st) != 0 || static_cast<size_t>(st.st_size) < sizeof(SymphonyHeader)) {
            close();
            return false;
        }
        size_ = static_cast<size_t>(st.st_size);
        view_ = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd_, 0);
        if (view_ == MAP_FAILED) { view_ = nullptr; close(); return false; }
        return true;
        #else
        (void)path;
        return false;
        #endif
    }

    void close() noexcept {
        #if defined(_WIN32)
        if (view_)  { ::UnmapViewOfFile(view_); view_ = nullptr; }
        if (hMap_)  { ::CloseHandle(hMap_);     hMap_ = nullptr; }
        if (hFile_) { ::CloseHandle(hFile_);    hFile_ = nullptr; }
        #elif defined(__linux__)
        if (view_) { ::munmap(view_, size_); view_ = nullptr; }
        if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
        #endif
        size_ = 0;
    }

    [[nodiscard]] const uint8_t* data() const noexcept { return static_cast<const uint8_t*>(view_); }
    [[nodiscard]] size_t size() const noexcept { return size_; }

    private:
    #if defined(_WIN32)
    HANDLE hFile_{nullptr};
    HANDLE hMap_{nullptr};
    #elif defined(__linux__)
    int fd_{-1};
    #endif
    void*  view_{nullptr};
    size_t size_{0};
};

// ============================================================================
// Google Highway SIMD Q4_0 Cekirdekleri + RMSNorm
// ============================================================================
inline void quantize_f32_to_q4(const float* src, Q4Block* dst, size_t n) noexcept {
    const size_t blocks = n / 32;
    for (size_t b = 0; b < blocks; ++b) {
        const float* s = src + b * 32;
        float amax = 0.0f;
        for (size_t i = 0; i < 32; ++i) {
            const float a = std::fabs(s[i]);
            if (a > amax) amax = a;
        }
        const float scale = (amax > 1e-12f) ? (amax / 7.0f) : 1.0f;
        const float inv   = 1.0f / scale;
        dst[b].scale = scale;
        for (size_t i = 0; i < 16; ++i) {
            const int32_t q0 = std::clamp(static_cast<int32_t>(std::lround(s[i] * inv)), -8, 7) + 8;
            const int32_t q1 = std::clamp(static_cast<int32_t>(std::lround(s[i + 16] * inv)), -8, 7) + 8;
            dst[b].qs[i] = static_cast<uint8_t>(q0 | (q1 << 4));
        }
    }
}

inline float hwy_q4_dot(const Q4Block* w_blocks, const float* x, size_t cols) noexcept {
    const hw::ScalableTag<float> df;
    const hw::Rebind<uint8_t, decltype(df)> du8;
    const hw::Rebind<int32_t, decltype(df)> di32;
    const size_t N = hw::Lanes(df);
    const size_t blocks = cols / 32;

    const auto mask_lo = hw::Set(du8, uint8_t{0x0F});
    const auto zero_pt = hw::Set(df, 8.0f);

    float total = 0.0f;
    for (size_t b = 0; b < blocks; ++b) {
        const Q4Block& blk = w_blocks[b];
        const float* xb = x + b * 32;
        auto acc0 = hw::Zero(df);
        auto acc1 = hw::Zero(df);

        for (size_t k = 0; k < 16; k += N) {
            const auto vb  = hw::LoadU(du8, blk.qs + k);
            const auto vlo = hw::Sub(hw::ConvertTo(df, hw::PromoteTo(di32, hw::And(vb, mask_lo))), zero_pt);
            const auto vhi = hw::Sub(hw::ConvertTo(df, hw::PromoteTo(di32, hw::ShiftRight<4>(vb))), zero_pt);
            acc0 = hw::MulAdd(vlo, hw::LoadU(df, xb + k), acc0);
            acc1 = hw::MulAdd(vhi, hw::LoadU(df, xb + 16 + k), acc1);
        }
        total += blk.scale * hw::ReduceSum(df, hw::Add(acc0, acc1));
    }
    return total;
}

inline void hwy_q4_gemv_range(const Q4Block* W, const float* x, float* y,
                              uint32_t row_start, uint32_t row_end, uint32_t cols) noexcept {
    const size_t blocks_per_row = cols / 32;
    for (uint32_t r = row_start; r < row_end; ++r) {
        y[r] = hwy_q4_dot(W + static_cast<size_t>(r) * blocks_per_row, x, cols);
    }
}

inline void rmsnorm_f32(const float* x, const float* w, float* out, uint32_t n) noexcept {
    const hw::ScalableTag<float> df;
    const size_t N = hw::Lanes(df);
    auto acc = hw::Zero(df);
    uint32_t i = 0;
    for (; i + N <= n; i += static_cast<uint32_t>(N)) {
        const auto vx = hw::LoadU(df, x + i);
        acc = hw::MulAdd(vx, vx, acc);
    }
    float ss = hw::ReduceSum(df, acc);
    for (; i < n; ++i) ss += x[i] * x[i];
    const float inv_rms = 1.0f / std::sqrt(ss / static_cast<float>(n) + 1e-5f);
    for (uint32_t j = 0; j < n; ++j) {
        out[j] = x[j] * inv_rms * w[j];
    }
}

inline float silu_f32(float x) noexcept {
    return x / (1.0f + std::exp(-x));
}

// ============================================================================
// Katman Gorunumleri (Span tabanli — hem vector hem zero-copy mmap destekler)
// ============================================================================
struct BachLayerViewQ4 {
    std::span<const Q4Block> rwkv_wr, rwkv_wk, rwkv_wv, rwkv_wg, rwkv_wo;
    std::span<const float>   rwkv_decay;

    std::span<const Q4Block> mamba_in_w, mamba_dt_w, mamba_b_w, mamba_c_w, mamba_out_w;
    std::span<const float>   mamba_a_log, mamba_d;

    std::span<const Q4Block> router_w;
    std::array<std::span<const Q4Block>, core::POOL_COUNT> expert_w1;
    std::array<std::span<const Q4Block>, core::POOL_COUNT> expert_w2;

    std::span<const float> norm_rwkv, norm_mamba, norm_moe;
};

struct BachLayerState {
    std::vector<float> rwkv_prev_x;
    std::vector<float> rwkv_wkv;
    std::vector<float> mamba_h;
};

class BachEngine {
    public:
    explicit BachEngine(runtime::CoreRuntimeEngine& rt_engine, BachConfig cfg = {})
    : rt_(rt_engine), cfg_(cfg) {}

    [[nodiscard]] bool initialize_weights(uint32_t seed = 42) {
        if (!validate_bach_config(cfg_)) return false;
        uint64_t q4_total = 0, f32_total = 0;
        if (!bach_weight_counts(cfg_, q4_total, f32_total)) return false;
        mapped_file_.close();

        const uint32_t D = cfg_.d_model;
        const uint32_t I = cfg_.d_inner;
        const uint32_t S = cfg_.d_state;
        const uint32_t F = cfg_.ffn_hidden;
        const uint32_t V = cfg_.vocab_size;

        // Tum Q4 blok sayisini ve float parametre sayisini hesapla (tasma kontrollu)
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
        size_t q4_cur = 0;
        size_t f32_cur = 0;

        auto alloc_q4 = [&](size_t weights_n, float scale) -> std::span<const Q4Block> {
            const size_t blks = weights_n / 32;
            tmp.resize(weights_n);
            for (size_t i = 0; i < weights_n; ++i) tmp[i] = next_w(scale);
            quantize_f32_to_q4(tmp.data(), &owned_q4_[q4_cur], weights_n);
            std::span<const Q4Block> sp(&owned_q4_[q4_cur], blks);
            q4_cur += blks;
            return sp;
        };

        auto alloc_f32 = [&](size_t n, float init_val, bool random_init = false, float scale = 0.02f) -> std::span<const float> {
            for (size_t i = 0; i < n; ++i) {
                owned_f32_[f32_cur + i] = random_init ? next_w(scale) : init_val;
            }
            std::span<const float> sp(&owned_f32_[f32_cur], n);
            f32_cur += n;
            return sp;
        };

        const float s_d = 1.0f / std::sqrt(static_cast<float>(D));
        const float s_i = 1.0f / std::sqrt(static_cast<float>(I));
        const float s_f = 1.0f / std::sqrt(static_cast<float>(F));

        embed_table_ = alloc_f32(static_cast<size_t>(V) * D, 0.0f, true, s_d);
        final_norm_  = alloc_f32(D, 1.0f);
        lm_head_w_   = alloc_q4(static_cast<size_t>(V) * D, s_d);

        layers_.resize(cfg_.n_layers);
        for (uint32_t l = 0; l < cfg_.n_layers; ++l) {
            auto& lw = layers_[l];
            lw.rwkv_wr     = alloc_q4(D * D, s_d);
            lw.rwkv_wk     = alloc_q4(D * D, s_d);
            lw.rwkv_wv     = alloc_q4(D * D, s_d);
            lw.rwkv_wg     = alloc_q4(D * D, s_d);
            lw.rwkv_wo     = alloc_q4(D * D, s_d);
            lw.rwkv_decay  = alloc_f32(cfg_.n_heads, -0.5f);

            lw.mamba_in_w  = alloc_q4(I * D, s_d);
            lw.mamba_dt_w  = alloc_q4(I * I, s_i);
            lw.mamba_b_w   = alloc_q4(S * I, s_i);
            lw.mamba_c_w   = alloc_q4(S * I, s_i);
            lw.mamba_a_log = alloc_f32(I, -1.0f);
            lw.mamba_d     = alloc_f32(I, 1.0f);
            lw.mamba_out_w = alloc_q4(D * I, s_i);

            lw.router_w    = alloc_q4(cfg_.n_experts * D, s_d);
            for (uint32_t e = 0; e < cfg_.n_experts; ++e) {
                lw.expert_w1[e] = alloc_q4(F * D, s_d);
                lw.expert_w2[e] = alloc_q4(D * F, s_f);
            }

            lw.norm_rwkv  = alloc_f32(D, 1.0f);
            lw.norm_mamba = alloc_f32(D, 1.0f);
            lw.norm_moe   = alloc_f32(D, 1.0f);
        }

        allocate_runtime_state();
        return true;
    }

    // .symphony v3 ikili dosyasini kaydet
    [[nodiscard]] bool save_symphony(const std::string& path) const {
        if (owned_q4_.empty() || owned_f32_.empty()) return false;
        FILE* fp = std::fopen(path.c_str(), "wb");
        if (!fp) return false;

        SymphonyHeader hdr{};
        hdr.cfg = cfg_;
        hdr.total_q4_blocks = owned_q4_.size();
        std::fwrite(&hdr, sizeof(hdr), 1, fp);
        std::fwrite(owned_q4_.data(), sizeof(Q4Block), owned_q4_.size(), fp);
        std::fwrite(owned_f32_.data(), sizeof(float), owned_f32_.size(), fp);
        std::fclose(fp);
        return true;
    }

    // Zero-Copy mmap yukleme: 1.4 GB modeli OS heap'ine kopyalamadan baglar
    [[nodiscard]] bool load_symphony_mmap(const std::string& path) {
        if (!mapped_file_.open(path)) return false;
        if (mapped_file_.size() < sizeof(SymphonyHeader)) return false;

        SymphonyHeader hdr{};
        std::memcpy(&hdr, mapped_file_.data(), sizeof(hdr));
        if (hdr.magic != 0x59485053u || hdr.version != 3) {
            mapped_file_.close();
            return false;
        }
        if (!validate_bach_config(hdr.cfg)) {
            mapped_file_.close();
            return false;
        }
        cfg_ = hdr.cfg;

        const uint32_t D = cfg_.d_model;
        const uint32_t I = cfg_.d_inner;
        const uint32_t S = cfg_.d_state;
        const uint32_t F = cfg_.ffn_hidden;
        const uint32_t V = cfg_.vocab_size;

        uint64_t total_q4 = 0, total_f32 = 0;
        if (!bach_weight_counts(cfg_, total_q4, total_f32) || hdr.total_q4_blocks != total_q4) {
            mapped_file_.close();
            return false;
        }
        uint64_t q4_bytes = 0, f32_bytes = 0, expected_bytes = 0;
        if (!checked_mul_u64(total_q4, sizeof(Q4Block), q4_bytes) ||
            !checked_mul_u64(total_f32, sizeof(float), f32_bytes) ||
            !checked_add_u64(sizeof(SymphonyHeader), q4_bytes, expected_bytes) ||
            !checked_add_u64(expected_bytes, f32_bytes, expected_bytes) ||
            mapped_file_.size() < expected_bytes) {
            mapped_file_.close();
            return false;
        }

        owned_q4_.clear();
        owned_f32_.clear();

        const auto* q4_base  = reinterpret_cast<const Q4Block*>(mapped_file_.data() + sizeof(SymphonyHeader));
        const auto* f32_base = reinterpret_cast<const float*>(q4_base + total_q4);

        size_t q4_cur = 0, f32_cur = 0;
        auto map_q4  = [&](size_t weights_n) {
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

        embed_table_ = map_f32(static_cast<size_t>(V) * D);
        final_norm_  = map_f32(D);
        lm_head_w_   = map_q4(static_cast<size_t>(V) * D);

        layers_.resize(cfg_.n_layers);
        for (uint32_t l = 0; l < cfg_.n_layers; ++l) {
            auto& lw = layers_[l];
            lw.rwkv_wr     = map_q4(D * D);
            lw.rwkv_wk     = map_q4(D * D);
            lw.rwkv_wv     = map_q4(D * D);
            lw.rwkv_wg     = map_q4(D * D);
            lw.rwkv_wo     = map_q4(D * D);
            lw.rwkv_decay  = map_f32(cfg_.n_heads);

            lw.mamba_in_w  = map_q4(I * D);
            lw.mamba_dt_w  = map_q4(I * I);
            lw.mamba_b_w   = map_q4(S * I);
            lw.mamba_c_w   = map_q4(S * I);
            lw.mamba_a_log = map_f32(I);
            lw.mamba_d     = map_f32(I);
            lw.mamba_out_w = map_q4(D * I);

            lw.router_w    = map_q4(cfg_.n_experts * D);
            for (uint32_t e = 0; e < cfg_.n_experts; ++e) {
                lw.expert_w1[e] = map_q4(F * D);
                lw.expert_w2[e] = map_q4(D * F);
            }

            lw.norm_rwkv  = map_f32(D);
            lw.norm_mamba = map_f32(D);
            lw.norm_moe   = map_f32(D);
        }

        allocate_runtime_state();
        return true;
    }

    void reset_state() noexcept {
        for (auto& st : states_) {
            std::fill(st.rwkv_prev_x.begin(), st.rwkv_prev_x.end(), 0.0f);
            std::fill(st.rwkv_wkv.begin(),    st.rwkv_wkv.end(),    0.0f);
            std::fill(st.mamba_h.begin(),     st.mamba_h.end(),     0.0f);
        }
    }

    // Ham embedding ileri gecisi
    void step_token(std::span<const float> input_emb, std::span<float> output_emb) {
        const uint32_t D = cfg_.d_model;
        std::memcpy(scratch_x_.data(), input_emb.data(), D * sizeof(float));

        const auto t0 = std::chrono::steady_clock::now();
        for (uint32_t l = 0; l < cfg_.n_layers; ++l) {
            run_rwkv6_step(l);
            run_mamba_step(l);
            run_moe_step(l);
        }
        std::memcpy(output_emb.data(), scratch_x_.data(), D * sizeof(float));

        const auto t1 = std::chrono::steady_clock::now();
        last_step_us_ = std::chrono::duration<float, std::micro>(t1 - t0).count();
        rt_.record_epoch_telemetry(last_step_us_, 0);
        ++tokens_processed_;
    }

    // Tam token uretimi: Token ID -> Transformer/SSM -> Final RMSNorm -> Q4 LM-Head Logits
    std::span<const float> step_token_id(uint32_t token_id) {
        const uint32_t D = cfg_.d_model;
        const uint32_t tid = token_id % cfg_.vocab_size;
        const float* emb = &embed_table_[static_cast<size_t>(tid) * D];
        std::memcpy(scratch_x_.data(), emb, D * sizeof(float));

        const auto t0 = std::chrono::steady_clock::now();
        for (uint32_t l = 0; l < cfg_.n_layers; ++l) {
            run_rwkv6_step(l);
            run_mamba_step(l);
            run_moe_step(l);
        }
        rmsnorm_f32(scratch_x_.data(), final_norm_.data(), scratch_norm_.data(), D);
        parallel_q4_gemv(lm_head_w_.data(), scratch_norm_.data(), scratch_logits_.data(), cfg_.vocab_size, D);

        const auto t1 = std::chrono::steady_clock::now();
        last_step_us_ = std::chrono::duration<float, std::micro>(t1 - t0).count();
        rt_.record_epoch_telemetry(last_step_us_, 0);
        ++tokens_processed_;
        return scratch_logits_;
    }

    // Deterministik Top-K + Temperature ornekleme
    [[nodiscard]] uint32_t sample_top_k(std::span<const float> logits,
                                        float temperature = 0.8f,
                                        uint32_t top_k = 8) noexcept {
        if (logits.empty()) return 0;
        if (temperature <= 1e-4f || top_k <= 1) {
            return static_cast<uint32_t>(
                std::max_element(logits.begin(), logits.end()) - logits.begin());
        }

        const uint32_t k = std::min<uint32_t>(
            32u, std::min<uint32_t>(top_k, static_cast<uint32_t>(logits.size())));
        std::array<std::pair<float, uint32_t>, 32> best{};
        for (uint32_t i = 0; i < k; ++i) best[i] = {-1e30f, 0};

        for (uint32_t i = 0; i < static_cast<uint32_t>(logits.size()); ++i) {
            const float v = logits[i];
            if (v > best[k - 1].first) {
                best[k - 1] = {v, i};
                for (uint32_t j = k - 1; j > 0 && best[j].first > best[j - 1].first; --j) {
                    std::swap(best[j], best[j - 1]);
                }
            }
        }

        const float max_l = best[0].first;
        float sum = 0.0f;
        for (uint32_t i = 0; i < k; ++i) {
            best[i].first = std::exp((best[i].first - max_l) / temperature);
            sum += best[i].first;
        }

        sample_rng_ ^= sample_rng_ >> 12; sample_rng_ ^= sample_rng_ << 25; sample_rng_ ^= sample_rng_ >> 27;
        const float r = static_cast<float>((sample_rng_ * 0x2545F4914F6CDD1DULL) >> 40) / 16777216.0f * sum;
        float acc = 0.0f;
        for (uint32_t i = 0; i < k; ++i) {
            acc += best[i].first;
            if (acc >= r) return best[i].second;
        }
        return best[0].second;
    }

    // Byte-level / Token-ID otoregresif uretim dongusu
    std::vector<uint32_t> generate_tokens(std::span<const uint32_t> prompt,
                                          uint32_t max_new_tokens,
                                          float temperature = 0.8f,
                                          uint32_t top_k = 8) {
        std::span<const float> logits;
        for (uint32_t tok : prompt) {
            logits = step_token_id(tok);
        }
        std::vector<uint32_t> out;
        out.reserve(max_new_tokens);
        for (uint32_t i = 0; i < max_new_tokens; ++i) {
            const uint32_t next_tok = sample_top_k(logits, temperature, top_k);
            out.push_back(next_tok);
            logits = step_token_id(next_tok);
        }
        return out;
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

    [[nodiscard]] uint64_t tokens_processed() const noexcept { return tokens_processed_; }
    [[nodiscard]] const std::array<uint64_t, core::POOL_COUNT>& expert_hits() const noexcept { return expert_hits_; }
    [[nodiscard]] const BachConfig& config() const noexcept { return cfg_; }
    [[nodiscard]] bool is_mmap_backed() const noexcept { return mapped_file_.data() != nullptr; }
    [[nodiscard]] ai::MaestroPetriNet& maestro() noexcept { return maestro_; }

    private:
    void allocate_runtime_state() {
        const uint32_t D = cfg_.d_model;
        const uint32_t I = cfg_.d_inner;
        const uint32_t S = cfg_.d_state;
        const uint32_t F = cfg_.ffn_hidden;

        states_.resize(cfg_.n_layers);
        for (auto& st : states_) {
            st.rwkv_prev_x.assign(D, 0.0f);
            st.rwkv_wkv.assign(static_cast<size_t>(cfg_.n_heads) * cfg_.head_dim * cfg_.head_dim, 0.0f);
            st.mamba_h.assign(static_cast<size_t>(I) * S, 0.0f);
        }

        scratch_x_.resize(D);
        scratch_norm_.resize(D);
        scratch_r_.resize(D);
        scratch_k_.resize(D);
        scratch_v_.resize(D);
        scratch_g_.resize(D);
        scratch_out_.resize(D);
        scratch_in_.resize(I);
        scratch_dt_.resize(I);
        scratch_b_.resize(S);
        scratch_c_.resize(S);
        scratch_ssm_y_.resize(I);
        scratch_router_.resize(cfg_.n_experts);
        scratch_logits_.resize(cfg_.vocab_size);
        scratch_ffn_h_[0].resize(F);
        scratch_ffn_h_[1].resize(F);
        scratch_ffn_out_[0].resize(D);
        scratch_ffn_out_[1].resize(D);
        expert_hits_.fill(0);
    }

    void run_rwkv6_step(uint32_t layer_idx) noexcept {
        const auto& lw = layers_[layer_idx];
        auto& st       = states_[layer_idx];
        const uint32_t D = cfg_.d_model;

        rmsnorm_f32(scratch_x_.data(), lw.norm_rwkv.data(), scratch_norm_.data(), D);
        for (uint32_t i = 0; i < D; ++i) {
            const float x_cur = scratch_norm_[i];
            scratch_out_[i]   = 0.5f * x_cur + 0.5f * st.rwkv_prev_x[i];
            st.rwkv_prev_x[i] = x_cur;
        }

        parallel_q4_gemv(lw.rwkv_wr.data(), scratch_out_.data(), scratch_r_.data(), D, D);
        parallel_q4_gemv(lw.rwkv_wk.data(), scratch_out_.data(), scratch_k_.data(), D, D);
        parallel_q4_gemv(lw.rwkv_wv.data(), scratch_out_.data(), scratch_v_.data(), D, D);
        parallel_q4_gemv(lw.rwkv_wg.data(), scratch_out_.data(), scratch_g_.data(), D, D);

        const uint32_t H = cfg_.n_heads;
        const uint32_t K = cfg_.head_dim;
        for (uint32_t h = 0; h < H; ++h) {
            const float w_decay = std::exp(-std::exp(lw.rwkv_decay[h]));
            float* wkv = &st.rwkv_wkv[static_cast<size_t>(h) * K * K];
            const float* rh = &scratch_r_[h * K];
            const float* kh = &scratch_k_[h * K];
            const float* vh = &scratch_v_[h * K];
            float* yh       = &scratch_out_[h * K];

            for (uint32_t i = 0; i < K; ++i) {
                float acc = 0.0f;
                float* row = wkv + static_cast<size_t>(i) * K;
                for (uint32_t j = 0; j < K; ++j) {
                    const float kv = kh[j] * vh[i];
                    acc += rh[j] * (row[j] + kv);
                    row[j] = row[j] * w_decay + kv;
                }
                yh[i] = acc * silu_f32(scratch_g_[h * K + i]);
            }
        }

        parallel_q4_gemv(lw.rwkv_wo.data(), scratch_out_.data(), scratch_r_.data(), D, D);
        for (uint32_t i = 0; i < D; ++i) scratch_x_[i] += scratch_r_[i];
    }

    void run_mamba_step(uint32_t layer_idx) noexcept {
        const auto& lw = layers_[layer_idx];
        auto& st       = states_[layer_idx];
        const uint32_t D = cfg_.d_model;
        const uint32_t I = cfg_.d_inner;
        const uint32_t S = cfg_.d_state;

        rmsnorm_f32(scratch_x_.data(), lw.norm_mamba.data(), scratch_norm_.data(), D);
        parallel_q4_gemv(lw.mamba_in_w.data(), scratch_norm_.data(), scratch_in_.data(), I, D);
        for (uint32_t i = 0; i < I; ++i) scratch_in_[i] = silu_f32(scratch_in_[i]);

        parallel_q4_gemv(lw.mamba_dt_w.data(), scratch_in_.data(), scratch_dt_.data(), I, I);
        hwy_q4_gemv_range(lw.mamba_b_w.data(), scratch_in_.data(), scratch_b_.data(), 0, S, I);
        hwy_q4_gemv_range(lw.mamba_c_w.data(), scratch_in_.data(), scratch_c_.data(), 0, S, I);

        for (uint32_t i = 0; i < I; ++i) {
            const float dt = std::log1p(std::exp(std::clamp(scratch_dt_[i], -10.0f, 10.0f)));
            const float a  = -std::exp(lw.mamba_a_log[i]);
            const float dA = std::exp(dt * a);
            const float u  = scratch_in_[i];

            float* h_row = &st.mamba_h[static_cast<size_t>(i) * S];
            float y_acc = 0.0f;
            for (uint32_t s = 0; s < S; ++s) {
                h_row[s] = h_row[s] * dA + dt * scratch_b_[s] * u;
                y_acc   += h_row[s] * scratch_c_[s];
            }
            scratch_ssm_y_[i] = y_acc + lw.mamba_d[i] * u;
        }

        parallel_q4_gemv(lw.mamba_out_w.data(), scratch_ssm_y_.data(), scratch_out_.data(), D, I);
        for (uint32_t i = 0; i < D; ++i) scratch_x_[i] += scratch_out_[i];
    }

    void run_moe_step(uint32_t layer_idx) noexcept {
        const auto& lw   = layers_[layer_idx];
        const uint32_t D = cfg_.d_model;
        const uint32_t F = cfg_.ffn_hidden;
        const uint32_t n_exp = std::min(cfg_.n_experts, static_cast<uint32_t>(core::POOL_COUNT));
        if (n_exp == 0) return;

        rmsnorm_f32(scratch_x_.data(), lw.norm_moe.data(), scratch_norm_.data(), D);
        hwy_q4_gemv_range(lw.router_w.data(), scratch_norm_.data(), scratch_router_.data(), 0, n_exp, D);

        std::array<float, core::POOL_COUNT> scores{};
        scores.fill(-1e30f);
        for (uint32_t e = 0; e < n_exp; ++e) scores[e] = scratch_router_[e];

        const auto dec = maestro_.route_token(scores, last_step_us_);
        if (dec.active_count == 0) {
            maestro_.complete_token(dec);
            return;
        }
        const uint32_t e0 = std::min<uint32_t>(dec.primary_expert, n_exp - 1);
        const uint32_t e1 = std::min<uint32_t>(dec.secondary_expert, n_exp - 1);

        if (dec.active_count <= 1 || n_exp <= 1 || e1 == e0) {
            ++expert_hits_[e0];
            parallel_q4_gemv(lw.expert_w1[e0].data(), scratch_norm_.data(), scratch_ffn_h_[0].data(), F, D);
            for (uint32_t i = 0; i < F; ++i) scratch_ffn_h_[0][i] = silu_f32(scratch_ffn_h_[0][i]);
            parallel_q4_gemv(lw.expert_w2[e0].data(), scratch_ffn_h_[0].data(), scratch_ffn_out_[0].data(), D, F);
            for (uint32_t i = 0; i < D; ++i) scratch_x_[i] += scratch_ffn_out_[0][i];
            maestro_.complete_token(dec);
            return;
        }

        const float m  = std::max(scratch_router_[e0], scratch_router_[e1]);
        const float p0 = std::exp(scratch_router_[e0] - m);
        const float p1 = std::exp(scratch_router_[e1] - m);
        const float w0 = p0 / (p0 + p1);
        const float w1 = p1 / (p0 + p1);

        ++expert_hits_[e0];
        ++expert_hits_[e1];

        const std::array<uint32_t, 2> experts{e0, e1};
        for (int k = 0; k < 2; ++k) {
            const uint32_t eid = experts[k];
            parallel_q4_gemv(lw.expert_w1[eid].data(), scratch_norm_.data(), scratch_ffn_h_[k].data(), F, D);
            for (uint32_t i = 0; i < F; ++i) scratch_ffn_h_[k][i] = silu_f32(scratch_ffn_h_[k][i]);
            parallel_q4_gemv(lw.expert_w2[eid].data(), scratch_ffn_h_[k].data(), scratch_ffn_out_[k].data(), D, F);
        }

        for (uint32_t i = 0; i < D; ++i) {
            scratch_x_[i] += w0 * scratch_ffn_out_[0][i] + w1 * scratch_ffn_out_[1][i];
        }
        maestro_.complete_token(dec);
    }

    runtime::CoreRuntimeEngine& rt_;
    BachConfig cfg_;

    std::vector<Q4Block>         owned_q4_;
    std::vector<float>           owned_f32_;
    MappedSymphony               mapped_file_;

    std::span<const float>       embed_table_;
    std::span<const float>       final_norm_;
    std::span<const Q4Block>     lm_head_w_;
    std::vector<BachLayerViewQ4> layers_;
    std::vector<BachLayerState>  states_;

    std::vector<float> scratch_x_, scratch_norm_, scratch_r_, scratch_k_, scratch_v_, scratch_g_, scratch_out_;
    std::vector<float> scratch_in_, scratch_dt_, scratch_b_, scratch_c_, scratch_ssm_y_;
    std::vector<float> scratch_router_, scratch_logits_;
    std::array<std::vector<float>, 2> scratch_ffn_h_;
    std::array<std::vector<float>, 2> scratch_ffn_out_;

    ai::MaestroPetriNet maestro_{};
    float last_step_us_{0.0f};
uint64_t tokens_processed_{0};
uint64_t sample_rng_{0x9E3779B97F4A7C15ULL};
std::array<uint64_t, core::POOL_COUNT> expert_hits_{};
};

} // namespace octulip::bach
