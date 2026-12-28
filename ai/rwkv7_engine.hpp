#pragma once

// ============================================================================
// ai/rwkv7_engine.hpp — RWKV-7 "Goose" (RWKV7ForCausalLM) Q4_0 C++26 Motoru
//
// fla-hub/rwkv7-0.4B-world mimarisi ile tensor ve denklem bazinda birebir uyumlu:
//   - .symphony v5 (mmap zero-copy): Q4_0 projeksiyonlar + F32 LoRA/Norm +
//     BF16 Embeddings + gomulu RWKV World vocab.txt (greedy longest-match trie)
//   - Pre-norm (yalnizca Layer 0) -> AttnNorm -> Token-Shift -> r/k/v/w/a/g
//     -> v_first cross-layer mixing -> Generalized Delta Rule (fp32 state)
//     -> GroupNorm(16, eps=64*1e-5) + r_k bonus -> g*o_proj -> FFN (sqrelu)
//   - Google Highway SIMD (AVX2/FMA) + Octulip WorkStealingRuntime paralelligi
// ============================================================================

#include "runtime/core_runtime_engine.hpp"
#include "ai/bach_engine.hpp" // Q4Block, MappedSymphony, hwy_q4_gemv_range

#include <hwy/highway.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace octulip::bach {

template <typename T>
concept RwkvPod = std::is_standard_layout_v<T> && std::is_trivially_copyable_v<T>;

struct Rwkv7Config {
    uint32_t vocab_size{65536};
    uint32_t hidden_size{1024};
    uint32_t intermediate_size{4096};
    uint32_t num_layers{24};
    uint32_t num_heads{16};
    uint32_t head_dim{64};
    uint32_t w_lora_dim{64};
    uint32_t a_lora_dim{64};
    uint32_t g_lora_dim{128};
    uint32_t v_lora_dim{32};
    float    norm_eps{1e-5f};
};
static_assert(RwkvPod<Rwkv7Config>);

#pragma pack(push, 1)
struct SymphonyV5Header {
    uint32_t    magic{0x59485053u}; // 'SPHY'
    uint32_t    version{5};         // v5 = RWKV-7 Q4_0 + BF16 Emb + F32 LoRA/Norm + Vocab
    Rwkv7Config cfg{};
    uint64_t    total_q4_blocks{0};
uint64_t    total_f32_count{0};
uint64_t    total_bf16_emb{0};
uint64_t    vocab_blob_bytes{0};
};
#pragma pack(pop)
static_assert(sizeof(SymphonyV5Header) == 84, "Packed SymphonyV5Header 84 bayt olmalidir!");
static_assert(RwkvPod<SymphonyV5Header>);

[[nodiscard]] constexpr bool validate_rwkv7_config(const Rwkv7Config& c) noexcept {
    if (c.vocab_size == 0 || c.hidden_size == 0 || c.intermediate_size == 0 ||
        c.num_layers == 0 || c.num_heads == 0 || c.head_dim == 0 || c.head_dim > 64) {
        return false;
    }
    if (c.num_layers > 512 || c.hidden_size > 16384 || c.intermediate_size > 16384 ||
        c.vocab_size > 4194304 || c.w_lora_dim > 4096 || c.a_lora_dim > 4096 ||
        c.g_lora_dim > 4096 || c.v_lora_dim > 4096) {
        return false;
    }
    if ((c.hidden_size % 32) != 0 || (c.intermediate_size % 32) != 0) return false;
    if (static_cast<uint64_t>(c.num_heads) * c.head_dim != c.hidden_size) return false;
    return true;
}

// ============================================================================
// RWKV World Greedy Longest-Match Trie Tokenizer (vocab.txt gomulu parser)
// ============================================================================
class RwkvWorldTokenizer {
public:
    bool load_from_blob(std::string_view blob) {
        id_to_bytes_.clear();
        nodes_.clear();
        nodes_.push_back(TrieNode{});

        // Ilk satira bakarak formati algila:
        //   Format 1 (Klasik): "<id> <repr> [<len>]" (ornek: 0 '<|endoftext|>' 13)
        //   Format 2 (HF FLA): Satir indeksi == token ID (satir 0: <|rwkv_tokenizer_end_of_text|>, satir 1: b'\x00', ...)
        size_t first_eol = blob.find('\n');
        std::string_view first_line = blob.substr(0, first_eol == std::string_view::npos ? blob.size() : first_eol);
        if (!first_line.empty() && first_line.back() == '\r') first_line.remove_suffix(1);

        bool indexed_format = false;
        if (size_t sp = first_line.find(' '); sp != std::string_view::npos && sp > 0) {
            indexed_format = true;
            for (char c : first_line.substr(0, sp)) {
                if (c < '0' || c > '9') { indexed_format = false; break; }
            }
            if (indexed_format && sp + 1 < first_line.size()) {
                char q = first_line[sp + 1];
                if (q != '\'' && q != '"' && q != 'b') indexed_format = false;
            }
        }

        constexpr uint32_t kMaxVocabId = (1u << 20);
        std::unordered_map<uint32_t, std::string> parsed;
        uint32_t max_id = 0;
        uint32_t line_idx = 0;

        size_t pos = 0;
        while (pos < blob.size()) {
            size_t eol = blob.find('\n', pos);
            if (eol == std::string_view::npos) eol = blob.size();
            std::string_view line = blob.substr(pos, eol - pos);
            pos = eol + 1;

            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (line.empty()) continue;

            uint32_t id = line_idx++;
            std::string tok;

            if (indexed_format) {
                size_t sp1 = line.find_first_of(" \t");
                if (sp1 == std::string_view::npos) continue;
                uint32_t pid = 0;
                bool pid_ok = true;
                for (char c : line.substr(0, sp1)) {
                    if (c < '0' || c > '9') { pid_ok = false; break; }
                    const uint32_t digit = static_cast<uint32_t>(c - '0');
                    if (pid > (kMaxVocabId - 1u - digit) / 10u) { pid_ok = false; break; }
                    pid = pid * 10u + digit;
                }
                if (!pid_ok) continue;
                id = pid;

                std::string_view rest = line.substr(sp1 + 1);
                while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
                size_t sp2 = rest.rfind(' ');
                std::string_view lit = rest;
                if (sp2 != std::string_view::npos) {
                    std::string_view tail = rest.substr(sp2 + 1);
                    bool all_digits = !tail.empty();
                    for (char c : tail) {
                        if (c < '0' || c > '9') { all_digits = false; break; }
                    }
                    if (all_digits) {
                        lit = rest.substr(0, sp2);
                        while (!lit.empty() && lit.back() == ' ') lit.remove_suffix(1);
                    }
                }
                tok = parse_python_literal(lit);
            } else {
                const bool is_py_lit =
                (line.size() >= 2 && (line.front() == '\'' || line.front() == '"') && line.back() == line.front()) ||
                (line.size() >= 3 && line[0] == 'b' && (line[1] == '\'' || line[1] == '"') && line.back() == line[1]);
                tok = is_py_lit ? parse_python_literal(line) : std::string(line);
            }

            if (id >= kMaxVocabId) continue;
            if (id > max_id) max_id = id;
            parsed[id] = std::move(tok);
        }

        if (parsed.empty() || max_id >= kMaxVocabId) return false;
        id_to_bytes_.resize(static_cast<size_t>(max_id) + 1);
        for (auto& [id, bytes] : parsed) {
            id_to_bytes_[id] = bytes;
            if (id > 0 && !bytes.empty()) insert_trie(bytes, static_cast<int32_t>(id));
        }
        return true;
    }

