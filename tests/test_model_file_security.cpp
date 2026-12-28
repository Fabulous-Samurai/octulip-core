// Regression tests for .symphony model header validation:
// malformed headers, count mismatches, truncated payloads, and overflow splits.

#include "ai/bach_engine.hpp"
#include "ai/mamba_hf_engine.hpp"
#include "ai/rwkv7_engine.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

std::string temp_model_path(const char* name) {
    static int counter = 0;
    return (fs::temp_directory_path() /
            (std::string("octulip_sec_") + name + "_" + std::to_string(counter++) + ".symphony"))
        .string();
}

struct TempFile {
    std::string path;
    explicit TempFile(std::string p) : path(std::move(p)) {}
    ~TempFile() {
        std::error_code ec;
        fs::remove(path, ec);
    }
};

void write_small_file(const std::string& path, size_t bytes) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        ADD_FAILURE() << "failed to open small model file: " << path;
        return;
    }
    const std::vector<char> zeros(bytes, 0);
    ofs.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
    ofs.flush();
    if (!ofs) {
        ADD_FAILURE() << "failed to write small model file: " << path;
        return;
    }
    ofs.close();
    if (ofs.fail()) {
        ADD_FAILURE() << "failed to close small model file: " << path;
    }
}

template <typename Header>
void write_symphony_file(const std::string& path, const Header& hdr, uint64_t payload_bytes) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        ADD_FAILURE() << "failed to open symphony model file: " << path;
        return;
    }
    ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    if (!ofs) {
        ADD_FAILURE() << "failed to write symphony header: " << path;
        return;
    }
    const std::vector<char> zeros(64 * 1024, 0);
    while (payload_bytes > 0) {
        const uint64_t chunk = std::min<uint64_t>(payload_bytes, zeros.size());
        ofs.write(zeros.data(), static_cast<std::streamsize>(chunk));
        if (!ofs) {
            ADD_FAILURE() << "failed to write symphony payload: " << path;
            return;
        }
        payload_bytes -= chunk;
    }
    ofs.flush();
    if (!ofs) {
        ADD_FAILURE() << "failed to flush symphony model file: " << path;
        return;
    }
    ofs.close();
    if (ofs.fail()) {
        ADD_FAILURE() << "failed to close symphony model file: " << path;
    }
}

uint64_t rwkv_q4_blocks(const octulip::bach::Rwkv7Config& c) {
    const uint64_t H = c.hidden_size;
    const uint64_t I = c.intermediate_size;
    const uint64_t V = c.vocab_size;
    const uint64_t per_layer = (4ULL * H * H + 2ULL * H * I) / 32ULL;
    return static_cast<uint64_t>(c.num_layers) * per_layer + (V * H) / 32ULL;
}

uint64_t rwkv_f32_count(const octulip::bach::Rwkv7Config& c) {
    const uint64_t H = c.hidden_size;
    uint64_t f32 = 2ULL * H; // model.norm weight/bias
    for (uint32_t l = 0; l < c.num_layers; ++l) {
        if (l == 0) f32 += 2ULL * H;
        f32 += 16ULL * H;
        f32 += 2ULL * c.w_lora_dim * H + H;
        f32 += 2ULL * c.a_lora_dim * H + H;
        f32 += 2ULL * c.g_lora_dim * H;
        if (l >= 1) f32 += 2ULL * c.v_lora_dim * H + H;
    }
    return f32;
}

} // namespace

