#include "include/petal_slab_view.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "supervisor/epoch_guard.hpp"
#include <cstdio>
#include <cstdlib>
#include <new>
#include <vector>

struct alignas(64) TelemetryEvent64 {
    uint64_t ts;
    uint32_t entity_id;
    uint32_t code;
    double   values[6];
};
static_assert(sizeof(TelemetryEvent64) == 64);

struct DspFrame256 {
    float samples[64];
};
static_assert(sizeof(DspFrame256) == 256);

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL: %s (line %d)\n", #cond, __LINE__); return 1; } } while (0)

#if defined(_WIN32)
    #define OCTULIP_ALIGNED_ALLOC(align, size) _aligned_malloc((size), (align))
    #define OCTULIP_ALIGNED_FREE(ptr)          _aligned_free(ptr)
#else
    static inline void* octulip_posix_aligned_alloc(size_t align, size_t size) noexcept {
        void* p = nullptr;
        return (posix_memalign(&p, align, size) == 0) ? p : nullptr;
    }
    #define OCTULIP_ALIGNED_ALLOC(align, size) octulip_posix_aligned_alloc((align), (size))
    #define OCTULIP_ALIGNED_FREE(ptr)          std::free(ptr)
#endif

int main() {
    using namespace octulip::core;
    using namespace octulip::supervisor;

    // 1. Tekil 64-byte hizali BankPayload uzerinde PetalSlabView<T> doluluk testi
    void* bank_mem = OCTULIP_ALIGNED_ALLOC(CACHE_LINE_SIZE, sizeof(BankPayload));
    CHECK(bank_mem != nullptr);
    auto* raw = new (bank_mem) BankPayload();
    raw->clear();

    PetalSlabView<TelemetryEvent64> slab64(*raw);
    static_assert(PetalSlabView<TelemetryEvent64>::capacity() == 255);
    static_assert(PetalSlabView<DspFrame256>::capacity() == 63);

    for (uint32_t i = 0; i < 300; ++i) {
        TelemetryEvent64 ev{i * 10ULL, i, 1u, {1.0, 2.0, 3.0, 4.0, 5.0, 6.0}};
        CHECK(slab64.try_push(ev) == (i < 255));
    }
    CHECK(slab64.full());
    CHECK(slab64.size() == 255);
    CHECK(slab64.utilization() > 0.996);

    // 2. 64-byte hizali sifir-OS-heap arena + OctahedralMemorySupervisor uzerinden uctan uca test
    constexpr size_t kSlabsPerPool = 4;
    const size_t arena_bytes = POOL_COUNT * (PETALS_PER_POOL + kSlabsPerPool) * sizeof(BankPayload);
    void* arena_mem = OCTULIP_ALIGNED_ALLOC(CACHE_LINE_SIZE, arena_bytes);
    void* sup_mem   = OCTULIP_ALIGNED_ALLOC(CACHE_LINE_SIZE, sizeof(OctahedralMemorySupervisor));
    CHECK(arena_mem != nullptr && sup_mem != nullptr);

    auto* sup = new (sup_mem) OctahedralMemorySupervisor();
    CHECK(sup->initialize_in_arena(arena_mem, arena_bytes, kSlabsPerPool));
    CHECK(sup->is_arena_backed());

    std::vector<DspFrame256> frames(63);
    for (size_t i = 0; i < frames.size(); ++i) {
        frames[i].samples[0] = static_cast<float>(i + 1);
    }

    // Feed -> Slab bulk pack -> Commit
    auto* feed_bank = EpochGuard::acquire_feed_lossless(*sup, 0);
    PetalSlabView<DspFrame256> feed_slab(*feed_bank);
    feed_slab.reset();
    CHECK(feed_slab.push_bulk(frames) == 63);
    sup->commit_feed(0, feed_bank->header.payload_bytes);

    // Grain -> Commit
    (void)EpochGuard::acquire_grain_lossless(*sup, 0);
    sup->commit_grain(0);

    // Harvest -> Slab span read -> Release
    auto* harv_bank = EpochGuard::acquire_harvest_lossless(*sup, 0);
    PetalSlabView<DspFrame256> harv_slab(*harv_bank);
    CHECK(harv_slab.size() == 63);

    float checksum = 0.0f;
    for (const auto& f : harv_slab.span()) checksum += f.samples[0];
    EpochGuard::release_harvest_lossless(*sup, 0);

    CHECK(checksum == 2016.0f);

    std::printf("[PASS] PetalSlabView<T>: cap64=%zu (%.2f%% util), cap256=%zu, checksum=%.1f\n",
                slab64.capacity(), slab64.utilization() * 100.0,
                PetalSlabView<DspFrame256>::capacity(), checksum);

    sup->~OctahedralMemorySupervisor();
    OCTULIP_ALIGNED_FREE(sup_mem);
    OCTULIP_ALIGNED_FREE(arena_mem);
    OCTULIP_ALIGNED_FREE(bank_mem);
    return 0;
}