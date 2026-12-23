#include "ai/rwkv7_engine.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {

bool write_synthetic_symphony_v5(const std::string& path, octulip::bach::Rwkv7Config cfg) {
    using namespace octulip::bach;
    const uint32_t H = cfg.hidden_size;
    const uint32_t I = cfg.intermediate_size;
    const uint32_t V = cfg.vocab_size;

    const size_t q4_per_layer =
    (4ULL * H * H + 2ULL * H * I) / 32ULL;
    const size_t q4_lm = (static_cast<size_t>(V) * H) / 32ULL;
    const size_t total_q4 = cfg.num_layers * q4_per_layer + q4_lm;

    size_t total_f32 = 2ULL * H; // model.norm.weight/bias
    for (uint32_t l = 0; l < cfg.num_layers; ++l) {
        if (l == 0) total_f32 += 2ULL * H; // pre_norm
        total_f32 += 16ULL * H; // attn_norm(2), ffn_norm(2), g_norm(2), x_*(6), ffn_x_k(1), k_k, k_a, r_k
        total_f32 += 2ULL * cfg.w_lora_dim * H + H;
        total_f32 += 2ULL * cfg.a_lora_dim * H + H;
        total_f32 += 2ULL * cfg.g_lora_dim * H;
        if (l >= 1) total_f32 += 2ULL * cfg.v_lora_dim * H + H;
    }

    const size_t total_emb = static_cast<size_t>(V) * H;
    const std::string vocab =
    "0 '<|endoftext|>' 13\n"
    "1 ' ' 1\n"
    "2 'int' 3\n"
    "3 ' main' 5\n"
    "4 '()' 2\n"
    "5 '\\n' 1\n"
    "6 'return' 6\n"
    "7 ' 0;' 3\n";

    SymphonyV5Header hdr{};
    hdr.cfg = cfg;
    hdr.total_q4_blocks = total_q4;
    hdr.total_f32_count = total_f32;
    hdr.total_bf16_emb = total_emb;
    hdr.vocab_blob_bytes = vocab.size();

    std::vector<Q4Block> q4(total_q4);
    for (size_t b = 0; b < total_q4; ++b) {
        q4[b].scale = 0.01f;
        for (int i = 0; i < 16; ++i) q4[b].qs[i] = static_cast<uint8_t>(((b + i) & 0x0F) | (((b + i + 3) & 0x0F) << 4));
    }
    std::vector<float> f32(total_f32, 0.05f);
    std::vector<uint16_t> emb(total_emb, 0x3C00u); // ~1.0 BF16

    std::ofstream ofs(path, std::ios::binary);
    if (!ofs) return false;
    ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    ofs.write(reinterpret_cast<const char*>(q4.data()), static_cast<std::streamsize>(q4.size() * sizeof(Q4Block)));
    ofs.write(reinterpret_cast<const char*>(f32.data()), static_cast<std::streamsize>(f32.size() * sizeof(float)));
    ofs.write(reinterpret_cast<const char*>(emb.data()), static_cast<std::streamsize>(emb.size() * sizeof(uint16_t)));
    ofs.write(vocab.data(), static_cast<std::streamsize>(vocab.size()));
    return ofs.good();
}

} // namespace

int main() {
    using namespace octulip::bach;
    using namespace octulip::runtime;

    CoreEngineConfig rcfg{};
    rcfg.enable_rt_guard = false;
    CoreRuntimeEngine rt(rcfg);
    if (!rt.initialize()) {
        std::fprintf(stderr, "[FAIL] CoreRuntimeEngine baslatilamadi.\n");
        return 1;
    }

    Rwkv7Config cfg{};
    cfg.vocab_size = 32;
    cfg.hidden_size = 64;
    cfg.intermediate_size = 128;
    cfg.num_layers = 2;
    cfg.num_heads = 2;
    cfg.head_dim = 32;
    cfg.w_lora_dim = 32;
    cfg.a_lora_dim = 32;
    cfg.g_lora_dim = 32;
    cfg.v_lora_dim = 32;

    const std::string tmp_path = (std::filesystem::temp_directory_path() / "test_rwkv7_v5.symphony").string();
    if (!write_synthetic_symphony_v5(tmp_path, cfg)) {
        std::fprintf(stderr, "[FAIL] Sentetik .symphony v5 yazilamadi.\n");
        return 1;
    }

    {
        Rwkv7Engine engine(rt);
        if (!engine.load_symphony(tmp_path)) {
            std::fprintf(stderr, "[FAIL] load_symphony basarisiz.\n");
            return 1;
        }

        // 1) Tokenizer roundtrip
        const auto ids = engine.tokenizer().encode("int main()\nreturn 0;");
        const std::string dec = engine.tokenizer().decode(ids);
        if (ids.empty() || dec != "int main()\nreturn 0;") {
            std::fprintf(stderr, "[FAIL] Tokenizer roundtrip hatasi: '%s'\n", dec.c_str());
            return 1;
        }

        // 2) Forward + determinism
        std::vector<float> run1, run2;
        for (uint32_t id : ids) {
            auto lg = engine.forward_token(id);
            if (lg.size() != cfg.vocab_size) {
                std::fprintf(stderr, "[FAIL] Logit boyutu hatali.\n");
                return 1;
            }
            for (float v : lg) {
                if (!std::isfinite(v)) {
                    std::fprintf(stderr, "[FAIL] NaN/Inf logit tespit edildi.\n");
                    return 1;
                }
            }
            run1.assign(lg.begin(), lg.end());
        }

        engine.reset_state();
        for (uint32_t id : ids) {
            auto lg = engine.forward_token(id);
            run2.assign(lg.begin(), lg.end());
        }
        if (run1 != run2) {
            std::fprintf(stderr, "[FAIL] State reset sonrasi determinizm bozuldu.\n");
            return 1;
        }
    } // Rwkv7Engine kapsam sonu -> Windows mmap handle kapatilir

    std::error_code ec;
    std::filesystem::remove(tmp_path, ec);
    rt.shutdown();
    std::printf("[PASS] test_rwkv7_engine: Symphony v5 mmap + World Trie + RWKV-7 Q4_0 forward (deterministik) OK!\n");
    return 0;
}