TEST(SecurityModelFiles, CheckedArithmeticAndConfigValidation) {
    using namespace octulip::bach;

    uint64_t out = 0;
    EXPECT_FALSE(checked_mul_u64(UINT64_MAX, 2, out));
    EXPECT_FALSE(checked_add_u64(UINT64_MAX, 1, out));
    EXPECT_TRUE(checked_mul_u64(6, 7, out));
    EXPECT_EQ(out, 42u);
    EXPECT_TRUE(checked_add_u64(40, 2, out));
    EXPECT_EQ(out, 42u);

    BachConfig b{};
    EXPECT_TRUE(validate_bach_config(b));
    {
        auto c = b;
        c.d_model = 0;
        EXPECT_FALSE(validate_bach_config(c));
    }
    {
        auto c = b;
        c.n_layers = 513;
        EXPECT_FALSE(validate_bach_config(c));
    }
    {
        auto c = b;
        c.top_k = 0;
        EXPECT_FALSE(validate_bach_config(c));
        c.top_k = 9;
        EXPECT_FALSE(validate_bach_config(c));
    }
    {
        auto c = b;
        c.n_experts = 9;
        EXPECT_FALSE(validate_bach_config(c));
    }
    {
        auto c = b;
        c.n_heads = 0;
        EXPECT_FALSE(validate_bach_config(c));
    }
    {
        auto c = b;
        c.d_inner = 33;
        EXPECT_FALSE(validate_bach_config(c));
    }

    MambaHfConfig m{};
    EXPECT_TRUE(validate_mamba_hf_config(m));
    {
        auto c = m;
        c.d_model = 0;
        EXPECT_FALSE(validate_mamba_hf_config(c));
    }
    {
        auto c = m;
        c.raw_vocab_size = c.vocab_size + 1;
        EXPECT_FALSE(validate_mamba_hf_config(c));
    }
    {
        auto c = m;
        c.n_layers = 513;
        EXPECT_FALSE(validate_mamba_hf_config(c));
    }
    {
        auto c = m;
        c.dt_rank = 33;
        EXPECT_FALSE(validate_mamba_hf_config(c));
    }
    {
        auto c = m;
        c.d_conv = 65;
        EXPECT_FALSE(validate_mamba_hf_config(c));
    }

    Rwkv7Config r{};
    EXPECT_TRUE(validate_rwkv7_config(r));
    {
        auto c = r;
        c.num_heads = 15; // 15 * 64 != hidden_size
        EXPECT_FALSE(validate_rwkv7_config(c));
    }
    {
        auto c = r;
        c.head_dim = 128;
        EXPECT_FALSE(validate_rwkv7_config(c));
    }
    {
        auto c = r;
        c.num_layers = 513;
        EXPECT_FALSE(validate_rwkv7_config(c));
    }
    {
        auto c = r;
        c.hidden_size = 0;
        EXPECT_FALSE(validate_rwkv7_config(c));
    }
    {
        auto c = r;
        c.vocab_size = 0;
        EXPECT_FALSE(validate_rwkv7_config(c));
    }
}

TEST(SecurityModelFiles, BachRejectsMalformedHeaders) {
    using namespace octulip::bach;
    using namespace octulip::runtime;

    CoreEngineConfig rcfg{};
    rcfg.enable_rt_guard = false;
    rcfg.duckdb.db_path = ":memory:";
    rcfg.duckdb.duckdb_threads = 1;
    CoreRuntimeEngine rt(rcfg);
    ASSERT_TRUE(rt.initialize());

    BachConfig cfg{};
    cfg.vocab_size = 32;
    cfg.d_model = 32;
    cfg.d_inner = 32;
    cfg.d_state = 4;
    cfg.n_heads = 2;
    cfg.head_dim = 16;
    cfg.ffn_hidden = 32;
    cfg.n_layers = 1;
    cfg.n_experts = 1;
    cfg.top_k = 1;
    ASSERT_TRUE(validate_bach_config(cfg));

    uint64_t q4 = 0, f32 = 0;
    ASSERT_TRUE(bach_weight_counts(cfg, q4, f32));
    const uint64_t payload = q4 * sizeof(Q4Block) + f32 * sizeof(float);

    auto reject = [&](const std::string& path) {
        BachEngine engine(rt, cfg);
        EXPECT_FALSE(engine.load_symphony_mmap(path));
    };

    // Valid baseline loads successfully.
    {
        SymphonyHeader hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        TempFile f(temp_model_path("bach_valid"));
        write_symphony_file(f.path, hdr, payload);
        BachEngine engine(rt, cfg);
        EXPECT_TRUE(engine.load_symphony_mmap(f.path));
    }

    // Too small for the header.
    {
        TempFile f(temp_model_path("bach_small"));
        write_small_file(f.path, 8);
        reject(f.path);
    }

    // Bad magic and bad version.
    {
        SymphonyHeader hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.magic = 0xDEADBEEFu;
        TempFile f(temp_model_path("bach_magic"));
        write_symphony_file(f.path, hdr, payload);
        reject(f.path);
    }
    {
        SymphonyHeader hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.version = 2;
        TempFile f(temp_model_path("bach_version"));
        write_symphony_file(f.path, hdr, payload);
        reject(f.path);
    }

    // Invalid config fields in the header.
    {
        SymphonyHeader hdr{};
        hdr.cfg = cfg;
        hdr.cfg.d_model = 0;
        hdr.total_q4_blocks = q4;
        TempFile f(temp_model_path("bach_cfg_zero"));
        write_symphony_file(f.path, hdr, 0);
        reject(f.path);
    }
    {
        SymphonyHeader hdr{};
        hdr.cfg = cfg;
        hdr.cfg.n_layers = 513;
        hdr.total_q4_blocks = q4;
        TempFile f(temp_model_path("bach_cfg_layers"));
        write_symphony_file(f.path, hdr, 0);
        reject(f.path);
    }

    // Declared block count does not match the config.
    {
        SymphonyHeader hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4 + 1;
        TempFile f(temp_model_path("bach_count"));
        write_symphony_file(f.path, hdr, payload);
        reject(f.path);
    }

    // Header is valid but payload is truncated.
    {
        SymphonyHeader hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        TempFile f(temp_model_path("bach_truncated"));
        write_symphony_file(f.path, hdr, payload / 2);
        reject(f.path);
    }

    rt.shutdown();
}

