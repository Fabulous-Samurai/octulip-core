// ============================================================================
// tests/test_rtsan_hotpaths.cpp
// Standalone Clang 20+ RealtimeSanitizer (RTSan) verification harness.
// Verifies that Octulip's 7 core hot paths perform ZERO heap allocations,
// ZERO mutex/lock calls, and ZERO blocking syscalls inside
// [[clang::nonblocking]] scopes.
//
// Pass `--trigger-intentional-violation` to prove RTSan is actively trapping.
// ============================================================================

#include "include/config.hpp"
#include "include/flight_telemetry/octulip/ext/flight_recorder.hpp"
#include "include/petal_slab_view.hpp"
#include "include/telemetry/seqlock.hpp"
#include "include/telemetry/single_hop_ring.hpp"
#include "protocol/reorder_buffer.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "supervisor/spsc_tulip_supervisor.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

struct Payload56 {
  std::uint64_t seq{0};
  std::uint64_t a{0};
  std::uint64_t b{0};
  std::uint64_t c{0};
  std::uint64_t d{0};
  std::uint64_t e{0};
  std::uint64_t f{0};
};
static_assert(sizeof(Payload56) == 56);

struct Payload64 {
  std::uint64_t id{0};
  std::uint64_t words[7]{};
};
static_assert(sizeof(Payload64) == 64);

constexpr int kIterations = 256;

[[nodiscard]] bool rt_step_spsc_tulip(
    octulip::supervisor::SpscTulipSupervisor& sup,
    std::uint8_t pool_id,
    std::uint32_t iter) noexcept OCTULIP_NONBLOCKING {
  auto* feed = sup.grant_feed_slot(pool_id);
  if (!feed) return false;
  feed->data[0] = static_cast<std::uint8_t>(iter & 0xFFu);
  if (!sup.commit_feed(pool_id, feed, 64u)) return false;

  auto* grain = sup.grant_grain_slot(pool_id);
  if (!grain) return false;
  if (grain->data[0] != static_cast<std::uint8_t>(iter & 0xFFu)) return false;
  if (!sup.commit_grain(pool_id, grain)) return false;

  auto* harvest = sup.grant_harvest_slot(pool_id);
  if (!harvest) return false;
  return sup.release_harvest_slot(pool_id, harvest);
}

[[nodiscard]] bool rt_step_octahedral_supervisor(
    octulip::supervisor::OctahedralMemorySupervisor& sup,
    std::uint8_t pool_id,
    std::uint32_t iter) noexcept OCTULIP_NONBLOCKING {
  auto* feed = sup.grant_feed_slot(pool_id);
  if (!feed) return false;
  feed->data[0] = static_cast<std::uint8_t>((iter + 1u) & 0xFFu);
  if (!sup.commit_feed(pool_id, feed, 64u)) return false;

  auto* grain = sup.grant_grain_slot(pool_id);
  if (!grain) return false;
  if (grain->data[0] != static_cast<std::uint8_t>((iter + 1u) & 0xFFu)) return false;
  if (!sup.commit_grain(pool_id, grain)) return false;

  auto* harvest = sup.grant_harvest_slot(pool_id);
  if (!harvest) return false;
  return sup.release_harvest_slot(pool_id, harvest);
}

[[nodiscard]] bool rt_step_single_hop_ring(
    octulip::telemetry::SingleHopRing<Payload56>& ring,
    std::uint64_t iter) noexcept OCTULIP_NONBLOCKING {
  Payload56 in{};
  in.seq = iter;
  in.a = iter ^ 0xA5A5A5A5ULL;
  if (!ring.push(in)) return false;

  Payload56 out{};
  if (!ring.pop(out)) return false;
  return out.seq == iter && out.a == in.a;
}

[[nodiscard]] bool rt_step_seqlock(
    octulip::telemetry::Seqlock<Payload56>& lock,
    std::uint64_t iter) noexcept OCTULIP_NONBLOCKING {
  Payload56 in{};
  in.seq = iter;
  in.b = iter * 3ULL + 7ULL;
  lock.publish(in);

  Payload56 try_out{};
  if (!lock.try_read(try_out)) return false;
  const Payload56 read_out = lock.read();
  return try_out.seq == iter && read_out.b == in.b;
}

[[nodiscard]] bool rt_step_reorder_buffer(
    octulip::protocol::ReorderBuffer<64>& rb,
    std::uint32_t seq) noexcept OCTULIP_NONBLOCKING {
  octulip::security::SecureCacheCell cell{};
  cell.header.sequence_id = seq;
  if (!rb.receive_packet(cell)) return false;
  const auto out = rb.commit_next();
  return out.has_value() && out->header.sequence_id == seq;
}

