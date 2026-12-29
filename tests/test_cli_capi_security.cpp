// Regression tests for shell-free process launch (run_process) and the
// octulip_math_batch_transform_aos upper bound.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

// Include the hub implementation with its entry point renamed so the test
// can call run_process() directly and provide its own main().
#define main octulip_hub_main
#include "../main.cpp"
#undef main

#include "c_api/octulip_c_api.h"

namespace {

namespace fs = std::filesystem;

std::string g_self_exe;

std::string self_executable(const char* argv0) {
    std::error_code ec;
    const auto abs = fs::absolute(argv0, ec);
    return ec ? std::string(argv0) : abs.string();
}

// Child mode: dump every argument after argv[2] into argv[2], one per line.
int dump_args_child(int argc, char** argv) {
    if (argc < 3) return 2;
    std::ofstream ofs(argv[2], std::ios::binary | std::ios::trunc);
    if (!ofs) return 3;
    for (int i = 3; i < argc; ++i) {
        ofs << argv[i] << '\n';
    }
    return ofs.good() ? 0 : 4;
}

struct ScopedCurrentPath {
    fs::path old;
    explicit ScopedCurrentPath(const fs::path& next) : old(fs::current_path()) {
        fs::current_path(next);
    }
    ~ScopedCurrentPath() {
        std::error_code ec;
        fs::current_path(old, ec);
    }
};

struct ScopedRemoveAll {
    fs::path path;
    explicit ScopedRemoveAll(fs::path p) : path(std::move(p)) {}
    ~ScopedRemoveAll() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::string_view(argv[1]) == "--octulip-dump-args") {
        return dump_args_child(argc, argv);
    }
    if (argc > 0) g_self_exe = self_executable(argv[0]);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

TEST(SecurityCliCapi, RunProcessDoesNotInterpretShellMetacharacters) {
    const fs::path base = fs::temp_directory_path();
    fs::path dir;
    for (int i = 0; i < 100 && dir.empty(); ++i) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs::path candidate =
            base / ("octulip_cli_sec_" + std::to_string(stamp) + "_" + std::to_string(i));
        std::error_code ec;
        if (fs::create_directory(candidate, ec)) dir = candidate;
    }
    ASSERT_FALSE(dir.empty());
    ScopedRemoveAll cleanup(dir);
    ScopedCurrentPath cwd(dir);

    const std::string payload =
        "x; echo pwned > octulip_injected_marker.txt "
        "& echo $(touch octulip_injected_marker.txt) "
        "`touch octulip_injected_marker.txt` && exit 1";
    ASSERT_FALSE(g_self_exe.empty());
    const int rc = run_process(
        {g_self_exe, "--octulip-dump-args", "args_dump.txt", payload});
    EXPECT_EQ(rc, 0);
    EXPECT_FALSE(fs::exists(dir / "octulip_injected_marker.txt"));

    std::ifstream ifs(dir / "args_dump.txt", std::ios::binary);
    ASSERT_TRUE(ifs.good());
    const std::string dumped((std::istreambuf_iterator<char>(ifs)),
                             std::istreambuf_iterator<char>());
    EXPECT_EQ(dumped, payload + "\n");
}

TEST(SecurityCliCapi, RunProcessReportsSpawnFailure) {
    const int rc = run_process({"octulip_missing_binary_for_test_12345"});
    EXPECT_NE(rc, 0);
}

TEST(SecurityCliCapi, AbCheckAppendsHelpOnlyWhenNoExtraArgs) {
    char arg0[] = "octulip";
    char arg1[] = "ab-check";
    char* argv_no_extra[] = {arg0, arg1};
    const auto cmd_default = build_ab_check_cmd(2, argv_no_extra);
    ASSERT_EQ(cmd_default.size(), 3u);
    EXPECT_EQ(cmd_default[1], "tools/run_ab_isolation.py");
    EXPECT_EQ(cmd_default[2], "--help");

    char arg2[] = "--duration=5";
    char* argv_with_extra[] = {arg0, arg1, arg2};
    const auto cmd_custom = build_ab_check_cmd(3, argv_with_extra);
    ASSERT_EQ(cmd_custom.size(), 3u);
    EXPECT_EQ(cmd_custom[1], "tools/run_ab_isolation.py");
    EXPECT_EQ(cmd_custom[2], "--duration=5");
}

TEST(SecurityCliCapi, BatchTransformRejectsCountAboveLimit) {
    OctulipMat4 identity{};
    for (int i = 0; i < 4; ++i) identity.m[i * 4 + i] = 1.0f;

    float data[6] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f};
    octulip_math_batch_transform_aos(identity, data, (1u << 24) + 1u);
    for (int i = 0; i < 6; ++i) EXPECT_FLOAT_EQ(data[i], static_cast<float>(i + 1));

    octulip_math_batch_transform_aos(identity, data, 0xFFFFFFFFu);
    for (int i = 0; i < 6; ++i) EXPECT_FLOAT_EQ(data[i], static_cast<float>(i + 1));

    // Small counts still transform normally.
    octulip_math_batch_transform_aos(identity, data, 2);
    for (int i = 0; i < 6; ++i) EXPECT_FLOAT_EQ(data[i], static_cast<float>(i + 1));
}