TEST(SecurityModelFiles, MambaRejectsMalformedHeaders) {
    using namespace octulip::bach;
    using namespace octulip::runtime;

    CoreEngineConfig rcfg{};
    rcfg.enable_rt_guard = false;
    rcfg.duckdb.db_path = ":memory:";
    rcfg.duckdb.duckdb_threads = 1;
    CoreRuntimeEngine rt(rcfg);
    ASSERT_TRUE(rt.initialize());

    MambaHfConfig cfg{};
    cfg.vocab_size = 64;
    cfg.raw_vocab_size = 64;
    cfg.d_model = 32;
    cfg.d_inner = 64;
    cfg.d_state = 4;
    cfg.d_conv = 4;
    cfg.dt_rank = 32;
    cfg.n_layers = 1;
    ASSERT_TRUE(validate_mamba_hf_config(cfg));

    uint64_t q4 = 0, f32 = 0;
    ASSERT_TRUE(mamba_hf_weight_counts(cfg, q4, f32));
    const uint64_t payload = q4 * sizeof(Q4Block) + f32 * sizeof(float);

    auto reject = [&](const std::string& path) {
        MambaHfEngine engine(rt);
        EXPECT_FALSE(engine.load_symphony_v4(path));
    };

    // initialize_synthetic must reject an invalid config as well.
    {
        MambaHfConfig bad = cfg;
        bad.d_model = 0;
        MambaHfEngine engine(rt);
        EXPECT_FALSE(engine.initialize_synthetic(bad));
    }

    // Valid baseline loads successfully.
    {
        SymphonyV4Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.vocab_blob_bytes = 0;
        TempFile f(temp_model_path("mamba_valid"));
        write_symphony_file(f.path, hdr, payload);
        MambaHfEngine engine(rt);
        EXPECT_TRUE(engine.load_symphony_v4(f.path));
    }

    // Too small for the header.
    {
        TempFile f(temp_model_path("mamba_small"));
        write_small_file(f.path, 8);
        reject(f.path);
    }

    // Bad magic and bad version.
    {
        SymphonyV4Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.magic = 0x12345678u;
        TempFile f(temp_model_path("mamba_magic"));
        write_symphony_file(f.path, hdr, payload);
        reject(f.path);
    }
    {
        SymphonyV4Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.version = 3;
        TempFile f(temp_model_path("mamba_version"));
        write_symphony_file(f.path, hdr, payload);
        reject(f.path);
    }

    // Invalid config fields in the header.
    {
        SymphonyV4Header hdr{};
        hdr.cfg = cfg;
        hdr.cfg.d_model = 0;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        TempFile f(temp_model_path("mamba_cfg_zero"));
        write_symphony_file(f.path, hdr, 0);
        reject(f.path);
    }
    {
        SymphonyV4Header hdr{};
        hdr.cfg = cfg;
        hdr.cfg.n_layers = 513;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        TempFile f(temp_model_path("mamba_cfg_layers"));
        write_symphony_file(f.path, hdr, 0);
        reject(f.path);
    }

    // Declared weight counts do not match the config.
    {
        SymphonyV4Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4 + 1;
        hdr.total_f32_count = f32;
        TempFile f(temp_model_path("mamba_q4_count"));
        write_symphony_file(f.path, hdr, payload);
        reject(f.path);
    }
    {
        SymphonyV4Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32 + 1;
        TempFile f(temp_model_path("mamba_f32_count"));
        write_symphony_file(f.path, hdr, payload);
        reject(f.path);
    }

    // vocab_blob_bytes overflow in size computation.
    {
        SymphonyV4Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.vocab_blob_bytes = UINT64_MAX;
        TempFile f(temp_model_path("mamba_vocab_overflow"));
        write_symphony_file(f.path, hdr, 0);
        reject(f.path);
    }

    // Header is valid but payload is truncated.
    {
        SymphonyV4Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        TempFile f(temp_model_path("mamba_truncated"));
        write_symphony_file(f.path, hdr, payload / 2);
        reject(f.path);
    }

    rt.shutdown();
}