    [[nodiscard]] std::vector<uint32_t> encode(std::string_view text) const {
        std::vector<uint32_t> out;
        if (nodes_.empty() || text.empty()) return out;

        size_t i = 0;
        while (i < text.size()) {
            int32_t cur = 0;
            int32_t best_id = -1;
            size_t best_len = 0;
            size_t j = i;
            while (j < text.size()) {
                const uint8_t b = static_cast<uint8_t>(text[j]);
                const int32_t nxt = find_child(cur, b);
                if (nxt < 0) break;
                cur = nxt;
                ++j;
                if (nodes_[cur].token_id >= 0) {
                    best_id = nodes_[cur].token_id;
                    best_len = j - i;
                }
            }
            if (best_id >= 0 && best_len > 0) {
                out.push_back(static_cast<uint32_t>(best_id));
                i += best_len;
            } else {
                // Tek baytlik fallback (RWKV World'de 1..256 arasi ham baytlar mevcuttur)
                const uint8_t b = static_cast<uint8_t>(text[i]);
                const int32_t root_nxt = find_child(0, b);
                if (root_nxt >= 0 && nodes_[root_nxt].token_id >= 0) {
                    out.push_back(static_cast<uint32_t>(nodes_[root_nxt].token_id));
                }
                ++i;
            }
        }
        return out;
    }

    [[nodiscard]] std::string decode_token(uint32_t id) const {
        if (id >= id_to_bytes_.size()) return {};
        return id_to_bytes_[id];
    }

    [[nodiscard]] std::string decode(std::span<const uint32_t> ids) const {
        std::string s;
        for (uint32_t id : ids) {
            if (id < id_to_bytes_.size()) s += id_to_bytes_[id];
        }
        return s;
    }

    [[nodiscard]] size_t vocab_count() const noexcept { return id_to_bytes_.size(); }

private:
    struct TrieNode {
        int32_t token_id{-1};
        std::vector<std::pair<uint8_t, int32_t>> children;
    };

    std::vector<TrieNode> nodes_;
    std::vector<std::string> id_to_bytes_;

    [[nodiscard]] int32_t find_child(int32_t node_idx, uint8_t b) const noexcept {
        for (const auto& [ch, child] : nodes_[node_idx].children) {
            if (ch == b) return child;
        }
        return -1;
    }

    void insert_trie(std::string_view bytes, int32_t id) {
        int32_t cur = 0;
        for (char c : bytes) {
            const uint8_t b = static_cast<uint8_t>(c);
            int32_t nxt = find_child(cur, b);
            if (nxt < 0) {
                nxt = static_cast<int32_t>(nodes_.size());
                nodes_.push_back(TrieNode{});
                nodes_[cur].children.emplace_back(b, nxt);
            }
            cur = nxt;
        }
        if (nodes_[cur].token_id < 0) {
            nodes_[cur].token_id = id;
        }
    }

    static void append_utf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    static int hex_val(char c) noexcept {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    }

