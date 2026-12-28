// libFuzzer target for the .symphony model loaders (Bach, Mamba, RWKV-7).
// Build with -DOCTULIP_BUILD_FUZZERS=ON using Clang.

#include "ai/bach_engine.hpp"
#include "ai/mamba_hf_engine.hpp"
#include "ai/rwkv7_engine.hpp"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

namespace {

namespace fs = std::filesystem;

octulip::runtime::CoreRuntimeEngine& runtime() {
    static std::unique_ptr<octulip::runtime::CoreRuntimeEngine> rt = [] {
        octulip::runtime::CoreEngineConfig cfg{};
        cfg.enable_rt_guard = false;
        cfg.duckdb.db_path = ":memory:";
        cfg.duckdb.duckdb_threads = 1;
        auto engine = std::make_unique<octulip::runtime::CoreRuntimeEngine>(cfg);
        engine->initialize();
        return engine;
    }();
    return *rt;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size > 4 * 1024 * 1024) return 0; // keep iterations bounded

    static uint64_t counter = 0;
    const fs::path path = fs::temp_directory_path() /
        ("octulip_fuzz_" + std::to_string(++counter) + ".symphony");
    {
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        if (!ofs) return 0;
        if (size > 0) ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    }

    {
        octulip::bach::BachEngine engine(runtime());
        (void)engine.load_symphony_mmap(path.string());
    }
    {
        octulip::bach::MambaHfEngine engine(runtime());
        (void)engine.load_symphony_v4(path.string());
    }
    {
        octulip::bach::Rwkv7Engine engine(1);
        (void)engine.load_symphony(path.string());
    }

    std::error_code ec;
    fs::remove(path, ec);
    return 0;
}