TEST(SecurityModelFiles, Rwkv7RejectsMalformedHeaders) {
    using namespace octulip::bach;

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
    ASSERT_TRUE(validate_rwkv7_config(cfg));

    const uint64_t q4 = rwkv_q4_blocks(cfg);
    const uint64_t f32 = rwkv_f32_count(cfg);
    const uint64_t emb = static_cast<uint64_t>(cfg.vocab_size) * cfg.hidden_size;
    const uint64_t payload =
        q4 * sizeof(Q4Block) + f32 * sizeof(float) + emb * sizeof(uint16_t);

    auto reject = [](const std::string& path) {
        Rwkv7Engine engine(1);
        EXPECT_FALSE(engine.load_symphony(path));
    };

    // Valid baseline loads successfully.
    {
        SymphonyV5Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.total_bf16_emb = emb;
        hdr.vocab_blob_bytes = 0;
        TempFile f(temp_model_path("rwkv_valid"));
        write_symphony_file(f.path, hdr, payload);
        Rwkv7Engine engine(1);
        EXPECT_TRUE(engine.load_symphony(f.path));
    }

    // Too small for the header.
    {
        TempFile f(temp_model_path("rwkv_small"));
        write_small_file(f.path, 16);
        reject(f.path);
    }

    // Bad magic and bad version.
    {
        SymphonyV5Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.total_bf16_emb = emb;
        hdr.magic = 0x41414141u;
        TempFile f(temp_model_path("rwkv_magic"));
        write_symphony_file(f.path, hdr, payload);
        reject(f.path);
    }
    {
        SymphonyV5Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.total_bf16_emb = emb;
        hdr.version = 4;
        TempFile f(temp_model_path("rwkv_version"));
        write_symphony_file(f.path, hdr, payload);
        reject(f.path);
    }

    // Invalid config fields in the header.
    {
        SymphonyV5Header hdr{};
        hdr.cfg = cfg;
        hdr.cfg.num_heads = 3; // 3 * 32 != hidden_size
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.total_bf16_emb = emb;
        TempFile f(temp_model_path("rwkv_cfg_heads"));
        write_symphony_file(f.path, hdr, 0);
        reject(f.path);
    }
    {
        SymphonyV5Header hdr{};
        hdr.cfg = cfg;
        hdr.cfg.head_dim = 128;
        hdr.cfg.num_heads = 1;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.total_bf16_emb = emb;
        TempFile f(temp_model_path("rwkv_cfg_head_dim"));
        write_symphony_file(f.path, hdr, 0);
        reject(f.path);
    }
    {
        SymphonyV5Header hdr{};
        hdr.cfg = cfg;
        hdr.cfg.num_layers = 513;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.total_bf16_emb = emb;
        TempFile f(temp_model_path("rwkv_cfg_layers"));
        write_symphony_file(f.path, hdr, 0);
        reject(f.path);
    }

    // Size arithmetic must not overflow.
    {
        SymphonyV5Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = UINT64_MAX;
        hdr.total_f32_count = f32;
        hdr.total_bf16_emb = emb;
        TempFile f(temp_model_path("rwkv_q4_overflow"));
        write_symphony_file(f.path, hdr, 0);
        reject(f.path);
    }
    {
        SymphonyV5Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.total_bf16_emb = UINT64_MAX;
        TempFile f(temp_model_path("rwkv_emb_overflow"));
        write_symphony_file(f.path, hdr, 0);
        reject(f.path);
    }
    {
        SymphonyV5Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.total_bf16_emb = emb;
        hdr.vocab_blob_bytes = UINT64_MAX;
        TempFile f(temp_model_path("rwkv_vocab_overflow"));
        write_symphony_file(f.path, hdr, 0);
        reject(f.path);
    }

    // Declared q4 count is larger than the config needs; bind_views rejects it.
    {
        SymphonyV5Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4 + 1;
        hdr.total_f32_count = f32;
        hdr.total_bf16_emb = emb;
        TempFile f(temp_model_path("rwkv_q4_count"));
        write_symphony_file(f.path, hdr, payload + sizeof(Q4Block));
        reject(f.path);
    }

    // Header is valid but payload is truncated.
    {
        SymphonyV5Header hdr{};
        hdr.cfg = cfg;
        hdr.total_q4_blocks = q4;
        hdr.total_f32_count = f32;
        hdr.total_bf16_emb = emb;
        TempFile f(temp_model_path("rwkv_truncated"));
        write_symphony_file(f.path, hdr, payload / 2);
        reject(f.path);
    }
}