    static std::string parse_python_literal(std::string_view lit) {
        bool is_bytes = false;
        if (!lit.empty() && lit.front() == 'b') {
            is_bytes = true;
            lit.remove_prefix(1);
        }
        if (lit.size() >= 2 && (lit.front() == '\'' || lit.front() == '"') && lit.back() == lit.front()) {
            lit.remove_prefix(1);
            lit.remove_suffix(1);
        }
        std::string res;
        res.reserve(lit.size());
        for (size_t i = 0; i < lit.size(); ++i) {
            if (lit[i] != '\\' || i + 1 >= lit.size()) {
                res.push_back(lit[i]);
                continue;
            }
            const char e = lit[++i];
            switch (e) {
                case 'n':  res.push_back('\n'); break;
                case 'r':  res.push_back('\r'); break;
                case 't':  res.push_back('\t'); break;
                case '\\': res.push_back('\\'); break;
                case '\'': res.push_back('\''); break;
                case '"':  res.push_back('"');  break;
                case 'a':  res.push_back('\a'); break;
                case 'b':  res.push_back('\b'); break;
                case 'f':  res.push_back('\f'); break;
                case 'v':  res.push_back('\v'); break;
                case 'x': {
                    if (i + 2 < lit.size()) {
                        int h1 = hex_val(lit[i + 1]), h2 = hex_val(lit[i + 2]);
                        if (h1 >= 0 && h2 >= 0) {
                            uint32_t v = static_cast<uint32_t>((h1 << 4) | h2);
                            if (is_bytes) res.push_back(static_cast<char>(v));
                            else append_utf8(res, v);
                            i += 2;
                        }
                    }
                    break;
                }
                case 'u': {
                    if (i + 4 < lit.size()) {
                        uint32_t cp = 0;
                        bool ok = true;
                        for (int k = 1; k <= 4; ++k) {
                            int hv = hex_val(lit[i + k]);
                            if (hv < 0) { ok = false; break; }
                            cp = (cp << 4) | static_cast<uint32_t>(hv);
                        }
                        if (ok) { append_utf8(res, cp); i += 4; }
                    }
                    break;
                }
                case 'U': {
                    if (i + 8 < lit.size()) {
                        uint32_t cp = 0;
                        bool ok = true;
                        for (int k = 1; k <= 8; ++k) {
                            int hv = hex_val(lit[i + k]);
                            if (hv < 0) { ok = false; break; }
                            cp = (cp << 4) | static_cast<uint32_t>(hv);
                        }
                        if (ok) { append_utf8(res, cp); i += 8; }
                    }
                    break;
                }
                default:
                    res.push_back(e);
                    break;
            }
        }
        return res;
    }
};

// ============================================================================
// RWKV-7 Katman Gorunumu ve Durum Yapilari
// ============================================================================
struct Rwkv7LayerView {
    // Q4_0 agirliklar
    std::span<const Q4Block> r_proj_w;
    std::span<const Q4Block> k_proj_w;
    std::span<const Q4Block> v_proj_w;
    std::span<const Q4Block> o_proj_w;
    std::span<const Q4Block> ffn_key_w;
    std::span<const Q4Block> ffn_val_w;

    // F32 parametreler
    std::span<const float> pre_norm_w, pre_norm_b; // Yalnizca Layer 0
    std::span<const float> attn_norm_w, attn_norm_b;
    std::span<const float> ffn_norm_w, ffn_norm_b;
    std::span<const float> g_norm_w, g_norm_b;

    std::span<const float> x_r, x_w, x_k, x_v, x_a, x_g;
    std::span<const float> ffn_x_k;
    std::span<const float> k_k, k_a, r_k;

    std::span<const float> w_lora0, w_lora2, w_lora2_b;
    std::span<const float> a_lora0, a_lora2, a_lora2_b;
    std::span<const float> g_lora0, g_lora2;
    std::span<const float> v_lora0, v_lora2, v_lora2_b; // Yalnizca Layer 1+
};

struct Rwkv7LayerState {
    std::vector<float> attn_prev_x; // hidden_size
    std::vector<float> ffn_prev_x;  // hidden_size
    std::vector<float> state;       // num_heads * head_dim * head_dim ([h][dv][dk])
};

// ============================================================================
// Sifir-Bosta-CPU Uyku Havuzu (IDE Sunucusu icin %0.0 bosta CPU tuketimi)
// ============================================================================
class EcoThreadPool {
public:
    explicit EcoThreadPool(uint32_t n_threads) {
        const uint32_t workers = n_threads > 1 ? (n_threads - 1) : 0;
        threads_.reserve(workers);
        for (uint32_t i = 0; i < workers; ++i) {
            threads_.emplace_back([this, i]() { worker_loop(i); });
        }
    }

    ~EcoThreadPool() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_work_.notify_all();
        for (auto& t : threads_) {
            if (t.joinable()) t.join();
        }
    }

    EcoThreadPool(const EcoThreadPool&) = delete;
    EcoThreadPool& operator=(const EcoThreadPool&) = delete;

    [[nodiscard]] uint32_t total_threads() const noexcept {
        return static_cast<uint32_t>(threads_.size()) + 1u;
    }

    void parallel_q4_gemv(const Q4Block* W, const float* x, float* y,
                          uint32_t rows, uint32_t cols) {
        const uint32_t nt = total_threads();
        if (nt <= 1 || rows < 512) {
            hwy_q4_gemv_range(W, x, y, 0, rows, cols);
            return;
        }
        const uint32_t chunk = (rows + nt - 1u) / nt;
        {
            std::lock_guard<std::mutex> lk(mu_);
            job_W_ = W;
            job_x_ = x;
            job_y_ = y;
            job_rows_ = rows;
            job_cols_ = cols;
            job_chunk_ = chunk;
            pending_ = static_cast<uint32_t>(threads_.size());
            ++generation_;
        }
        cv_work_.notify_all();

        // Ana thread ilk dilimi ustlenir (ekstra thread uyanma gecikmesi sifir)
        const uint32_t r0 = 0;
        const uint32_t r1 = std::min(rows, chunk);
        if (r0 < r1) hwy_q4_gemv_range(W, x, y, r0, r1, cols);

        std::unique_lock<std::mutex> lk(mu_);
        cv_done_.wait(lk, [this]() { return pending_ == 0; });
    }

private:
    void worker_loop(uint32_t idx) {
        uint64_t seen_gen = 0;
        while (true) {
            const Q4Block* W = nullptr;
            const float* x = nullptr;
            float* y = nullptr;
            uint32_t rows = 0, cols = 0, chunk = 0;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_work_.wait(lk, [this, seen_gen]() { return stop_ || generation_ != seen_gen; });
                if (stop_) return;
                seen_gen = generation_;
                W = job_W_; x = job_x_; y = job_y_;
                rows = job_rows_; cols = job_cols_; chunk = job_chunk_;
            }
            const uint32_t r0 = (idx + 1u) * chunk;
            if (r0 < rows) {
                const uint32_t r1 = std::min(rows, r0 + chunk);
                hwy_q4_gemv_range(W, x, y, r0, r1, cols);
            }
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (--pending_ == 0) cv_done_.notify_one();
            }
        }
    }

    std::vector<std::thread> threads_;
    std::mutex mu_;
    std::condition_variable cv_work_;
    std::condition_variable cv_done_;
    bool stop_{false};
    uint64_t generation_{0};
    uint32_t pending_{0};
    const Q4Block* job_W_{nullptr};
    const float* job_x_{nullptr};
    float* job_y_{nullptr};
    uint32_t job_rows_{0}, job_cols_{0}, job_chunk_{0};
};

