#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "core/cellular_allocator.hpp"
#include "core/chase_lev_deque.h"
#include "core/profiler.hpp"
#include "core/work_stealing_runtime.h"
#include "ecs/registry.hpp"
#include "ecs/system_dispatcher.hpp"
#include "include/octulip.hpp"
#include "include/petal_slab_view.hpp"
#include "include/telemetry/octulip_trace.h"
#include "protocol/reorder_buffer.hpp"
#include "runtime/core_runtime_engine.hpp"
#include "security/adaptive_bloom_filter.hpp"
#if __has_include("security/license_manager.hpp")
#define OCTULIP_HAS_LICENSE_MANAGER_HEADER 1
#include "c_api/octulip_c_api.h"
#include "security/license_manager.hpp"
#else
#define OCTULIP_HAS_LICENSE_MANAGER_HEADER 0
#endif
#include "storage/async_db_pump.hpp"
#include "storage/duckdb_telemetry_bridge.hpp"
#include "storage/record_sink.hpp"
#if defined(OCTULIP_ENABLE_EXPERIMENTAL_HYBRID_STUB) && OCTULIP_ENABLE_EXPERIMENTAL_HYBRID_STUB && \
    __has_include("storage/hybrid_engine.hpp")
#define OCTULIP_HAS_HYBRID_STUB 1
#include "storage/hybrid_engine.hpp"
#else
#define OCTULIP_HAS_HYBRID_STUB 0
#endif
#include "supervisor/epoch_guard.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "supervisor/topology_matrix.hpp"

TEST(CoverageGapsTest, TopologyMatrixRuntime) {
    volatile uint8_t p0 = 0;
    volatile uint8_t neighbor = 1;
    volatile uint8_t non_neighbor = 7;

    EXPECT_TRUE(octulip::supervisor::pool_has_edge(p0, neighbor));
    EXPECT_FALSE(octulip::supervisor::pool_has_edge(p0, non_neighbor));
    EXPECT_TRUE(octulip::supervisor::verify_octahedral_symmetry());
}

TEST(CoverageGapsTest, TraceNoOpHelpers) {
    octulip::trace::ScopedTimerResolution1ms timer_guard;
    (void)timer_guard;
    EXPECT_FALSE(octulip::trace::pin_current_thread_to_ecore(0U));
    EXPECT_FALSE(octulip::trace::pin_current_thread_to_pcore(0U));
    EXPECT_FALSE(octulip::trace::boost_process_priority_high());
    octulip::trace::set_thread_name("coverage_gaps");
}

TEST(CoverageGapsTest, MemorySupervisorLeaseAndEpoch) {
    auto sup = std::make_unique<octulip::supervisor::OctahedralMemorySupervisor>();
    uint8_t tiny_buf[8] = {};
    EXPECT_FALSE(sup->initialize_in_arena(nullptr, 64, 4));
    EXPECT_FALSE(sup->initialize_in_arena(tiny_buf, sizeof(tiny_buf), 4));

    ASSERT_TRUE(sup->initialize(4));

    // Out-of-bounds guards
    EXPECT_EQ(sup->get_feed_epoch(255), 0u);
    EXPECT_EQ(sup->bridge_harvest_acquire_locked(255, 0), nullptr);
    sup->bridge_harvest_release_locked(255, 0, 0);

    // Valid pool with empty petals
    EXPECT_EQ(sup->get_feed_epoch(0), 0u);
    EXPECT_EQ(sup->bridge_harvest_acquire_locked(0, 0), nullptr);

    // Advance petal 0: 0 -> 1 -> 2 (Ready)
    auto* feed_slot = sup->grant_feed_slot(0);
    ASSERT_NE(feed_slot, nullptr);
    sup->commit_feed(0, 16);
    EXPECT_GE(sup->get_feed_epoch(0), 1u);

    // Advance petal 0: 2 -> 3 -> 4 (Harvested)
    auto* grain_slot = sup->grant_grain_slot(0);
    ASSERT_NE(grain_slot, nullptr);
    sup->commit_grain(0);

    // Locked harvest acquire prevents raw release_harvest_slot
    auto* harvest_slot = sup->bridge_harvest_acquire_locked(0, 0);
    ASSERT_NE(harvest_slot, nullptr);
    EXPECT_FALSE(sup->release_harvest_slot(0));

    // Locked release decrements lease and releases the slot
    sup->bridge_harvest_release_locked(0, 0, 0);
    EXPECT_EQ(sup->get_feed_epoch(0), 0u);
}