[[nodiscard]] bool rt_step_flight_recorder(
    octulip::ext::flight::FixedSpscRing<octulip::ext::flight::TelemetrySample, 64>& ring,
    octulip::ext::flight::FlightRecorder<64, 4096, 4>& recorder,
    std::uint64_t iter) noexcept OCTULIP_NONBLOCKING {
  octulip::ext::flight::TelemetrySample sample{};
  sample.rdtscp = iter * 1000ULL;
  sample.sequence_id = iter;
  sample.mission_id = 1u;

  if (!ring.try_push(sample)) return false;
  octulip::ext::flight::TelemetrySample popped{};
  if (!ring.try_pop(popped)) return false;
  if (popped.sequence_id != sample.sequence_id) return false;

  // Record directly into blackbox + SPSC ring (no cold drain in RT loop)
  (void)recorder.record(sample);
  return true;
}

[[nodiscard]] bool rt_step_petal_slab_view(
    octulip::core::BankPayload& bank,
    std::uint64_t iter) noexcept OCTULIP_NONBLOCKING {
  octulip::core::PetalSlabView<Payload64> view(bank);
  view.reset();
  Payload64 item{};
  item.id = iter;
  item.words[0] = iter ^ 0x5A5A5A5AULL;
  if (!view.try_push(item)) return false;
  const auto sp = view.span();
  return sp.size() == 1u && sp[0].id == iter && sp[0].words[0] == item.words[0];
}

void rt_intentional_violation() noexcept OCTULIP_NONBLOCKING {
  void* volatile p = std::malloc(64);
  if (p) {
    static_cast<std::uint8_t*>(p)[0] = 42u;
    std::free(p);
  }
}

} // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--trigger-intentional-violation") == 0) {
      rt_intentional_violation();
      return 0;
    }
  }

  // All heap / arena setup happens strictly OUTSIDE [[clang::nonblocking]].
  octulip::supervisor::SpscTulipSupervisor spsc_sup;
  if (!spsc_sup.initialize()) {
    std::fprintf(stderr, "FAIL: SpscTulipSupervisor::initialize\n");
    return 1;
  }

  octulip::supervisor::OctahedralMemorySupervisor octa_sup;
  if (!octa_sup.initialize(3)) {
    std::fprintf(stderr, "FAIL: OctahedralMemorySupervisor::initialize\n");
    return 1;
  }

  octulip::telemetry::SingleHopRing<Payload56> single_hop(64);
  octulip::telemetry::Seqlock<Payload56> seqlock;
  octulip::protocol::ReorderBuffer<64> reorder;
  octulip::ext::flight::FixedSpscRing<octulip::ext::flight::TelemetrySample, 64> fixed_ring;
  octulip::ext::flight::FlightRecorder<64, 4096, 4> recorder;
  octulip::core::BankPayload slab_bank{};
  slab_bank.clear();

  for (int i = 1; i <= kIterations; ++i) {
    const auto u = static_cast<std::uint32_t>(i);
    if (!rt_step_spsc_tulip(spsc_sup, 0, u)) {
      std::fprintf(stderr, "FAIL: rt_step_spsc_tulip at %d\n", i);
      return 2;
    }
    if (!rt_step_octahedral_supervisor(octa_sup, 0, u)) {
      std::fprintf(stderr, "FAIL: rt_step_octahedral_supervisor at %d\n", i);
      return 3;
    }
    if (!rt_step_single_hop_ring(single_hop, u)) {
      std::fprintf(stderr, "FAIL: rt_step_single_hop_ring at %d\n", i);
      return 4;
    }
    if (!rt_step_seqlock(seqlock, u)) {
      std::fprintf(stderr, "FAIL: rt_step_seqlock at %d\n", i);
      return 5;
    }
    if (!rt_step_reorder_buffer(reorder, u)) {
      std::fprintf(stderr, "FAIL: rt_step_reorder_buffer at %d\n", i);
      return 6;
    }
    if (!rt_step_flight_recorder(fixed_ring, recorder, u)) {
      std::fprintf(stderr, "FAIL: rt_step_flight_recorder at %d\n", i);
      return 7;
    }
    if (!rt_step_petal_slab_view(slab_bank, u)) {
      std::fprintf(stderr, "FAIL: rt_step_petal_slab_view at %d\n", i);
      return 8;
    }
  }

  std::printf("RTSAN_HOTPATHS_PASS iterations=%d paths=7\n", kIterations);
  return 0;
}