// ============================================================================
// RWKV-7 Cikarim Motoru
// ============================================================================
class Rwkv7Engine {
public:
    explicit Rwkv7Engine(runtime::CoreRuntimeEngine& rt_engine)
    : rt_(&rt_engine) {}

    explicit Rwkv7Engine(uint32_t eco_threads)
    : rt_(nullptr), eco_pool_(std::make_unique<EcoThreadPool>(eco_threads)) {}

    [[nodiscard]] bool load_symphony(const std::string& path) {
        loaded_ = false;
        clear_views();
        if (!mapped_.open(path)) {
            std::fprintf(stderr, "[Rwkv7Engine] Dosya acilamadi/mmap hatasi: %s\n", path.c_str());
            clear_views();
            return false;
        }
        if (mapped_.size() < sizeof(SymphonyV5Header)) {
            std::fprintf(stderr, "[Rwkv7Engine] Dosya header'dan kucuk: %zu\n", mapped_.size());
            mapped_.close();
            clear_views();
            return false;
        }

        SymphonyV5Header hdr{};
        std::memcpy(&hdr, mapped_.data(), sizeof(SymphonyV5Header));
        if (hdr.magic != 0x59485053u || hdr.version != 5) {
            std::fprintf(stderr, "[Rwkv7Engine] Gecersiz magic/version: 0x%x v%u\n", hdr.magic, hdr.version);
            mapped_.close();
            clear_views();
            return false;
        }
        cfg_ = hdr.cfg;
        if (!validate_rwkv7_config(cfg_)) {
            std::fprintf(stderr, "[Rwkv7Engine] Gecersiz config boyutlari: H=%u I=%u heads=%ux%u L=%u V=%u\n",
                         cfg_.hidden_size, cfg_.intermediate_size, cfg_.num_heads, cfg_.head_dim,
                         cfg_.num_layers, cfg_.vocab_size);
            mapped_.close();
            clear_views();
            return false;
        }

        // Tasmasiz boyut hesabi: toplam dosya boyutu uint64 sinirini asmamali.
        uint64_t q4_bytes = 0, f32_bytes = 0, emb_bytes = 0, need_bytes = 0;
        if (!checked_mul_u64(hdr.total_q4_blocks, sizeof(Q4Block), q4_bytes) ||
            !checked_mul_u64(hdr.total_f32_count, sizeof(float), f32_bytes) ||
            !checked_mul_u64(hdr.total_bf16_emb, sizeof(uint16_t), emb_bytes) ||
            !checked_add_u64(sizeof(SymphonyV5Header), q4_bytes, need_bytes) ||
            !checked_add_u64(need_bytes, f32_bytes, need_bytes) ||
            !checked_add_u64(need_bytes, emb_bytes, need_bytes) ||
            !checked_add_u64(need_bytes, hdr.vocab_blob_bytes, need_bytes) ||
            mapped_.size() < need_bytes) {
            std::fprintf(stderr, "[Rwkv7Engine] Eksik veya gecersiz dosya boyutu\n");
            mapped_.close();
            clear_views();
            return false;
        }

        const uint8_t* ptr = mapped_.data() + sizeof(SymphonyV5Header);
        const auto* q4_ptr   = reinterpret_cast<const Q4Block*>(ptr);
        const auto* f32_ptr  = reinterpret_cast<const float*>(ptr + q4_bytes);
        const auto* emb_ptr  = reinterpret_cast<const uint16_t*>(ptr + q4_bytes + f32_bytes);
        const char* voc_ptr  = reinterpret_cast<const char*>(ptr + q4_bytes + f32_bytes + emb_bytes);

        if (!bind_views(q4_ptr, hdr.total_q4_blocks, f32_ptr, hdr.total_f32_count, emb_ptr, hdr.total_bf16_emb)) {
            std::fprintf(stderr, "[Rwkv7Engine] bind_views hatasi (q4=%llu, f32=%llu, emb=%llu)\n",
                         static_cast<unsigned long long>(hdr.total_q4_blocks),
                         static_cast<unsigned long long>(hdr.total_f32_count),
                         static_cast<unsigned long long>(hdr.total_bf16_emb));
            mapped_.close();
            clear_views();
            return false;
        }
        if (hdr.vocab_blob_bytes > 0) {
            if (!tokenizer_.load_from_blob(std::string_view(voc_ptr, hdr.vocab_blob_bytes))) {
                std::fprintf(stderr, "[Rwkv7Engine] vocab.txt parse hatasi (bytes=%llu)\n",
                             static_cast<unsigned long long>(hdr.vocab_blob_bytes));
                mapped_.close();
                clear_views();
                return false;
            }
        }
        reset_state();
        loaded_ = true;
        return true;
    }

    void reset_state() {
        const uint32_t H = cfg_.hidden_size;
        const size_t s_sz = static_cast<size_t>(cfg_.num_heads) * cfg_.head_dim * cfg_.head_dim;
        states_.resize(cfg_.num_layers);
        for (auto& st : states_) {
            st.attn_prev_x.assign(H, 0.0f);
            st.ffn_prev_x.assign(H, 0.0f);
            st.state.assign(s_sz, 0.0f);
        }
        allocate_scratch();
    }