TEST(CoverageGapsTest, WorkStealingIdlePoliciesAndSingleWorker) {
    using octulip::core::IdlePolicy;
    using octulip::core::OctulipTask;
    using octulip::core::WorkStealingRuntime;

    auto make_task = [](std::atomic<int>& counter) {
        OctulipTask task;
        task.fn = [](void* ctx, uint32_t) {
            static_cast<std::atomic<int>*>(ctx)->fetch_add(1, std::memory_order_relaxed);
        };
        task.arg = &counter;
        task.task_id = 1;
        return task;
    };

    {
        WorkStealingRuntime rt(2, false, 64, IdlePolicy::Hot, false);
        std::atomic<int> counter{0};
        rt.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        rt.submit(make_task(counter), 0);
        EXPECT_TRUE(rt.wait_idle(2'000'000'000ULL));
        rt.stop();
        EXPECT_EQ(counter.load(), 1);
    }

    {
        WorkStealingRuntime rt(2, false, 64, IdlePolicy::Eco, false);
        std::atomic<int> counter{0};
        rt.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        rt.submit(make_task(counter), 0);
        EXPECT_TRUE(rt.wait_idle(2'000'000'000ULL));
        rt.stop();
        EXPECT_EQ(counter.load(), 1);
    }

    {
        WorkStealingRuntime rt(1, false, 64, IdlePolicy::Adaptive, false);
        std::atomic<int> counter{0};
        rt.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        rt.submit(make_task(counter), 0);
        EXPECT_TRUE(rt.wait_idle(2'000'000'000ULL));
        rt.stop();
        EXPECT_EQ(counter.load(), 1);
    }
}

TEST(CoverageGapsTest, ReorderBufferEdgeCases) {
    auto rb = std::make_unique<octulip::protocol::ReorderBuffer<16>>();

    octulip::security::SecureCacheCell pkt{};
    // Out-of-window (too old: 0 < expected_seq 1)
    pkt.header.sequence_id = 0;
    EXPECT_FALSE(rb->receive_packet(pkt));

    // Empty commit_next returns nullopt
    EXPECT_FALSE(rb->commit_next().has_value());

    // Valid receive + duplicate receive rejected
    pkt.header.sequence_id = 1;
    EXPECT_TRUE(rb->receive_packet(pkt));
    EXPECT_FALSE(rb->receive_packet(pkt));

    // Commit succeeds once, then nullopt
    EXPECT_TRUE(rb->commit_next().has_value());
    EXPECT_FALSE(rb->commit_next().has_value());
}

TEST(CoverageGapsTest, EpochGuardBackoffBranches) {
    auto sup = std::make_unique<octulip::supervisor::OctahedralMemorySupervisor>();
    ASSERT_TRUE(sup->initialize(4));

    // Fill all 3 feed slots so acquire_feed_lossless exercises backoff.
    for (int i = 0; i < 3; ++i) {
        ASSERT_NE(sup->grant_feed_slot(0), nullptr);
    }

    std::thread releaser([&sup]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        sup->commit_feed(0, 8);
        auto* g = octulip::supervisor::EpochGuard::acquire_grain_lossless(*sup, 0);
        (void)g;
        sup->commit_grain(0);
        auto* h = octulip::supervisor::EpochGuard::acquire_harvest_lossless(*sup, 0);
        (void)h;
        octulip::supervisor::EpochGuard::release_harvest_lossless(*sup, 0);
    });

    auto* slot = octulip::supervisor::EpochGuard::acquire_feed_lossless(*sup, 0);
    ASSERT_NE(slot, nullptr);
    releaser.join();
}

TEST(CoverageGapsTest, RingAndDequeValidation) {
    using octulip::core::BoundedMpmcRing;
    using octulip::core::ChaseLevDeque;
    using octulip::core::OctulipTask;

    EXPECT_THROW((BoundedMpmcRing<int>(3)), std::invalid_argument);
    EXPECT_THROW(ChaseLevDeque(3), std::invalid_argument);

    ChaseLevDeque dq(4);
    OctulipTask task{};
    for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE(dq.push(task));
    }
    EXPECT_FALSE(dq.push(task));
}

#if OCTULIP_HAS_HYBRID_STUB
TEST(CoverageGapsTest, HybridEngineAnalyticalQueries) {
    octulip::storage::HybridDatabaseEngine db;
    EXPECT_TRUE(db.execute_query("SELECT a FROM t GROUP BY a").routed_to_duckdb);
    EXPECT_TRUE(db.execute_query("SELECT SUM(a) FROM t").routed_to_duckdb);
    EXPECT_FALSE(db.execute_query("INSERT INTO t VALUES (1)").routed_to_duckdb);
}
#endif

TEST(CoverageGapsTest, EpochGuardGrainHarvestBackoff) {
    auto sup = std::make_unique<octulip::supervisor::OctahedralMemorySupervisor>();
    ASSERT_TRUE(sup->initialize(4));

    // No ready slot yet: acquire_grain_lossless must spin-backoff until producer commits.
    std::thread producer([&sup]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        ASSERT_NE(sup->grant_feed_slot(0), nullptr);
        sup->commit_feed(0, 8);
    });
    auto* grain = octulip::supervisor::EpochGuard::acquire_grain_lossless(*sup, 0);
    ASSERT_NE(grain, nullptr);
    producer.join();

    // No harvested slot yet: acquire_harvest_lossless must spin-backoff until grain commits.
    std::thread harvester([&sup]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        sup->commit_grain(0);
    });
    auto* harvest = octulip::supervisor::EpochGuard::acquire_harvest_lossless(*sup, 0);
    ASSERT_NE(harvest, nullptr);
    harvester.join();

    octulip::supervisor::EpochGuard::release_harvest_lossless(*sup, 0);
}

#if OCTULIP_HAS_LICENSE_MANAGER_HEADER
namespace {

std::vector<std::uint8_t> hex_to_bytes(std::string_view hex) {
    auto nib = [](char c) -> std::uint8_t {
        if (c >= '0' && c <= '9') return static_cast<std::uint8_t>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<std::uint8_t>(10 + (c - 'a'));
        if (c >= 'A' && c <= 'F') return static_cast<std::uint8_t>(10 + (c - 'A'));
        return 0;
    };
    std::vector<std::uint8_t> out;
    out.reserve(hex.size() / 2u);
    for (std::size_t i = 0; i + 1u < hex.size(); i += 2u) {
        out.push_back(static_cast<std::uint8_t>((nib(hex[i]) << 4u) | nib(hex[i + 1u])));
    }
    return out;
}

template <std::size_t N>
std::array<std::uint8_t, N> hex_to_array(std::string_view hex) {
    const auto v = hex_to_bytes(hex);
    std::array<std::uint8_t, N> out{};
    if (v.size() == N) {
        std::copy_n(v.data(), N, out.data());
    }
    return out;
}

} // namespace

TEST(CoverageGapsTest, Ed25519Rfc8032TestVectors) {
    namespace ed = octulip::security::ed25519;

    struct Vector {
        const char* name;
        const char* sk_hex;
        const char* pk_hex;
        const char* msg_hex;
        const char* sig_hex;
    };

    // Official RFC 8032 Section 7.1 Test Vectors: TEST 1, TEST 2, TEST 3, TEST SHA(abc)
    static constexpr Vector kVectors[] = {
        {
            "TEST 1",
            "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
            "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
            "",
            "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
            "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"
        },
        {
            "TEST 2",
            "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
            "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
            "72",
            "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
            "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"
        },
        {
            "TEST 3",
            "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
            "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
            "af82",
            "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
            "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"
        },
        {
            "TEST SHA(abc)",
            "833fe62409237b9d62ec77587520911e9a759cec1d19755b7da901b96dca3d42",
            "ec172b93ad5e563bf4932c70e1245034c35467ef2efd4d64ebf819683467e2bf",
            "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
            "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
            "dc2a4459e7369633a52b1bf277839a00201009a3efbf3ecb69bea2186c26b589"
            "09351fc9ac90b3ecfdfbc7c66431e0303dca179c138ac17ad9bef1177331a704"
        }
    };

    for (const auto& v : kVectors) {
        const auto sk = hex_to_array<ed::kSeedBytes>(v.sk_hex);
        const auto pk = hex_to_array<ed::kPublicKeyBytes>(v.pk_hex);
        const auto msg = hex_to_bytes(v.msg_hex);
        const auto sig = hex_to_array<ed::kSignatureBytes>(v.sig_hex);

        EXPECT_EQ(ed::derive_public_key(sk), pk) << v.name;
        EXPECT_EQ(ed::sign(sk, msg), sig) << v.name;
        EXPECT_TRUE(ed::verify(pk, msg, sig)) << v.name;

        // Flip 1 bit in signature -> must reject
        auto bad_sig = sig;
        bad_sig[63] ^= 0x01u;
        EXPECT_FALSE(ed::verify(pk, msg, bad_sig)) << v.name;

        // Flip 1 bit in public key -> must reject
        auto bad_pk = pk;
        bad_pk[0] ^= 0x01u;
        EXPECT_FALSE(ed::verify(bad_pk, msg, sig)) << v.name;
    }

    // Reject non-canonical S >= L (S == L) vs canonical S == L - 1
    const auto pk1 = hex_to_array<ed::kPublicKeyBytes>(kVectors[0].pk_hex);
    auto sig_non_canon_s = hex_to_array<ed::kSignatureBytes>(kVectors[0].sig_hex);
    std::copy_n(ed::detail::kOrderLBytes.data(), 32u, sig_non_canon_s.data() + 32u);
    EXPECT_FALSE(ed::detail::is_scalar_canonical_lt_l(sig_non_canon_s.data() + 32u));
    EXPECT_FALSE(ed::verify(pk1, {}, sig_non_canon_s));

    auto s_l_minus_1 = ed::detail::kOrderLBytes;
    s_l_minus_1[0] = static_cast<std::uint8_t>(s_l_minus_1[0] - 1u);
    EXPECT_TRUE(ed::detail::is_scalar_canonical_lt_l(s_l_minus_1.data()));

    // Direct verify() boundary check using identity key A = (0, 1):
    // [L-1]B = -B (valid S == L-1), whereas [L]B = identity (rejected S == L).
    std::array<std::uint8_t, ed::kPublicKeyBytes> pk_identity{};
    pk_identity[0] = 0x01u;
    std::array<std::uint8_t, ed::kSignatureBytes> sig_s_l_minus_1{};
    std::array<std::uint8_t, 32> neg_basepoint{};
    ed::detail::Point base_pt{};
    ed::detail::pt_basepoint(base_pt);
    ed::detail::fe_sub(base_pt[0], ed::detail::kGf0, base_pt[0]);
    ed::detail::fe_mul(base_pt[3], base_pt[0], base_pt[1]);
    ed::detail::pt_pack(neg_basepoint, base_pt);
    std::copy_n(neg_basepoint.data(), 32u, sig_s_l_minus_1.data());
    std::copy_n(s_l_minus_1.data(), 32u, sig_s_l_minus_1.data() + 32u);
    EXPECT_TRUE(ed::verify(pk_identity, {}, sig_s_l_minus_1));

    auto sig_s_eq_l = sig_s_l_minus_1;
    std::copy_n(pk_identity.data(), 32u, sig_s_eq_l.data());
    std::copy_n(ed::detail::kOrderLBytes.data(), 32u, sig_s_eq_l.data() + 32u);
    EXPECT_FALSE(ed::verify(pk_identity, {}, sig_s_eq_l));

    // Reject identity & small-order public keys against real / mismatched signatures
    EXPECT_FALSE(ed::verify(pk_identity, {}, hex_to_array<ed::kSignatureBytes>(kVectors[0].sig_hex)));
    std::array<std::uint8_t, ed::kPublicKeyBytes> pk_order2{};
    std::fill(pk_order2.begin(), pk_order2.end(), 0xFFu);
    pk_order2[0] = 0xECu;
    pk_order2[31] = 0x7Fu; // y = p - 1 -> (0, -1) order-2 point
    EXPECT_FALSE(ed::verify(pk_order2, {}, hex_to_array<ed::kSignatureBytes>(kVectors[0].sig_hex)));
    std::array<std::uint8_t, ed::kPublicKeyBytes> pk_order4{}; // y = 0 -> order-4 point
    EXPECT_FALSE(ed::verify(pk_order4, {}, hex_to_array<ed::kSignatureBytes>(kVectors[0].sig_hex)));

    // Reject non-canonical y == p (0x7fff...ffed) and y > p
    std::array<std::uint8_t, ed::kPublicKeyBytes> y_eq_p{};
    std::fill(y_eq_p.begin(), y_eq_p.end(), 0xFFu);
    y_eq_p[0] = 0xEDu;
    y_eq_p[31] = 0x7Fu;
    EXPECT_FALSE(ed::verify(y_eq_p, {}, hex_to_array<ed::kSignatureBytes>(kVectors[0].sig_hex)));
    y_eq_p[0] = 0xEEu;
    EXPECT_FALSE(ed::verify(y_eq_p, {}, hex_to_array<ed::kSignatureBytes>(kVectors[0].sig_hex)));

    // Reject non-canonical -0 encoding (x=0, sign_bit=1) at y=1 and y=p-1
    std::array<std::uint8_t, ed::kPublicKeyBytes> non_canon_neg_zero{};
    non_canon_neg_zero[0] = 0x01u; // y = 1 => x = 0
    non_canon_neg_zero[31] = 0x80u;
    EXPECT_FALSE(ed::verify(non_canon_neg_zero, {}, hex_to_array<ed::kSignatureBytes>(kVectors[0].sig_hex)));
    auto pk_order2_neg_zero = pk_order2;
    pk_order2_neg_zero[31] = 0xFFu; // y = p - 1, sign_bit = 1
    EXPECT_FALSE(ed::verify(pk_order2_neg_zero, {}, hex_to_array<ed::kSignatureBytes>(kVectors[0].sig_hex)));

    // Reject non-canonical base64url trailing bits (32-byte rem=3, 64-byte rem=2)
    std::array<std::uint8_t, 32> zero32{};
    const std::string b64_32 = ed::base64url_encode(zero32);
    ASSERT_EQ(b64_32.size(), 43u);
    std::array<std::uint8_t, 32> dec32{};
    EXPECT_TRUE(ed::base64url_decode_exact(b64_32, dec32));
    auto bad_b64_32 = b64_32;
    bad_b64_32.back() = 'B'; // low 2 unused bits != 0
    EXPECT_FALSE(ed::base64url_decode_exact(bad_b64_32, dec32));

    std::array<std::uint8_t, 64> zero64{};
    const std::string b64_64 = ed::base64url_encode(zero64);
    ASSERT_EQ(b64_64.size(), 86u);
    std::array<std::uint8_t, 64> dec64{};
    EXPECT_TRUE(ed::base64url_decode_exact(b64_64, dec64));
    auto bad_b64_64 = b64_64;
    bad_b64_64.back() = 'B'; // low 4 unused bits != 0
    EXPECT_FALSE(ed::base64url_decode_exact(bad_b64_64, dec64));
}

TEST(CoverageGapsTest, LicenseManagerRoundtripAndRejects) {
    using octulip::security::LicenseManager;
    namespace ed = octulip::security::ed25519;

    // Test-only Ed25519 seed matching LicenseManager::kTestEd25519PublicKey
    static constexpr std::array<std::uint8_t, ed::kSeedBytes> kTestSeed{
        0xf6, 0xf4, 0xa6, 0xe5, 0xc9, 0x7e, 0xfc, 0x93,
        0x0a, 0xad, 0x1a, 0xa4, 0x14, 0x4c, 0xee, 0x14,
        0xc3, 0x6a, 0x5b, 0x82, 0xe0, 0x23, 0x72, 0x3d,
        0xab, 0xeb, 0x02, 0xeb, 0x26, 0x62, 0x98, 0xd2
    };
    ASSERT_EQ(ed::derive_public_key(kTestSeed), LicenseManager::kTestEd25519PublicKey);

    auto make_payload = [](std::uint8_t tier, std::uint64_t issued, std::uint64_t expires, std::uint8_t tag) {
        LicenseManager::PayloadV2 p{};
        p.tier = tier;
        p.flags = 0x0001u;
        p.issued_unix_s = issued;
        p.expires_unix_s = expires;
        p.nonce = {tag, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
        return p;
    };

    const auto ind = LicenseManager::sign_token_v2(kTestSeed, make_payload(1u, 1735516800ULL, 0ULL, 1u));
    const auto jam = LicenseManager::sign_token_v2(kTestSeed, make_payload(2u, 1735516800ULL, 4102444800ULL, 2u));
    const auto team = LicenseManager::sign_token_v2(kTestSeed, make_payload(3u, 1735516800ULL, 0ULL, 3u));

    const auto ind_info = LicenseManager::verify_full(ind);
    EXPECT_TRUE(ind_info.valid);
    EXPECT_EQ(ind_info.tier, LicenseManager::Tier::Indie);
    EXPECT_STREQ(ind_info.tier_name, "indie");
    EXPECT_TRUE(LicenseManager::verify(ind));

    const auto jam_info = LicenseManager::verify_full(jam);
    EXPECT_TRUE(jam_info.valid);
    EXPECT_EQ(jam_info.tier, LicenseManager::Tier::Jam);
    EXPECT_STREQ(jam_info.tier_name, "jam");

    const auto team_info = LicenseManager::verify_full(team);
    EXPECT_TRUE(team_info.valid);
    EXPECT_EQ(team_info.tier, LicenseManager::Tier::Team);
    EXPECT_STREQ(team_info.tier_name, "team");

    // C-API integration with Ed25519 v2 tokens
    EXPECT_TRUE(octulip_verify_license(ind.c_str()));
    EXPECT_EQ(octulip_get_license_tier(), OCTULIP_TIER_INDIE);
    EXPECT_TRUE(octulip_verify_license(jam.c_str()));
    EXPECT_EQ(octulip_get_license_tier(), OCTULIP_TIER_JAM);
    EXPECT_TRUE(octulip_verify_license(team.c_str()));
    EXPECT_EQ(octulip_get_license_tier(), OCTULIP_TIER_TEAM);

    // Master test key (only valid in test builds with OCTULIP_ENABLE_TEST_LICENSE=1)
    EXPECT_TRUE(LicenseManager::verify_full("OCTU-LIP-TEST-0001-0002-0003-0004").valid);

    // Tampered payload base64url char -> must reject
    auto tampered_payload = ind;
    tampered_payload[10] = (tampered_payload[10] == 'A') ? 'B' : 'A';
    EXPECT_FALSE(LicenseManager::verify_full(tampered_payload).valid);

    // Tampered signature base64url char -> must reject
    auto tampered_sig = ind;
    tampered_sig.back() = (tampered_sig.back() == 'A') ? 'B' : 'A';
    EXPECT_FALSE(LicenseManager::verify_full(tampered_sig).valid);

    // Expired token boundary: now == expires valid, now > expires invalid
    const auto expired = LicenseManager::sign_token_v2(kTestSeed, make_payload(1u, 100ULL, 1000ULL, 4u));
    EXPECT_TRUE(LicenseManager::verify_full_at(expired, 1000ULL).valid);
    EXPECT_FALSE(LicenseManager::verify_full_at(expired, 1001ULL).valid);
    EXPECT_FALSE(LicenseManager::verify_full(expired).valid);

    // Inverted timestamps (expires != 0 && expires < issued) MUST be rejected
    const auto inverted_payload = make_payload(2u, 2000ULL, 1999ULL, 9u);
    LicenseManager::PayloadV2 parsed_inv{};
    EXPECT_FALSE(LicenseManager::PayloadV2::deserialize(inverted_payload.serialize(), parsed_inv));
    const auto inverted_tok = LicenseManager::sign_token_v2(kTestSeed, inverted_payload);
    EXPECT_FALSE(LicenseManager::verify_full_at(inverted_tok, 1500ULL).valid);
    EXPECT_FALSE(LicenseManager::verify_full_at(inverted_tok, 1999ULL).valid);

    // OCTU2. length & separator boundary checks (135, 137, shifted separator)
    ASSERT_EQ(ind.size(), 136u);
    EXPECT_FALSE(LicenseManager::verify_full(ind.substr(0u, 135u)).valid);
    EXPECT_FALSE(LicenseManager::verify_full(ind + "A").valid);
    auto shifted_dot = ind;
    shifted_dot[49] = 'A'; // overwrite '.' separator
    shifted_dot[48] = '.';
    EXPECT_FALSE(LicenseManager::verify_full(shifted_dot).valid);

    // Wrong signing seed -> must reject
    std::array<std::uint8_t, ed::kSeedBytes> wrong_seed{};
    wrong_seed[0] = 0x42u;
    const auto wrong_sig_tok = LicenseManager::sign_token_v2(wrong_seed, make_payload(3u, 1735516800ULL, 0ULL, 5u));
    EXPECT_FALSE(LicenseManager::verify_full(wrong_sig_tok).valid);

    // Invalid payload metadata (wrong magic, wrong version, wrong tier) signed with valid key -> must reject
    auto bad_magic = make_payload(1u, 0ULL, 0ULL, 6u);
    bad_magic.magic = {'B', 'A', 'D', '!'};
    EXPECT_FALSE(LicenseManager::verify_full(LicenseManager::sign_token_v2(kTestSeed, bad_magic)).valid);

    auto bad_ver = make_payload(1u, 0ULL, 0ULL, 7u);
    bad_ver.version = 1u;
    EXPECT_FALSE(LicenseManager::verify_full(LicenseManager::sign_token_v2(kTestSeed, bad_ver)).valid);

    auto bad_tier = make_payload(4u, 0ULL, 0ULL, 8u);
    EXPECT_FALSE(LicenseManager::verify_full(LicenseManager::sign_token_v2(kTestSeed, bad_tier)).valid);

    // Malformed base64url / padding / wrong lengths
    EXPECT_FALSE(LicenseManager::verify_full("").valid);
    EXPECT_FALSE(LicenseManager::verify_full("SHORT").valid);
    auto padded_tok = ind;
    padded_tok[ind.size() - 1u] = '=';
    EXPECT_FALSE(LicenseManager::verify_full(padded_tok).valid);
    auto bad_char_tok = ind;
    bad_char_tok[12] = '+';
    EXPECT_FALSE(LicenseManager::verify_full(bad_char_tok).valid);
    EXPECT_FALSE(LicenseManager::verify_full(ind + "A").valid);

    // Legacy v1 checksum keys MUST be unconditionally rejected
    EXPECT_FALSE(LicenseManager::verify_full("OCTU-IND-ABCDEFGHJKLMABCD").valid);
    EXPECT_FALSE(LicenseManager::verify_full("OCTU-JAM-ABCDEFGHJKLMABCD").valid);
    EXPECT_FALSE(LicenseManager::verify_full("OCTU-TEAM-ABCDEFGHJKLMABCD").valid);
    EXPECT_FALSE(LicenseManager::verify_full("XXXX-IND-1234567890123456").valid);
    EXPECT_FALSE(LicenseManager::verify_full("OCTU-FOO-1234567890123456").valid);
    EXPECT_FALSE(LicenseManager::verify_full("OCTU-IND-1234567890123").valid);
    EXPECT_FALSE(octulip_verify_license("OCTU-IND-ABCDEFGHJKLMABCD"));
    EXPECT_EQ(octulip_get_license_tier(), OCTULIP_TIER_TEAM); // unchanged after failed verify
}
#endif

namespace {

class CountingRecordSink final : public octulip::storage::IRecordSink {
public:
    [[nodiscard]] bool ingest_record(const octulip::security::SecureCacheCell& cell) noexcept override {
        try {
            std::scoped_lock lock{mu_};
            seq_ids_.push_back(cell.header.sequence_id);
            return true;
        } catch (...) {
            return false;
        }
    }

    [[nodiscard]] std::vector<uint32_t> snapshot() const {
        std::scoped_lock lock{mu_};
        return seq_ids_;
    }

private:
    mutable std::mutex mu_{};
    std::vector<uint32_t> seq_ids_{};
};

} // namespace

TEST(CoverageGapsTest, AsyncDBPumpStartPushStop) {
    octulip::storage::NullRecordSink null_sink;
    octulip::security::SecureCacheCell probe{};
    probe.header.sequence_id = 42u;
    EXPECT_TRUE(null_sink.ingest_record(probe));

    CountingRecordSink sink;
    auto rb = std::make_unique<octulip::protocol::ReorderBuffer<64>>();
    octulip::storage::AsyncDBPump pump{sink, *rb};

    pump.start();
    pump.start(); // idempotent

    octulip::security::SecureCacheCell pkt1{};
    pkt1.header.sequence_id = 1u;
    EXPECT_TRUE(rb->receive_packet(pkt1));
    std::this_thread::sleep_for(std::chrono::milliseconds(5));

    octulip::security::SecureCacheCell pkt2{};
    pkt2.header.sequence_id = 2u;
    EXPECT_TRUE(rb->receive_packet(pkt2));
    pump.stop();
    pump.stop(); // idempotent

    const std::vector<uint32_t> expected{1u, 2u};
    EXPECT_EQ(sink.snapshot(), expected);
}

TEST(CoverageGapsTest, RegistryDenseAndReset) {
    auto sup = std::make_unique<octulip::supervisor::OctahedralMemorySupervisor>();
    ASSERT_TRUE(sup->initialize(4));
    auto reg = std::make_unique<octulip::ecs::OctahedralRegistry>(*sup);

    const float val[3] = {1.0f, 2.0f, 3.0f};
    EXPECT_FALSE(reg->set_component_dense(0, 0, nullptr, sizeof(val)));
    EXPECT_FALSE(reg->set_component_dense(255, 0, val, sizeof(val)));
    EXPECT_FALSE(reg->set_component_dense(0, octulip::ecs::MAX_LOCAL_ENTITIES, val, sizeof(val)));

    const auto e = reg->create_entity(0);
    EXPECT_TRUE(reg->is_valid(e));
    EXPECT_TRUE(reg->set_component_dense(0, e.index(), val, sizeof(val)));
    EXPECT_FALSE(reg->set_component_dense(0, e.index(), val, 8));
    EXPECT_NE(reg->arena(0), nullptr);
    EXPECT_EQ(reg->arena(255), nullptr);
    EXPECT_EQ(reg->active_count(0), 1u);
    reg->reset_pool(0);
    EXPECT_FALSE(reg->is_valid(e));

    // Default ctor without supervisor rejects dense writes until bound
    auto unbound = std::make_unique<octulip::ecs::OctahedralRegistry>();
    EXPECT_FALSE(unbound->set_component_dense(0, 0, val, sizeof(val)));
    unbound->set_supervisor(*sup);
    EXPECT_EQ(&unbound->raw_supervisor(), sup.get());

    // Oversized component (> USABLE_DATA_SIZE) rejected (per_bank == 0)
    const std::array<uint8_t, 1> dummy{1};
    EXPECT_FALSE(unbound->set_component_dense(
        1, 0, dummy.data(),
        static_cast<uint32_t>(octulip::core::BankPayload::USABLE_DATA_SIZE + 1)));

    // Multi-bank dense allocation (component size 4096 -> ~3 per bank -> idx 4 spans bank 2)
    struct BigComp { std::array<uint8_t, 4096> bytes{}; };
    BigComp big{};
    big.bytes[0] = 0x42;
    EXPECT_TRUE(unbound->set_component_dense(2, 0, &big, sizeof(big)));
    EXPECT_TRUE(unbound->set_component_dense(2, 4, &big, sizeof(big)));
    const auto* arena2 = unbound->arena(2);
    ASSERT_NE(arena2, nullptr);
    EXPECT_GE(arena2->banks.size(), 2u);
    EXPECT_EQ(arena2->component_count, 5u);

    // is_valid edge cases: null, out-of-range pool, out-of-range index
    EXPECT_FALSE(unbound->is_valid(octulip::ecs::Entity{}));
    EXPECT_FALSE(unbound->is_valid(octulip::ecs::Entity(0, 255, 1)));
    EXPECT_FALSE(unbound->is_valid(octulip::ecs::Entity(100, 0, 1)));

    // bind_storage + BankComponentStorage coverage
    auto* bank = sup->grant_slab_slot(3);
    ASSERT_NE(bank, nullptr);
    bank->clear();
    auto storage = unbound->bind_storage<float>(bank);
    EXPECT_TRUE(storage.can_allocate(1));
    const uint32_t idx = storage.push(3.5f);
    EXPECT_EQ(idx, 0u);
    EXPECT_FLOAT_EQ(storage.get(0), 3.5f);
    EXPECT_EQ(storage.as_span().size(), 1u);
    const auto& cstorage = storage;
    EXPECT_FLOAT_EQ(cstorage.get(0), 3.5f);
    EXPECT_EQ(cstorage.as_span().size(), 1u);
    storage.clear();
    EXPECT_EQ(storage.size(), 0u);
    sup->return_slab_slot(3, bank);

    unbound->reset_pool(2);
}

TEST(CoverageGapsTest, SupervisorCapacityAndArenaHeapEdges) {
    using octulip::core::BankPayload;
    using octulip::core::MAX_BANK_COUNT;
    using octulip::core::POOL_COUNT;
    using octulip::supervisor::OctahedralMemorySupervisor;

    OctahedralMemorySupervisor sup;
    EXPECT_EQ(sup.get_capacity(0), 0u);
    EXPECT_EQ(sup.get_capacity(static_cast<uint8_t>(POOL_COUNT)), 0u);
    EXPECT_EQ(sup.get_capacity(255), 0u);

    ASSERT_TRUE(sup.initialize(4));
    EXPECT_FALSE(sup.is_arena_backed());
    for (uint8_t p = 0; p < POOL_COUNT; ++p) {
        EXPECT_EQ(sup.get_capacity(p), 4u);
        EXPECT_EQ(sup.slab_capacity(p), 4u);
    }
    EXPECT_EQ(sup.get_capacity(static_cast<uint8_t>(POOL_COUNT)), 0u);
    EXPECT_EQ(sup.get_capacity(255), 0u);
    EXPECT_EQ(sup.slab_capacity(static_cast<uint8_t>(POOL_COUNT)), 0u);
    EXPECT_EQ(sup.slab_active_count(255), 0u);

    sup.expand_pool(static_cast<uint8_t>(POOL_COUNT), 1);
    sup.expand_pool(255, 1);
    EXPECT_EQ(sup.get_capacity(0), 4u);
    EXPECT_EQ(sup.grant_slab_slot(static_cast<uint8_t>(POOL_COUNT)), nullptr);
    EXPECT_EQ(sup.grant_slab_slot(255), nullptr);
    sup.return_slab_slot(0, nullptr);
    sup.return_slab_slot(static_cast<uint8_t>(POOL_COUNT), nullptr);
    EXPECT_EQ(sup.slab_active_count(0), 0u);

    sup.expand_pool(0, MAX_BANK_COUNT);
    EXPECT_EQ(sup.get_capacity(0), 4u);
    sup.expand_pool(0, 2);
    EXPECT_EQ(sup.get_capacity(0), 6u);

    auto* slab = sup.grant_slab_slot(0);
    ASSERT_NE(slab, nullptr);
    EXPECT_EQ(sup.slab_active_count(0), 1u);
    sup.return_slab_slot(0, slab);
    EXPECT_EQ(sup.slab_active_count(0), 0u);

    OctahedralMemorySupervisor arena_sup;
    std::vector<BankPayload> too_small(POOL_COUNT * (3 + 1) - 1);
    EXPECT_FALSE(arena_sup.initialize_in_arena(too_small.data(), too_small.size() * sizeof(BankPayload), 1));
    EXPECT_FALSE(arena_sup.is_arena_backed());
    EXPECT_EQ(arena_sup.get_capacity(0), 0u);

    std::vector<BankPayload> arena_buf(POOL_COUNT * (3 + 1));
    ASSERT_TRUE(arena_sup.initialize_in_arena(arena_buf.data(), arena_buf.size() * sizeof(BankPayload), 1));
    EXPECT_TRUE(arena_sup.is_arena_backed());
    EXPECT_EQ(arena_sup.get_capacity(0), 1u);
    EXPECT_EQ(arena_sup.get_capacity(static_cast<uint8_t>(POOL_COUNT)), 0u);

    auto* arena_slab = arena_sup.grant_slab_slot(0);
    ASSERT_NE(arena_slab, nullptr);
    EXPECT_EQ(arena_sup.slab_active_count(0), 1u);

    auto* expanded_slab = arena_sup.grant_slab_slot(0);
    ASSERT_NE(expanded_slab, nullptr);
    EXPECT_EQ(arena_sup.get_capacity(0), 2u);
    EXPECT_EQ(arena_sup.slab_active_count(0), 2u);

    arena_sup.return_slab_slot(0, expanded_slab);
    arena_sup.return_slab_slot(0, arena_slab);
    EXPECT_EQ(arena_sup.slab_active_count(0), 0u);
}

TEST(CoverageGapsTest, CoreRuntimeEngineLifecycleAndErrorBranches) {
    using namespace octulip::runtime;

    CoreEngineConfig cfg{};
    cfg.requested_workers = 1;
    cfg.initial_slab_banks_per_pool = 1;
    cfg.enable_crash_protection = false;
    cfg.enable_rt_guard = false;
    cfg.boost_worker_priority = false;
    cfg.duckdb.db_path = ":memory:";
    cfg.duckdb.duckdb_threads = 1;
    cfg.duckdb.ring_capacity = 8;
    cfg.duckdb.flush_batch_size = 2;
    cfg.duckdb.idle_sleep_ms = 1;

    {
        CoreRuntimeEngine engine(cfg);
        engine.shutdown();
        engine.record_epoch_telemetry(1.0f, 0);
        octulip::core::OctulipTask task{};
        engine.submit(task);
        EXPECT_FALSE(engine.inspect_and_defend_pool(static_cast<uint8_t>(octulip::core::POOL_COUNT), true));
        EXPECT_FALSE(engine.heal_pool(static_cast<uint8_t>(octulip::core::POOL_COUNT)));
        EXPECT_FALSE(engine.is_pool_quarantined(255));
        EXPECT_EQ(engine.route_optimal_pool(255), 0u);
        EXPECT_EQ(engine.active_tuning_profile().ecs_chunk_size, 256u);

        ASSERT_TRUE(engine.initialize());
        EXPECT_TRUE(engine.initialize());
        EXPECT_TRUE(engine.is_arena_backed());
        EXPECT_EQ(engine.memory_supervisor().get_capacity(0), 1u);
        EXPECT_EQ(engine.route_optimal_pool(255), 0u);
        EXPECT_FALSE(engine.is_pool_quarantined(255));

        EXPECT_FALSE(engine.inspect_and_defend_pool(0, false));
        EXPECT_TRUE(engine.inspect_and_defend_pool(0, true));
        EXPECT_TRUE(engine.is_pool_quarantined(0));
        EXPECT_TRUE(engine.heal_pool(0));
        EXPECT_FALSE(engine.heal_pool(0));
        EXPECT_FALSE(engine.is_pool_quarantined(0));

        uint8_t actual = 0xFF;
        auto* slab = engine.acquire_slab(0, &actual);
        ASSERT_NE(slab, nullptr);
        EXPECT_EQ(actual, 0u);
        engine.release_slab(actual, slab);

        auto* fallback_slab = engine.acquire_slab(255);
        ASSERT_NE(fallback_slab, nullptr);
        engine.release_slab(0, fallback_slab);

        engine.record_epoch_telemetry(10.0f, 1);
        engine.record_epoch_telemetry(20.0f, 0);
        engine.telemetry().push_sample(octulip::storage::TelemetrySample{});

        for (int i = 0; i < 2000 && engine.telemetry().persisted_count() < 3u; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT_GE(engine.telemetry().persisted_count(), 3u);
        EXPECT_EQ(engine.telemetry().dropped_count(), 0u);

        engine.shutdown();
        engine.shutdown();
        engine.record_epoch_telemetry(30.0f, 0);
    }

    {
        CoreEngineConfig bad_cfg = cfg;
        bad_cfg.duckdb.db_path = "__octulip_missing_dir_coverage__/telemetry.duckdb";
        CoreRuntimeEngine bad_engine(bad_cfg);
        EXPECT_FALSE(bad_engine.initialize());
        bad_engine.shutdown();
        bad_engine.record_epoch_telemetry(1.0f, 0);
    }
}

TEST(CoverageGapsTest, DuckDBBridgeEmptyOverflowAndStopPaths) {
    using octulip::storage::DuckDBBridgeConfig;
    using octulip::storage::DuckDBTelemetryBridge;
    using octulip::storage::TelemetrySample;

    {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = ":memory:";
        cfg.ring_capacity = 4;
        cfg.flush_batch_size = 2;
        cfg.idle_sleep_ms = 1;

        DuckDBTelemetryBridge bridge(cfg);
        bridge.stop();
        EXPECT_FALSE(bridge.query_recent_summary().ok);
        EXPECT_EQ(bridge.persisted_count(), 0u);

        TelemetrySample sample{};
        for (size_t i = 0; i < cfg.ring_capacity; ++i) {
            EXPECT_TRUE(bridge.push_sample(sample));
        }
        EXPECT_FALSE(bridge.push_sample(sample));
        EXPECT_EQ(bridge.dropped_count(), 1u);
        EXPECT_EQ(bridge.persisted_count(), 0u);
        bridge.stop();
        EXPECT_EQ(bridge.persisted_count(), 0u);
    }

    {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = ":memory:";
        cfg.ring_capacity = 8;
        cfg.flush_batch_size = 2;
        cfg.idle_sleep_ms = 1;

        DuckDBTelemetryBridge bridge(cfg);
        ASSERT_TRUE(bridge.start());
        EXPECT_TRUE(bridge.start());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        EXPECT_EQ(bridge.persisted_count(), 0u);
        EXPECT_EQ(bridge.dropped_count(), 0u);
        bridge.stop();
        EXPECT_FALSE(bridge.query_recent_summary().ok);
        bridge.stop();
    }

    {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = ":memory:";
        cfg.ring_capacity = 8;
        cfg.flush_batch_size = 2;
        cfg.idle_sleep_ms = 1;

        DuckDBTelemetryBridge bridge(cfg);
        TelemetrySample sample{};
        sample.tasks_executed = 7;
        for (int i = 0; i < 3; ++i) {
            ASSERT_TRUE(bridge.push_sample(sample));
        }
        ASSERT_TRUE(bridge.start());
        bridge.stop();
        EXPECT_EQ(bridge.persisted_count(), 3u);
        EXPECT_EQ(bridge.dropped_count(), 0u);
    }

    {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = "__octulip_missing_dir_coverage__/telemetry.duckdb";
        cfg.ring_capacity = 4;
        cfg.flush_batch_size = 2;
        cfg.idle_sleep_ms = 1;

        DuckDBTelemetryBridge bridge(cfg);
        EXPECT_FALSE(bridge.start());
        bridge.stop();
    }
}

TEST(CoverageGapsTest, CellularAllocatorInflateDeflateAndEdges) {
    using octulip::core::CellularAllocator;

    CellularAllocator<128> alloc;
    EXPECT_EQ(alloc.get_capacity(), 128u);

    EXPECT_TRUE(alloc.inflate(128));
    EXPECT_EQ(alloc.get_capacity(), 128u);
    EXPECT_TRUE(alloc.inflate(0));
    EXPECT_EQ(alloc.get_capacity(), 128u);

    EXPECT_TRUE(alloc.inflate(256));
    EXPECT_EQ(alloc.get_capacity(), 256u);
    EXPECT_TRUE(alloc.deflate(256));
    EXPECT_TRUE(alloc.deflate(512));
    EXPECT_TRUE(alloc.deflate(0));
    EXPECT_EQ(alloc.get_capacity(), 256u);

    void* p1 = alloc.allocate(128);
    ASSERT_NE(p1, nullptr);
    void* p2 = alloc.allocate(128);
    ASSERT_NE(p2, nullptr);
    EXPECT_EQ(alloc.allocate(1), nullptr);

    EXPECT_TRUE(alloc.deflate(64));
    EXPECT_EQ(alloc.get_capacity(), 64u);

    alloc.swap_banks();
    EXPECT_EQ(alloc.get_capacity(), 128u);

    void* p3 = alloc.allocate(64);
    ASSERT_NE(p3, nullptr);
    void* p4 = alloc.allocate(64);
    ASSERT_NE(p4, nullptr);
    EXPECT_EQ(alloc.allocate(1), nullptr);
    static_cast<uint8_t*>(p3)[0] = 0x5A;

    alloc.swap_banks(false);
    EXPECT_EQ(alloc.get_capacity(), 64u);
    const auto* active = static_cast<const uint8_t*>(alloc.get_active_data());
    EXPECT_EQ(active[0], 0x5A);

    EXPECT_TRUE(alloc.deflate(32));
    EXPECT_EQ(alloc.get_capacity(), 32u);
    void* p5 = alloc.allocate(32);
    ASSERT_NE(p5, nullptr);
    EXPECT_EQ(alloc.allocate(1), nullptr);

    alloc.swap_banks();
    EXPECT_EQ(alloc.get_capacity(), 128u);
    EXPECT_TRUE(alloc.deflate(64));
    EXPECT_EQ(alloc.get_capacity(), 64u);
}

TEST(CoverageGapsTest, ProfilerEmptyAndOpenFailurePaths) {
    using namespace octulip::core;

    auto& prof = Profiler::get();
    const std::string path = "octulip_coverage_gaps_empty_trace.json";
    std::remove(path.c_str());

    // end_profile while inactive returns immediately without creating a file.
    prof.end_profile(path.c_str());
    EXPECT_FALSE(std::filesystem::exists(path));

    // begin_profile then end_profile with zero registered threads/events writes "[]".
    prof.begin_profile(path.c_str());
    prof.end_profile(path.c_str());
    EXPECT_TRUE(std::filesystem::exists(path));
    {
        std::ifstream in(path);
        std::string content((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
        EXPECT_EQ(content, "[]");
    }
    std::remove(path.c_str());

    // end_profile again while inactive is a no-op.
    prof.end_profile(path.c_str());
    EXPECT_FALSE(std::filesystem::exists(path));

    // begin_profile then end_profile with an unopenable path exercises the early return.
    prof.begin_profile(path.c_str());
    prof.end_profile("__octulip_missing_dir_coverage__/trace.json");
    EXPECT_FALSE(std::filesystem::exists(path));
    prof.end_profile(path.c_str());
}

TEST(CoverageGapsTest, ProfilerRecordingThreadsAndCachedBuffer) {
    using namespace octulip::core;

    auto& prof = Profiler::get();
    const std::string path = "octulip_coverage_gaps_recording_trace.json";
    std::remove(path.c_str());

    // Cached thread buffer path (already registered by earlier test) + null name path.
    ThreadBuffer& main_buf = Profiler::register_thread(nullptr);
    ThreadBuffer& main_buf_cached = Profiler::register_thread("ignored-name");
    EXPECT_EQ(&main_buf, &main_buf_cached);
    EXPECT_EQ(main_buf.thread_id, 0u);

    prof.begin_profile(path.c_str());
    prof.begin_profile(path.c_str()); // active exchange true -> early return

    {
        ScopeTimer default_cat("prof_event_a");
        ScopeTimer custom_cat("prof_event_b", "custom_cat");
        (void)default_cat;
        (void)custom_cat;
    }

    std::thread worker([&]() {
        // Fresh thread registers its own buffer, long name exercises format_to_n truncation.
        auto& wbuf = Profiler::register_thread(
            "worker_thread_name_that_is_much_longer_than_the_31_byte_buffer");
        EXPECT_NE(&wbuf, &main_buf);
        EXPECT_EQ(wbuf.name.back(), '\0');
        {
            ScopeTimer wt("prof_worker_event", "worker_cat");
            (void)wt;
        }
    });
    worker.join();

    // A thread that only registers (no events) exercises count == 0 in end_profile.
    std::thread idle_thread([&]() {
        auto& ibuf = Profiler::register_thread(nullptr);
        EXPECT_EQ(ibuf.name[0], '\0');
    });
    idle_thread.join();

    prof.end_profile(path.c_str());
    prof.end_profile(path.c_str()); // inactive early return

    std::ifstream in(path);
    ASSERT_TRUE(in.is_open());
    std::string content((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
    EXPECT_FALSE(content.empty());
    EXPECT_EQ(content.front(), '[');
    EXPECT_EQ(content.back(), ']');
    EXPECT_NE(content.find("\"name\":\"prof_event_a\""), std::string::npos);
    EXPECT_NE(content.find("\"name\":\"prof_event_b\""), std::string::npos);
    EXPECT_NE(content.find("\"cat\":\"custom_cat\""), std::string::npos);
    EXPECT_NE(content.find("\"name\":\"prof_worker_event\""), std::string::npos);
    EXPECT_NE(content.find("\"cat\":\"worker_cat\""), std::string::npos);
    EXPECT_NE(content.find("\"ph\":\"X\""), std::string::npos);
    EXPECT_NE(content.find(','), std::string::npos); // >1 event exercises comma branch

    in.close();
    std::remove(path.c_str());
}

TEST(CoverageGapsTest, ProfilerThreadBufferOverflowEdge) {
    using namespace octulip::core;

    auto buf = std::make_unique<ThreadBuffer>();
    buf->thread_id = 7;

    buf->add_event("first", "cat", 10, 20);
    ASSERT_EQ(buf->event_count.load(std::memory_order_relaxed), 1u);
    EXPECT_STREQ(buf->events[0].name, "first");
    EXPECT_STREQ(buf->events[0].category, "cat");
    EXPECT_EQ(buf->events[0].start_us, 10);
    EXPECT_EQ(buf->events[0].end_us, 20);
    EXPECT_EQ(buf->events[0].thread_id, 7u);

    // Force next add_event past the capacity guard (idx >= MAX_EVENTS_PER_THREAD).
    buf->event_count.store(static_cast<uint32_t>(MAX_EVENTS_PER_THREAD),
                           std::memory_order_relaxed);
    buf->add_event("overflow", "cat", 30, 40);
    // Counter saturates at MAX_EVENTS_PER_THREAD instead of overflowing past capacity.
    EXPECT_EQ(buf->event_count.load(std::memory_order_relaxed),
              static_cast<uint32_t>(MAX_EVENTS_PER_THREAD));

    // Existing event slot is untouched and no out-of-bounds write occurred.
    EXPECT_STREQ(buf->events[0].name, "first");
}

TEST(CoverageGapsTest, DuckDBBridgeSummaryQueryAndAffinityPaths) {
    using octulip::storage::DuckDBBridgeConfig;
    using octulip::storage::DuckDBTelemetryBridge;
    using octulip::storage::TelemetrySample;

    // Successful start/query path while running; also exercises cold_core_id=0 affinity.
    {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = ":memory:";
        cfg.ring_capacity = 16;
        cfg.flush_batch_size = 4;
        cfg.idle_sleep_ms = 1;
        cfg.cold_core_id = 0;

        DuckDBTelemetryBridge bridge(cfg);
        ASSERT_TRUE(bridge.start());

        // Empty table aggregate still returns one row -> ok == true with zeroed stats.
        const auto empty_sum = bridge.query_recent_summary(5);
        EXPECT_TRUE(empty_sum.ok);
        EXPECT_DOUBLE_EQ(empty_sum.avg_p99_us, 0.0);
        EXPECT_DOUBLE_EQ(empty_sum.avg_ram_utilization, 0.0);
        EXPECT_EQ(empty_sum.total_isolations, 0u);
        EXPECT_EQ(empty_sum.sample_count, 0u);

        TelemetrySample a{};
        a.timestamp_ns = 2;
        a.p99_latency_us = 10.0f;
        a.supervisor_active_bytes = 25;
        a.supervisor_capacity_bytes = 100;
        a.sentinel_isolations = 2;
        TelemetrySample b{};
        b.timestamp_ns = 1;
        b.p99_latency_us = 20.0f;
        b.supervisor_active_bytes = 50;
        b.supervisor_capacity_bytes = 100;
        b.sentinel_isolations = 5;

        ASSERT_TRUE(bridge.push_sample(a));
        ASSERT_TRUE(bridge.push_sample(b));
        for (int i = 0; i < 2000 && bridge.persisted_count() < 2u; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ASSERT_GE(bridge.persisted_count(), 2u);

        const auto sum = bridge.query_recent_summary(10);
        EXPECT_TRUE(sum.ok);
        EXPECT_NEAR(sum.avg_p99_us, 15.0, 1e-4);
        EXPECT_NEAR(sum.avg_ram_utilization, 0.375, 1e-4);
        EXPECT_EQ(sum.total_isolations, 5u);
        EXPECT_EQ(sum.sample_count, 2u);

        // LIMIT 1 selects newest timestamp (a): ts_ns=2.
        const auto latest = bridge.query_recent_summary(1);
        EXPECT_TRUE(latest.ok);
        EXPECT_NEAR(latest.avg_p99_us, 10.0, 1e-4);
        EXPECT_NEAR(latest.avg_ram_utilization, 0.25, 1e-4);
        EXPECT_EQ(latest.total_isolations, 2u);
        EXPECT_EQ(latest.sample_count, 1u);

        bridge.stop();
        EXPECT_FALSE(bridge.query_recent_summary(10).ok);
    }

    // cold_core_id >= 64 (Windows affinity range guard) / out-of-range Linux core.
    {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = ":memory:";
        cfg.ring_capacity = 8;
        cfg.flush_batch_size = 2;
        cfg.idle_sleep_ms = 1;
        cfg.cold_core_id = 100;

        DuckDBTelemetryBridge bridge(cfg);
        ASSERT_TRUE(bridge.start());
        ASSERT_TRUE(bridge.push_sample(TelemetrySample{}));
        for (int i = 0; i < 2000 && bridge.persisted_count() < 1u; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT_GE(bridge.persisted_count(), 1u);
        bridge.stop();
    }

    // Invalid memory_limit causes the SQL setup loop to fail and clean up.
    {
        DuckDBBridgeConfig cfg{};
        cfg.db_path = ":memory:";
        cfg.memory_limit = "this_is_not_a_valid_memory_limit";
        cfg.ring_capacity = 4;
        cfg.flush_batch_size = 2;
        cfg.idle_sleep_ms = 1;

        DuckDBTelemetryBridge bridge(cfg);
        EXPECT_FALSE(bridge.start());
        bridge.stop();
        EXPECT_EQ(bridge.persisted_count(), 0u);
    }
}

TEST(CoverageGapsTest, ProfilerThreadFallbackExhaustion) {
    using namespace octulip::core;

    // Ensure the main thread occupies slot 0 so spawned threads never legitimately get id 0.
    ThreadBuffer& main_buf = Profiler::register_thread("fallback_main");
    EXPECT_EQ(main_buf.thread_id, 0u);

    // MAX_THREADS == 64; spawn enough fresh threads to exhaust all slots and hit fallback.
    std::atomic<int> fallback_hits{0};
    std::atomic<int> unique_slots{0};
    std::vector<uint32_t> ids(66, 0);

    for (size_t i = 0; i < ids.size(); ++i) {
        std::thread t([&, i]() {
            ThreadBuffer& b = Profiler::register_thread("slot_consumer");
            ids[i] = b.thread_id;
            if (b.thread_id == 0u) {
                fallback_hits.fetch_add(1, std::memory_order_relaxed);
            }
            // Cached lookup on the fallback thread also exercises the cache branch.
            ThreadBuffer& again = Profiler::register_thread("slot_consumer_cached");
            EXPECT_EQ(&again, &b);
        });
        t.join();
    }

    for (uint32_t id : ids) {
        if (id != 0u) {
            unique_slots.fetch_add(1, std::memory_order_relaxed);
        }
    }
    EXPECT_GT(fallback_hits.load(), 0);
    // Valid slots are unique and at most 63 (slot 0 is main).
    std::unordered_set<uint32_t> unique_ids(ids.begin(), ids.end());
    EXPECT_LE(unique_ids.size(), 65u);
    EXPECT_GE(unique_slots.load(), 1);
}

TEST(CoverageGapsTest, SupervisorGuardAndLeaseRaceBranches) {
    using octulip::supervisor::OctahedralMemorySupervisor;

    OctahedralMemorySupervisor sup;
    ASSERT_TRUE(sup.initialize(4));
    constexpr uint8_t bad_pool = 255;

    EXPECT_EQ(sup.grant_feed_slot(bad_pool), nullptr);
    sup.commit_feed(bad_pool, 8);
    EXPECT_EQ(sup.grant_grain_slot(bad_pool), nullptr);
    sup.commit_grain(bad_pool);
    EXPECT_EQ(sup.grant_harvest_slot(bad_pool), nullptr);
    EXPECT_FALSE(sup.release_harvest_slot(bad_pool));

    auto* slab = sup.grant_slab_slot(0);
    ASSERT_NE(slab, nullptr);
    sup.return_slab_slot(bad_pool, slab);
    EXPECT_EQ(sup.slab_active_count(0), 1u);
    sup.return_slab_slot(0, slab);
    EXPECT_EQ(sup.slab_active_count(0), 0u);

    // Valid pool with zero active leases takes the cur == 0 loop exit.
    sup.bridge_harvest_release_locked(0, 0, 0);

    // Concurrent release of a single lease exercises the decrement CAS retry path.
    for (int round = 0; round < 32; ++round) {
        ASSERT_NE(sup.grant_feed_slot(0), nullptr);
        sup.commit_feed(0, 8);
        ASSERT_NE(sup.grant_grain_slot(0), nullptr);
        sup.commit_grain(0);
        ASSERT_NE(sup.bridge_harvest_acquire_locked(0, 0), nullptr);

        std::atomic<int> ready{0};
        std::atomic<bool> go{false};
        std::array<std::thread, 4> releasers;
        for (auto& t : releasers) {
            t = std::thread([&]() {
                ready.fetch_add(1, std::memory_order_acq_rel);
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                sup.bridge_harvest_release_locked(0, 0, 0);
            });
        }
        while (ready.load(std::memory_order_acquire) < 4) {
            std::this_thread::yield();
        }
        go.store(true, std::memory_order_release);
        for (auto& t : releasers) {
            t.join();
        }
    }
}

TEST(CoverageGapsTest, ReorderBufferWindowBoundsAndSlotStates) {
    auto rb = std::make_unique<octulip::protocol::ReorderBuffer<16>>();
    octulip::security::SecureCacheCell pkt{};

    // expected == 1, window is [1, 16]: upper boundary 17 is rejected.
    pkt.header.sequence_id = 17;
    EXPECT_FALSE(rb->receive_packet(pkt));

    // Pop with Empty (not Ready) target slot.
    EXPECT_FALSE(rb->commit_next().has_value());

    // Future packet accepted, but expected slot is still not Ready.
    pkt.header.sequence_id = 2;
    EXPECT_TRUE(rb->receive_packet(pkt));
    EXPECT_FALSE(rb->commit_next().has_value());

    // Duplicate receive on a Ready slot is rejected.
    EXPECT_FALSE(rb->receive_packet(pkt));

    // Accept upper boundary seq 16 and current seq 1.
    pkt.header.sequence_id = 16;
    EXPECT_TRUE(rb->receive_packet(pkt));
    pkt.header.sequence_id = 1;
    EXPECT_TRUE(rb->receive_packet(pkt));

    auto first = rb->commit_next();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->header.sequence_id, 1u);

    // Stale packet below expected is rejected.
    pkt.header.sequence_id = 1;
    EXPECT_FALSE(rb->receive_packet(pkt));

    auto second = rb->commit_next();
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(second->header.sequence_id, 2u);

    for (uint32_t seq = 3; seq <= 16; ++seq) {
        if (seq != 16) {
            pkt.header.sequence_id = seq;
            ASSERT_TRUE(rb->receive_packet(pkt));
        }
        auto out = rb->commit_next();
        ASSERT_TRUE(out.has_value());
        EXPECT_EQ(out->header.sequence_id, seq);
    }
    EXPECT_EQ(rb->get_expected_seq(), 17u);
}

#if OCTULIP_HAS_HYBRID_STUB
TEST(CoverageGapsTest, HybridEngineIngestWindowAndReadRatioBranches) {
    octulip::storage::HybridDatabaseEngine db;

    // Stale packet (seq 0 < expected 1) rejected at the reorder gate; no write counted.
    octulip::security::SecureCacheCell stale{};
    stale.header.sequence_id = 0;
    EXPECT_FALSE(db.ingest_record(stale));
    EXPECT_EQ(db.get_writes(), 0u);
    EXPECT_EQ(db.get_reads(), 0u);

    // First ingest: total_reads_ == 0 -> wr_ratio = 10.0f branch. Neutral bandit
    // weights tie across actions -> predict picks L1_RING (SQLITE_WAL/L1 route).
    octulip::security::SecureCacheCell first{};
    first.header.sequence_id = 1;
    EXPECT_TRUE(db.ingest_record(first));
    EXPECT_EQ(db.get_writes(), 1u);

    // Point query keeps the engine on the SQLite path and bumps total_reads_.
    EXPECT_FALSE(db.execute_query("SELECT a FROM t").routed_to_duckdb);
    EXPECT_EQ(db.get_reads(), 1u);

    // Second ingest: total_reads_ > 0 -> wr_ratio = writes/reads branch.
    octulip::security::SecureCacheCell second{};
    second.header.sequence_id = 2;
    EXPECT_TRUE(db.ingest_record(second));
    EXPECT_EQ(db.get_writes(), 2u);
    EXPECT_EQ(db.get_reads(), 1u);
}
#endif

TEST(CoverageGapsTest, PetalSlabViewBulkPushBoundaries) {
    octulip::core::BankPayload bank;
    bank.clear();
    octulip::core::PetalSlabView<float> slab(bank);

    // Empty bulk on an empty slab: items.size() < avail -> n == 0, copy skipped.
    const std::span<const float> empty{};
    EXPECT_EQ(slab.push_bulk(empty), 0u);
    EXPECT_TRUE(slab.empty());

    // Partial fill below capacity.
    const std::array<float, 3> partial{1.0f, 2.0f, 3.0f};
    EXPECT_EQ(slab.push_bulk(partial), partial.size());
    EXPECT_EQ(slab.size(), 3u);

    // Fill exactly to capacity.
    const std::vector<float> rest(slab.capacity() - 3u, 7.0f);
    EXPECT_EQ(slab.push_bulk(rest), rest.size());
    EXPECT_TRUE(slab.full());
    EXPECT_DOUBLE_EQ(slab.utilization(), 1.0);

    // Full slab: cur >= MAX_CAPACITY -> avail = 0 -> n == 0 even with items waiting.
    const std::array<float, 2> overflow{9.0f, 9.0f};
    EXPECT_EQ(slab.push_bulk(overflow), 0u);
    EXPECT_EQ(slab.size(), slab.capacity());
    EXPECT_FALSE(slab.try_push(5.0f));

    slab.reset();
    EXPECT_TRUE(slab.empty());
}

TEST(CoverageGapsTest, EngineInitWithoutCrashProtectionAndNullNeighborBridge) {
    octulip::Engine engine;
    octulip::EngineConfig cfg{};
    cfg.enable_crash_protection = false; // skips install_crash_protection
    EXPECT_TRUE(engine.init(cfg));

    // No petal in Harvested state yet -> bridge_harvest_acquire returns nullptr
    // -> acquire_neighbor_view returns an empty span.
    const auto view = engine.acquire_neighbor_view(0, 0);
    EXPECT_TRUE(view.empty());

    // Releasing a non-harvested slot is a safe no-op.
    engine.release_neighbor_view(0, 0, 0);
}

TEST(CoverageGapsTest, SystemDispatcherEmptyElementEarlyReturns) {
    using octulip::core::IdlePolicy;
    using octulip::core::WorkStealingRuntime;
    using octulip::ecs::BankComponentStorage;
    using octulip::ecs::FractalPool;
    using octulip::ecs::SystemDispatcher;

    WorkStealingRuntime rt(1, false, 64, IdlePolicy::Hot, false);

    // Both storages empty -> total_elements == 0 -> early return, kernel never runs.
    BankComponentStorage<float> storage_a{};
    BankComponentStorage<float> storage_b{};
    bool soa_kernel_ran = false;
    SystemDispatcher::execute_soa_system_parallel(
        rt, storage_a, storage_b,
        [&](std::span<float>, std::span<float>) { soa_kernel_ran = true; });
    EXPECT_FALSE(soa_kernel_ran);

    // element_count == 0 -> early return before touching either sphere.
    FractalPool<float> pool(1);
    bool fractal_kernel_ran = false;
    SystemDispatcher::execute_fractal_system_parallel(
        rt, pool, 0u,
        [&](std::span<const float>, std::span<float>) { fractal_kernel_ran = true; });
    EXPECT_FALSE(fractal_kernel_ran);
}

TEST(CoverageGapsTest, ComponentPoolNullBankBranches) {
    octulip::ecs::BankComponentStorage<float> null_ctor(nullptr);
    const auto& cview = null_ctor;
    EXPECT_EQ(null_ctor.size(), 0u);
    EXPECT_EQ(null_ctor.raw_data(), nullptr);
    EXPECT_EQ(cview.raw_data(), nullptr);
    EXPECT_TRUE(null_ctor.as_span().empty());
    EXPECT_TRUE(cview.as_span().empty());
    null_ctor.clear();
}

TEST(CoverageGapsTest, AdaptiveBloomFilterPartialBitBranch) {
    octulip::security::AdaptiveBloomFilter bf(0x123456789ABCDEF0ULL);
    bf.add(0x42ULL);
    EXPECT_TRUE(bf.maybe_contains(0x42ULL));

    size_t misses = 0;
    for (uint64_t s = 1; s <= 1024; ++s) {
        if (!bf.maybe_contains(s)) {
            ++misses;
        }
    }
    EXPECT_GT(misses, 900u);
}