    [[nodiscard]] std::span<const float> forward_token(uint32_t token_id) {
        if (!loaded_ || token_id >= cfg_.vocab_size) return {};
        const uint32_t H = cfg_.hidden_size;

        // 1) BF16 Embedding -> F32
        const uint16_t* emb_row = emb_bf16_.data() + static_cast<size_t>(token_id) * H;
        for (uint32_t i = 0; i < H; ++i) {
            uint32_t u = static_cast<uint32_t>(emb_row[i]) << 16;
            std::memcpy(&x_[i], &u, sizeof(float));
        }

        // 2) Katmanlar
        for (uint32_t l = 0; l < cfg_.num_layers; ++l) {
            forward_layer(l);
        }

        // 3) Final LayerNorm + LM-Head
        layernorm_f32(x_.data(), model_norm_w_.data(), model_norm_b_.data(), x_norm_.data(), H, cfg_.norm_eps);
        q4_gemv_parallel(lm_head_w_.data(), x_norm_.data(), logits_.data(), cfg_.vocab_size, H);
        return logits_;
    }

    [[nodiscard]] uint32_t sample_greedy(std::span<const float> logits) const noexcept {
        if (logits.empty()) return 0;
        uint32_t best = 0;
        float best_v = logits[0];
        for (uint32_t i = 1; i < logits.size(); ++i) {
            if (logits[i] > best_v) {
                best_v = logits[i];
                best = i;
            }
        }
        return best;
    }

    [[nodiscard]] std::string generate(std::string_view prompt, uint32_t max_tokens = 128,
                                       float rep_penalty = 1.08f,
                                       std::span<const std::string_view> stop_seqs = {}) {
        reset_state();
        auto prompt_ids = tokenizer_.encode(prompt);
        if (prompt_ids.empty()) prompt_ids.push_back(1);

        std::span<const float> logits;
        for (uint32_t id : prompt_ids) {
            logits = forward_token(id);
        }

        std::string generated;
        std::vector<uint32_t> recent;
        recent.reserve(64);

        for (uint32_t step = 0; step < max_tokens; ++step) {
            std::vector<float> adj(logits.begin(), logits.end());
            if (rep_penalty > 1.0f) {
                for (uint32_t tid : recent) {
                    if (tid < adj.size()) {
                        adj[tid] = (adj[tid] > 0.0f) ? (adj[tid] / rep_penalty) : (adj[tid] * rep_penalty);
                    }
                }
            }
            const uint32_t next_id = sample_greedy(adj);
            if (next_id == 0) break; // <|rwkv_tokenizer_end_of_text|>

            const std::string piece = tokenizer_.decode_token(next_id);
            generated += piece;

            bool stopped = false;
            for (auto s : stop_seqs) {
                if (!s.empty()) {
                    const size_t pos = generated.find(s);
                    if (pos != std::string::npos) {
                        generated.resize(pos);
                        stopped = true;
                        break;
                    }
                }
            }
            if (stopped) break;

            if (recent.size() >= 48) recent.erase(recent.begin());
            recent.push_back(next_id);
            logits = forward_token(next_id);
        }
        return generated;
    }

    [[nodiscard]] const Rwkv7Config& config() const noexcept { return cfg_; }
    [[nodiscard]] const RwkvWorldTokenizer& tokenizer() const noexcept { return tokenizer_; }
    [[nodiscard]] bool is_loaded() const noexcept { return loaded_; }

private:
    runtime::CoreRuntimeEngine* rt_{nullptr};
    std::unique_ptr<EcoThreadPool> eco_pool_;
    MappedSymphony mapped_{};
    Rwkv7Config cfg_{};
RwkvWorldTokenizer tokenizer_{};
bool loaded_{false};

std::vector<Rwkv7LayerView> layers_;
std::span<const Q4Block> lm_head_w_;
std::span<const float> model_norm_w_, model_norm_b_;
std::span<const uint16_t> emb_bf16_;

std::vector<Rwkv7LayerState> states_;

void clear_views() noexcept {
    layers_.clear();
    lm_head_w_ = {};
    model_norm_w_ = {};
    model_norm_b_ = {};
    emb_bf16_ = {};
}

// Scratch tamponlari (sicak yolda sifir heap tahsisi)
std::vector<float> x_, x_norm_, xr_, xw_, xk_, xv_, xa_, xg_;
std::vector<float> r_, k_, v_, w_, a_, g_, o_, v_first_, kk_, k_prime_;
std::vector<float> lora_buf_, ffn_h_, ffn_out_, logits_;

void allocate_scratch() {
    const uint32_t H = cfg_.hidden_size;
    const uint32_t I = cfg_.intermediate_size;
    const uint32_t max_lora = std::max({cfg_.w_lora_dim, cfg_.a_lora_dim, cfg_.g_lora_dim, cfg_.v_lora_dim});
    x_.assign(H, 0.0f);
    x_norm_.assign(H, 0.0f);
    xr_.assign(H, 0.0f);
    xw_.assign(H, 0.0f);
    xk_.assign(H, 0.0f);
    xv_.assign(H, 0.0f);
    xa_.assign(H, 0.0f);
    xg_.assign(H, 0.0f);
    r_.assign(H, 0.0f);
    k_.assign(H, 0.0f);
    v_.assign(H, 0.0f);
    w_.assign(H, 0.0f);
    a_.assign(H, 0.0f);
    g_.assign(H, 0.0f);
    o_.assign(H, 0.0f);
    v_first_.assign(H, 0.0f);
    kk_.assign(H, 0.0f);
    k_prime_.assign(H, 0.0f);
    lora_buf_.assign(max_lora, 0.0f);
    ffn_h_.assign(I, 0.0f);
    ffn_out_.assign(H, 0.0f);
    logits_.assign(cfg_.vocab_size, 0.0f);
}

[[nodiscard]] bool bind_views(const Q4Block* q4_ptr, uint64_t total_q4,
                              const float* f32_ptr, uint64_t total_f32,
                              const uint16_t* emb_ptr, uint64_t total_emb) {
    const uint32_t H = cfg_.hidden_size;
    const uint32_t I = cfg_.intermediate_size;
    const uint32_t V = cfg_.vocab_size;

    size_t q4_off = 0, f32_off = 0, emb_off = 0;
    auto take_q4 = [&](size_t weights_n) -> std::span<const Q4Block> {
        if ((weights_n % 32) != 0) return {};
        const size_t blks = weights_n / 32;
        if (q4_off > total_q4 || static_cast<uint64_t>(blks) > total_q4 - q4_off) return {};
        auto sp = std::span<const Q4Block>(q4_ptr + q4_off, blks);
        q4_off += blks;
        return sp;
    };
    auto take_f32 = [&](size_t n) -> std::span<const float> {
        if (f32_off > total_f32 || static_cast<uint64_t>(n) > total_f32 - f32_off) return {};
        auto sp = std::span<const float>(f32_ptr + f32_off, n);
        f32_off += n;
        return sp;
    };
    auto take_bf16 = [&](size_t n) -> std::span<const uint16_t> {
        if (emb_off > total_emb || static_cast<uint64_t>(n) > total_emb - emb_off) return {};
        auto sp = std::span<const uint16_t>(emb_ptr + emb_off, n);
        emb_off += n;
        return sp;
    };
    auto bind_q4 = [&](std::span<const Q4Block>& dst, size_t weights_n) -> bool {
        dst = take_q4(weights_n);
        return dst.size() == weights_n / 32;
    };
    auto bind_f32 = [&](std::span<const float>& dst, size_t n) -> bool {
        dst = take_f32(n);
        return dst.size() == n;
    };

    layers_.resize(cfg_.num_layers);
    for (uint32_t l = 0; l < cfg_.num_layers; ++l) {
        auto& lv = layers_[l];
        if (!bind_q4(lv.r_proj_w,  static_cast<size_t>(H) * H) ||
            !bind_q4(lv.k_proj_w,  static_cast<size_t>(H) * H) ||
            !bind_q4(lv.v_proj_w,  static_cast<size_t>(H) * H) ||
            !bind_q4(lv.o_proj_w,  static_cast<size_t>(H) * H) ||
            !bind_q4(lv.ffn_key_w, static_cast<size_t>(I) * H) ||
            !bind_q4(lv.ffn_val_w, static_cast<size_t>(H) * I)) {
            return false;
        }
    }
    if (!bind_q4(lm_head_w_, static_cast<size_t>(V) * H)) return false;

    if (!bind_f32(model_norm_w_, H) || !bind_f32(model_norm_b_, H)) return false;
    for (uint32_t l = 0; l < cfg_.num_layers; ++l) {
        auto& lv = layers_[l];
        if (l == 0) {
            if (!bind_f32(lv.pre_norm_w, H) || !bind_f32(lv.pre_norm_b, H)) return false;
        }
        if (!bind_f32(lv.attn_norm_w, H) || !bind_f32(lv.attn_norm_b, H) ||
            !bind_f32(lv.ffn_norm_w, H) || !bind_f32(lv.ffn_norm_b, H) ||
            !bind_f32(lv.g_norm_w, H) || !bind_f32(lv.g_norm_b, H)) {
            return false;
        }

        if (!bind_f32(lv.x_r, H) || !bind_f32(lv.x_w, H) || !bind_f32(lv.x_k, H) ||
            !bind_f32(lv.x_v, H) || !bind_f32(lv.x_a, H) || !bind_f32(lv.x_g, H) ||
            !bind_f32(lv.ffn_x_k, H)) {
            return false;
        }

        if (!bind_f32(lv.k_k, H) || !bind_f32(lv.k_a, H) || !bind_f32(lv.r_k, H)) return false;

        if (!bind_f32(lv.w_lora0, static_cast<size_t>(cfg_.w_lora_dim) * H) ||
            !bind_f32(lv.w_lora2, static_cast<size_t>(H) * cfg_.w_lora_dim) ||
            !bind_f32(lv.w_lora2_b, H)) {
            return false;
        }

        if (!bind_f32(lv.a_lora0, static_cast<size_t>(cfg_.a_lora_dim) * H) ||
            !bind_f32(lv.a_lora2, static_cast<size_t>(H) * cfg_.a_lora_dim) ||
            !bind_f32(lv.a_lora2_b, H)) {
            return false;
        }

        if (!bind_f32(lv.g_lora0, static_cast<size_t>(cfg_.g_lora_dim) * H) ||
            !bind_f32(lv.g_lora2, static_cast<size_t>(H) * cfg_.g_lora_dim)) {
            return false;
        }

        if (l >= 1) {
            if (!bind_f32(lv.v_lora0, static_cast<size_t>(cfg_.v_lora_dim) * H) ||
                !bind_f32(lv.v_lora2, static_cast<size_t>(H) * cfg_.v_lora_dim) ||
                !bind_f32(lv.v_lora2_b, H)) {
                return false;
            }
        }
    }

    if (q4_off != total_q4 || f32_off != total_f32 || total_emb != static_cast<uint64_t>(V) * H) {
        return false;
    }
    emb_bf16_ = take_bf16(static_cast<size_t>(V) * H);
    return emb_bf16_.size() == static_cast<size_t>(V) * H;
}

static float sigmoid_f32(float x) noexcept {
    return 1.0f / (1.0f + std::exp(-x));
}

static void layernorm_f32(const float* x, const float* w, const float* b,
                          float* out, uint32_t n, float eps) noexcept {
    const hw::ScalableTag<float> df;
    const size_t N = hw::Lanes(df);
    auto vsum = hw::Zero(df);
    uint32_t i = 0;
    for (; i + N <= n; i += static_cast<uint32_t>(N)) {
        vsum = hw::Add(vsum, hw::LoadU(df, x + i));
    }
    float mean = hw::ReduceSum(df, vsum);
    for (; i < n; ++i) mean += x[i];
    mean /= static_cast<float>(n);

    const auto vmean = hw::Set(df, mean);
    auto vvar = hw::Zero(df);
    i = 0;
    for (; i + N <= n; i += static_cast<uint32_t>(N)) {
        const auto d = hw::Sub(hw::LoadU(df, x + i), vmean);
        vvar = hw::MulAdd(d, d, vvar);
    }
    float var = hw::ReduceSum(df, vvar);
    for (; i < n; ++i) {
        const float d = x[i] - mean;
        var += d * d;
    }
    const float inv_std = 1.0f / std::sqrt(var / static_cast<float>(n) + eps);
    for (uint32_t j = 0; j < n; ++j) {
        out[j] = (x[j] - mean) * inv_std * w[j] + b[j];
    }
}

static void groupnorm_f32(const float* x, const float* w, const float* b,
                          float* out, uint32_t num_groups, uint32_t group_dim, float eps) noexcept {
    for (uint32_t g = 0; g < num_groups; ++g) {
        const uint32_t off = g * group_dim;
        layernorm_f32(x + off, w + off, b + off, out + off, group_dim, eps);
    }
}

static void f32_gemv(const float* W, const float* x, float* y,
                     uint32_t rows, uint32_t cols, const float* bias = nullptr) noexcept {
    const hw::ScalableTag<float> df;
    const size_t N = hw::Lanes(df);
    for (uint32_t r = 0; r < rows; ++r) {
        const float* wr = W + static_cast<size_t>(r) * cols;
        auto acc = hw::Zero(df);
        uint32_t c = 0;
        for (; c + N <= cols; c += static_cast<uint32_t>(N)) {
            acc = hw::MulAdd(hw::LoadU(df, wr + c), hw::LoadU(df, x + c), acc);
        }
        float s = hw::ReduceSum(df, acc);
        for (; c < cols; ++c) s += wr[c] * x[c];
        y[r] = bias ? (s + bias[r]) : s;
    }
}

void q4_gemv_parallel(const Q4Block* W, const float* x, float* y, uint32_t rows, uint32_t cols) noexcept {
    if (eco_pool_) {
        eco_pool_->parallel_q4_gemv(W, x, y, rows, cols);
        return;
    }
    if (!rt_) {
        hwy_q4_gemv_range(W, x, y, 0, rows, cols);
        return;
    }
    const uint32_t nw = std::min(std::max(1u, rt_->work_runtime().get_stats().active_workers), 64u);
    if (rows < 1024 || nw <= 1) {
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
        rt_->submit(task, t);
    }
    while (rem.load(std::memory_order_acquire) > 0) {
        core::cpu_relax();
    }
}

void forward_layer(uint32_t l) {
    const auto& lv = layers_[l];
    auto& st = states_[l];
    const uint32_t H = cfg_.hidden_size;
    const uint32_t I = cfg_.intermediate_size;
    const uint32_t nH = cfg_.num_heads;
    const uint32_t D = cfg_.head_dim;

    if (l == 0) {
        layernorm_f32(x_.data(), lv.pre_norm_w.data(), lv.pre_norm_b.data(), x_.data(), H, cfg_.norm_eps);
    }

    // --- 1) Attention / Time-Mixing ---
    layernorm_f32(x_.data(), lv.attn_norm_w.data(), lv.attn_norm_b.data(), x_norm_.data(), H, cfg_.norm_eps);

    for (uint32_t i = 0; i < H; ++i) {
        const float xn = x_norm_[i];
        const float dx = st.attn_prev_x[i] - xn;
        xr_[i] = xn + dx * lv.x_r[i];
        xw_[i] = xn + dx * lv.x_w[i];
        xk_[i] = xn + dx * lv.x_k[i];
        xv_[i] = xn + dx * lv.x_v[i];
        xa_[i] = xn + dx * lv.x_a[i];
        xg_[i] = xn + dx * lv.x_g[i];
        st.attn_prev_x[i] = xn;
    }

    q4_gemv_parallel(lv.r_proj_w.data(), xr_.data(), r_.data(), H, H);
    q4_gemv_parallel(lv.k_proj_w.data(), xk_.data(), k_.data(), H, H);
    q4_gemv_parallel(lv.v_proj_w.data(), xv_.data(), v_.data(), H, H);

    // w_lora: tanh -> linear2 + bias -> -0.6065306597 * sigmoid(w)
    f32_gemv(lv.w_lora0.data(), xw_.data(), lora_buf_.data(), cfg_.w_lora_dim, H);
    for (uint32_t i = 0; i < cfg_.w_lora_dim; ++i) lora_buf_[i] = std::tanh(lora_buf_[i]);
    f32_gemv(lv.w_lora2.data(), lora_buf_.data(), w_.data(), H, cfg_.w_lora_dim, lv.w_lora2_b.data());
    for (uint32_t i = 0; i < H; ++i) w_[i] = -0.6065306597126334f * sigmoid_f32(w_[i]);

    // a_lora: linear -> linear2 + bias -> sigmoid
    f32_gemv(lv.a_lora0.data(), xa_.data(), lora_buf_.data(), cfg_.a_lora_dim, H);
    f32_gemv(lv.a_lora2.data(), lora_buf_.data(), a_.data(), H, cfg_.a_lora_dim, lv.a_lora2_b.data());
    for (uint32_t i = 0; i < H; ++i) a_[i] = sigmoid_f32(a_[i]);

    // g_lora: sigmoid -> linear2
    f32_gemv(lv.g_lora0.data(), xg_.data(), lora_buf_.data(), cfg_.g_lora_dim, H);
    for (uint32_t i = 0; i < cfg_.g_lora_dim; ++i) lora_buf_[i] = sigmoid_f32(lora_buf_[i]);
    f32_gemv(lv.g_lora2.data(), lora_buf_.data(), g_.data(), H, cfg_.g_lora_dim);

    // v_first cross-layer mixing
    if (l == 0) {
        std::copy(v_.begin(), v_.end(), v_first_.begin());
    } else {
        f32_gemv(lv.v_lora0.data(), xv_.data(), lora_buf_.data(), cfg_.v_lora_dim, H);
        f32_gemv(lv.v_lora2.data(), lora_buf_.data(), o_.data(), H, cfg_.v_lora_dim, lv.v_lora2_b.data());
        for (uint32_t i = 0; i < H; ++i) {
            const float gate = sigmoid_f32(o_[i]);
            v_[i] = v_[i] + (v_first_[i] - v_[i]) * gate;
            }
        }

        // Per-head Generalized Delta Rule (fp32 state [nH][D][D])
        const hw::ScalableTag<float> df;
        const size_t N = hw::Lanes(df);

        for (uint32_t h = 0; h < nH; ++h) {
            const uint32_t off = h * D;
            float* Sh = st.state.data() + static_cast<size_t>(h) * D * D;

            // kk = l2norm(k * k_k), k_prime = k * (1 + (a - 1) * k_a)
            float norm2 = 0.0f;
            for (uint32_t j = 0; j < D; ++j) {
                const float kj = k_[off + j];
                const float kk_raw = kj * lv.k_k[off + j];
                kk_[off + j] = kk_raw;
                norm2 += kk_raw * kk_raw;
                k_prime_[off + j] = kj * (1.0f + (a_[off + j] - 1.0f) * lv.k_a[off + j]);
            }
            const float inv_norm = 1.0f / (std::sqrt(norm2) + 1e-12f);

            float ab_j[64]{};
            float decay_j[64]{};
            float kp_j[64]{};
            for (uint32_t j = 0; j < D; ++j) {
                const float kk_n = kk_[off + j] * inv_norm;
                kk_[off + j] = kk_n;
                ab_j[j] = kk_n * a_[off + j];
                decay_j[j] = std::exp(w_[off + j]);
                kp_j[j] = k_prime_[off + j];
            }

            // State update: Sh[i][j] = Sh[i][j]*decay[j] - sa_i*ab[j] + v[i]*kp[j]
            // ve y_i = dot(Sh[i], r_h)
            const float* rh = r_.data() + off;
            const float* kkh = kk_.data() + off;
            const float* vh = v_.data() + off;
            float* oh = o_.data() + off;

            for (uint32_t i = 0; i < D; ++i) {
                float* row = Sh + static_cast<size_t>(i) * D;
                auto vsa = hw::Zero(df);
                uint32_t j = 0;
                for (; j + N <= D; j += static_cast<uint32_t>(N)) {
                    vsa = hw::MulAdd(hw::LoadU(df, row + j), hw::LoadU(df, kkh + j), vsa);
                }
                float sa_i = hw::ReduceSum(df, vsa);
                for (; j < D; ++j) sa_i += row[j] * kkh[j];
                const auto v_sa = hw::Set(df, sa_i);
                const auto v_vi = hw::Set(df, vh[i]);

                auto vy = hw::Zero(df);
                j = 0;
                for (; j + N <= D; j += static_cast<uint32_t>(N)) {
                    const auto s_old = hw::LoadU(df, row + j);
                    const auto dec   = hw::LoadU(df, decay_j + j);
                    const auto ab    = hw::LoadU(df, ab_j + j);
                    const auto kp    = hw::LoadU(df, kp_j + j);
                    const auto vr    = hw::LoadU(df, rh + j);

                    const auto s_new = hw::MulAdd(v_vi, kp, hw::NegMulAdd(v_sa, ab, hw::Mul(s_old, dec)));
                    hw::StoreU(s_new, df, row + j);
                    vy = hw::MulAdd(s_new, vr, vy);
                }
                float y_i = hw::ReduceSum(df, vy);
                for (; j < D; ++j) {
                    const float s_new = row[j] * decay_j[j] - sa_i * ab_j[j] + vh[i] * kp_j[j];
                    row[j] = s_new;
                    y_i += s_new * rh[j];
                }
                oh[i] = y_i;
            }
        }

        // GroupNorm(num_heads, eps = head_dim * norm_eps) + bonus (sum(r * k_prime * r_k) * v)
        groupnorm_f32(o_.data(), lv.g_norm_w.data(), lv.g_norm_b.data(),
                      o_.data(), nH, D, static_cast<float>(D) * cfg_.norm_eps);

        for (uint32_t h = 0; h < nH; ++h) {
            const uint32_t off = h * D;
            float bonus = 0.0f;
            for (uint32_t j = 0; j < D; ++j) {
                bonus += r_[off + j] * k_prime_[off + j] * lv.r_k[off + j];
            }
            for (uint32_t i = 0; i < D; ++i) {
                o_[off + i] = (o_[off + i] + v_[off + i] * bonus) * g_[off + i];
            }
        }

        q4_gemv_parallel(lv.o_proj_w.data(), o_.data(), ffn_out_.data(), H, H);
        for (uint32_t i = 0; i < H; ++i) x_[i] += ffn_out_[i];

        // --- 2) FFN / Channel-Mixing ---
        layernorm_f32(x_.data(), lv.ffn_norm_w.data(), lv.ffn_norm_b.data(), x_norm_.data(), H, cfg_.norm_eps);
        for (uint32_t i = 0; i < H; ++i) {
            const float xn = x_norm_[i];
            xk_[i] = xn + (st.ffn_prev_x[i] - xn) * lv.ffn_x_k[i];
            st.ffn_prev_x[i] = xn;
        }
        q4_gemv_parallel(lv.ffn_key_w.data(), xk_.data(), ffn_h_.data(), I, H);
        for (uint32_t i = 0; i < I; ++i) {
            const float r = ffn_h_[i] > 0.0f ? ffn_h_[i] : 0.0f;
            ffn_h_[i] = r * r; // sqrelu
        }
        q4_gemv_parallel(lv.ffn_val_w.data(), ffn_h_.data(), ffn_out_.data(), H, I);
        for (uint32_t i = 0; i < H; ++i) x_[i] += ffn_out_[i];
    }
};

} // namespace octulip::bach
