#define OCTULIP_BUILD_SHARED 1

#include "octulip_c_api.h"

// Mevcut sistemlerin
#include "../storage/record_sink.hpp"
#include "../protocol/reorder_buffer.hpp"
#include "../security/secure_cache_cell.hpp"
#include "../security/hardened_codec.hpp"
#if defined(OCTULIP_ENABLE_LICENSING) && OCTULIP_ENABLE_LICENSING && __has_include("../security/license_manager.hpp")
#define OCTULIP_HAS_LICENSE_MANAGER 1
#include "../security/license_manager.hpp"
#else
#define OCTULIP_HAS_LICENSE_MANAGER 0
#endif

// V0.4.0 & V0.7.0 Çekirdek sistemlerin
#include "../core/work_stealing_runtime.h"
#include "../core/topology.h" // v1.8.0: CPU topoloji taramasi (AUTO politika)
#include "../include/octulip.hpp"
#include "../runtime/core_runtime_engine.hpp"

// V1.1.0 Aşama 3: SIMD Math
#include "../simd/math_kernel.hpp"

// V1.1.0 Aşama 6 & 7: ECS
#include "../ecs/registry.hpp"
#include "../ecs/system_dispatcher.hpp"
#include "../ecs/component_pool.hpp"

// V1.4.0: Karargah Birleşimi
#include "../security/adaptive_bloom_filter.hpp"
#if defined(OCTULIP_ENABLE_EXPERIMENTAL) && OCTULIP_ENABLE_EXPERIMENTAL && \
    __has_include("../gpu/dispatch_kernel.hpp")
#define OCTULIP_HAS_GPU_DISPATCH 1
#include "../gpu/dispatch_kernel.hpp"
#else
#define OCTULIP_HAS_GPU_DISPATCH 0
#endif

#include <cstring>
#include <memory>
#include <atomic>
#include <algorithm>
#include <bit>
#include <expected>
#include <new>
#include <string>
#include <utility>
#include <vector>

// --- HATA YÖNETİMİ SİSTEMİ (std::expected) ---

enum class OctulipStatus : uint8_t {
    Ok = 0,
    AllocationFailed = 1,
    InvalidArgument = 2,
    PumpInitFailed = 3
};

#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
template <typename T, typename... Args>
[[nodiscard]] std::expected<T*, OctulipStatus> create_object(Args&&... args) noexcept {
    try {
        auto* ptr = new (std::nothrow) T(std::forward<Args>(args)...);
        if (!ptr) [[unlikely]] {
            return std::unexpected(OctulipStatus::AllocationFailed);
        }
        return ptr;
    } catch (...) {
        return std::unexpected(OctulipStatus::AllocationFailed);
    }
}
#else
template <typename T>
struct CreateResult {
    T ptr{nullptr};
    OctulipStatus err{OctulipStatus::Ok};
    [[nodiscard]] explicit operator bool() const noexcept { return err == OctulipStatus::Ok; }
    [[nodiscard]] bool has_value() const noexcept { return err == OctulipStatus::Ok; }
    [[nodiscard]] T value() const noexcept { return ptr; }
    [[nodiscard]] T operator*() const noexcept { return ptr; }
    [[nodiscard]] OctulipStatus error() const noexcept { return err; }
};
template <typename T, typename... Args>
[[nodiscard]] CreateResult<T*> create_object(Args&&... args) noexcept {
    try {
        T* ptr = new (std::nothrow) T(std::forward<Args>(args)...);
        if (!ptr) [[unlikely]] {
            return {nullptr, OctulipStatus::AllocationFailed};
        }
        return {ptr, OctulipStatus::Ok};
    } catch (...) {
        return {nullptr, OctulipStatus::AllocationFailed};
    }
}
#endif

inline void secure_memzero(void* ptr, size_t count) noexcept {
    auto* p = static_cast<volatile uint8_t*>(ptr);
    while (count--) {
        *p++ = 0;
    }
}

#if OCTULIP_HAS_LICENSE_MANAGER
static std::atomic<bool> g_license_validated{false};
#else
static std::atomic<bool> g_license_validated{true};
#endif

// v1.9.1: doğrulanmış lisans katmanı (itch katmanlarıyla birebir)
// OctulipLicenseTier enum değerlerini tutar: 0=None 1=Indie 2=Jam 3=Team
#if OCTULIP_HAS_LICENSE_MANAGER
static std::atomic<int32_t> g_license_tier{0};
#else
static std::atomic<int32_t> g_license_tier{1};
#endif

struct OctulipRuntimeContext {
    std::unique_ptr<octulip::storage::ISqlSink> sql_sink{
        std::make_unique<octulip::storage::DefaultSqlDispatchSink>()};
    octulip::protocol::ReorderBuffer<64> ring_buffer{};
    std::atomic<uint64_t> processed_count{0};
};

extern "C" {

// --- V1.0.0 / v1.9.1: LISANS DOĞRULAMA (katman-farkında) ---
// v1.9.1 GÜVENLİK DÜZELTMESİ: eski şema "check % 100 == 42" idi — her 100
// rastgele key adayından ~1'i geçerli sayılırdı. Yeni şema: sabit checksum
// eşitliği (2^32'de 1) + katman prefix'i checksum'a bağlı (IND key'i JAM
// olarak kullanılamaz).
OCTULIP_API bool octulip_verify_license(const char* license_key) {
#if OCTULIP_HAS_LICENSE_MANAGER
    if (!license_key) return false;
    if (const auto info = octulip::security::LicenseManager::verify_full(license_key); info.valid) {
        g_license_validated.store(true, std::memory_order_relaxed);
        g_license_tier.store(static_cast<int32_t>(std::to_underlying(info.tier)), std::memory_order_relaxed);
        return true;
    }
    return false;
#else
    (void)license_key;
    g_license_validated.store(true, std::memory_order_relaxed);
    g_license_tier.store(1, std::memory_order_relaxed);
    return true;
#endif
}

// --- v1.9.1: LISANS KATMANI SORGUSU ---
// octulip_verify_license başarılı olduktan sonra anlamlıdır.
// Dönüş: 0=None 1=Indie 2=Jam 3=Team (OctulipLicenseTier)
OCTULIP_API int32_t octulip_get_license_tier(void) {
    return g_license_tier.load(std::memory_order_relaxed);
}

// --- MEVCUT SİSTEM IMPLEMENTASYONU ---

OCTULIP_API OctulipHandle octulip_create(void) {
    if (!g_license_validated.load(std::memory_order_relaxed)) {
        return nullptr;
    }

    auto ctx_res = create_object<OctulipRuntimeContext>();
    if (!ctx_res.has_value()) [[unlikely]] return nullptr;

    return static_cast<OctulipHandle>(ctx_res.value());
}

OCTULIP_API void octulip_destroy(OctulipHandle handle) {
    if (!handle) [[unlikely]] return;
    auto* ctx = static_cast<OctulipRuntimeContext*>(handle);
    delete ctx;
}

OCTULIP_API bool octulip_push_packet(OctulipHandle handle, const OctulipPacket* packet) {
    if (!handle || !packet) [[unlikely]] return false;
    auto* ctx = static_cast<OctulipRuntimeContext*>(handle);

    octulip::security::SecureCacheCell cell{};
    std::memcpy(cell.payload.raw.data(), packet, octulip::security::SecureCacheCell::PAYLOAD_SIZE);
    cell.header.sequence_id = packet->id;
    cell.header.pool_meta = static_cast<uint16_t>(packet->channel & 0xFFFFu);
    cell.header.flags = static_cast<uint16_t>((packet->channel >> 16) & 0xFFFFu);
    cell.header.auth_tag[0] = packet->flags;
    std::memcpy(cell.header.auth_tag.data() + 1, packet->reserved, sizeof(packet->reserved));

    bool accepted = ctx->ring_buffer.receive_packet(cell);
    if (accepted) [[likely]] {
        ctx->processed_count.fetch_add(1, std::memory_order_relaxed);
    }
    return accepted;
}

OCTULIP_API bool octulip_pop_packet(OctulipHandle handle, OctulipPacket* out_packet) {
    if (!handle || !out_packet) [[unlikely]] return false;
    auto* ctx = static_cast<OctulipRuntimeContext*>(handle);

    auto committed = ctx->ring_buffer.commit_next();
    if (!committed.has_value()) [[unlikely]] {
        return false;
    }

    *out_packet = OctulipPacket{};
    std::memcpy(out_packet, committed->payload.raw.data(), octulip::security::SecureCacheCell::PAYLOAD_SIZE);
    out_packet->id = committed->header.sequence_id;
    out_packet->channel = static_cast<uint32_t>(committed->header.pool_meta) |
                          (static_cast<uint32_t>(committed->header.flags) << 16);
    out_packet->flags = committed->header.auth_tag[0];
    std::memcpy(out_packet->reserved, committed->header.auth_tag.data() + 1, sizeof(out_packet->reserved));

    secure_memzero(&committed.value(), sizeof(committed.value()));
    return true;
}

OCTULIP_API int32_t octulip_execute_sql(OctulipHandle handle, const char* sql, int32_t* out_duckdb_routed) {
    if (!handle || !sql) [[unlikely]] return -1;
    try {
        auto* ctx = static_cast<OctulipRuntimeContext*>(handle);
        if (!ctx->sql_sink) [[unlikely]] return -1;

        const auto res = ctx->sql_sink->execute_query(sql);
        if (out_duckdb_routed) {
            *out_duckdb_routed = res.routed_to_duckdb ? 1 : 0;
        }
        return static_cast<int32_t>(res.rows_affected);
    } catch (...) {
        return -1;
    }
}

OCTULIP_API uint64_t octulip_get_processed_count(OctulipHandle handle) {
    if (!handle) [[unlikely]] return 0;
    const auto* ctx = static_cast<const OctulipRuntimeContext*>(handle);
    return ctx->processed_count.load(std::memory_order_relaxed);
}

// --- V0.4.0 / V1.8.0: WORK-STEALING RUNTIME (topoloji-farkindali) ---

OCTULIP_API OctulipRuntimeHandle octulip_runtime_create_ex(const OctulipRuntimeConfig* cfg) {
    if (!cfg) [[unlikely]] return nullptr;
    if (!g_license_validated.load(std::memory_order_relaxed)) return nullptr;
    if (cfg->num_workers == 0 || cfg->num_workers > 64) [[unlikely]] return nullptr;

    octulip::core::IdlePolicy pol = octulip::core::IdlePolicy::Adaptive;
    if (cfg->idle_policy == 0)      pol = octulip::core::IdlePolicy::Hot;
    else if (cfg->idle_policy == 2) pol = octulip::core::IdlePolicy::Eco;

    const size_t inbox = (cfg->inbox_capacity != 0) ? cfg->inbox_capacity
    : octulip::core::WorkStealingRuntime::kDefaultInboxCapacity;
    if (!std::has_single_bit(inbox)) [[unlikely]] return nullptr;

    octulip::core::WorkStealingRuntime* rt = nullptr;
    try {
        auto rt_res = create_object<octulip::core::WorkStealingRuntime>(
            cfg->num_workers,
            cfg->pin_cores != 0,
            inbox,
            pol,
            cfg->boost_priority != 0);
        if (!rt_res.has_value()) [[unlikely]] return nullptr;

        rt = rt_res.value();

        switch (cfg->cpu_policy) {
            case OCTULIP_CPU_CUSTOM:
                if (cfg->core_map) {
                    rt->set_core_map(cfg->core_map, cfg->num_workers);
                }
                break;

            case OCTULIP_CPU_AUTO: {
                // E-core once, SMT kardesler atlanmis fiziksel temsilciler.
                // 255U olculen harita: E-core'lar = mantiksal 2-9; P-core ciftleri
                // {0,1} ve {10,11}; LP-E = {12,13}.
                // FIX: yalnizca istenen worker sayisi kadar giris set edilir
                // (eski kod tum topolojiyi veriyordu; get_core_map "12 worker"
                // diye yanlis raporlardi).
                if (const auto topo = octulip::core::detect_cpu_topology();
                    topo.worker_order.size() >= cfg->num_workers) {
                    rt->set_core_map(topo.worker_order.data(), cfg->num_workers);
                }
                // Yetersizse: sessizce sequential fallback (map bos -> worker k -> core k)
                break;
            }

            case OCTULIP_CPU_SEQUENTIAL:
            default:
                break; // map bos -> eski davranis
        }

        return static_cast<OctulipRuntimeHandle>(rt);
    } catch (...) {
        delete rt;
        return nullptr;
    }
}

OCTULIP_API uint32_t octulip_runtime_get_core_map(OctulipRuntimeHandle rt,
                                                  uint32_t* out, uint32_t max_entries) {
    if (!rt || !out || max_entries == 0) [[unlikely]] return 0;
    const auto* runtime = static_cast<const octulip::core::WorkStealingRuntime*>(rt);
    const auto& map = runtime->core_map();

    uint32_t n = 0;
    for (const uint32_t v : map) {
        if (n >= max_entries) break;
        out[n++] = v;
    }
    return n;
}

// Geriye uyumlu kisa form: SEQUENTIAL + boost acik
OCTULIP_API OctulipRuntimeHandle octulip_runtime_create(uint32_t num_workers, bool enable_core_pinning) {
    if (!g_license_validated.load(std::memory_order_relaxed)) return nullptr;

    OctulipRuntimeConfig cfg{};
    cfg.num_workers     = num_workers;
    cfg.cpu_policy      = OCTULIP_CPU_SEQUENTIAL;
    cfg.core_map        = nullptr;
    cfg.pin_cores       = enable_core_pinning ? 1 : 0;
    cfg.boost_priority  = 1;
    cfg.idle_policy     = 1; // Adaptive
    cfg.inbox_capacity  = 0;

    return octulip_runtime_create_ex(&cfg);
}

OCTULIP_API void octulip_runtime_destroy(OctulipRuntimeHandle rt) {
    if (!rt) [[unlikely]] return;
    auto* runtime = static_cast<octulip::core::WorkStealingRuntime*>(rt);
    delete runtime;
}

OCTULIP_API void octulip_runtime_start(OctulipRuntimeHandle rt) {
    if (!rt) [[unlikely]] return;
    try {
        auto* runtime = static_cast<octulip::core::WorkStealingRuntime*>(rt);
        runtime->start();
    } catch (...) {
        return;
    }
}

OCTULIP_API void octulip_runtime_stop(OctulipRuntimeHandle rt) {
    if (!rt) [[unlikely]] return;
    auto* runtime = static_cast<octulip::core::WorkStealingRuntime*>(rt);
    runtime->stop();
}

// --- v1.9.0: WAIT IDLE (stop-before-drop sozlesmesinin C-API ayagi) ---
OCTULIP_API int32_t octulip_runtime_wait_idle(OctulipRuntimeHandle rt, uint64_t timeout_ns) {
    if (!rt) [[unlikely]] return -1;
    const auto* runtime = static_cast<const octulip::core::WorkStealingRuntime*>(rt);
    return runtime->wait_idle(timeout_ns) ? 1 : 0;
}

OCTULIP_API void octulip_runtime_submit(OctulipRuntimeHandle rt, OctulipTaskFunc task_func, void* arg, uint32_t worker_id) {
    if (!rt || !task_func) [[unlikely]] return;
    auto* runtime = static_cast<octulip::core::WorkStealingRuntime*>(rt);

    octulip::core::OctulipTask task;
    task.fn = task_func; // imzalar birebir ayni; reinterpret_cast gereksizdi
    task.arg = arg;
    runtime->submit(task, worker_id);
}

// --- V0.4.0: TMA (Tulip Memory Architecture) ENGINE ---

OCTULIP_API OctulipEngineHandle octulip_engine_create(void) {
    if (!g_license_validated.load(std::memory_order_relaxed)) return nullptr;

    auto eng_res = create_object<octulip::Engine>();
    if (!eng_res.has_value()) [[unlikely]] return nullptr;
    return static_cast<OctulipEngineHandle>(eng_res.value());
}

OCTULIP_API void octulip_engine_destroy(OctulipEngineHandle engine) {
    if (!engine) [[unlikely]] return;
    auto* eng = static_cast<octulip::Engine*>(engine);
    delete eng;
}

OCTULIP_API bool octulip_engine_init(OctulipEngineHandle engine) {
    if (!engine) [[unlikely]] return false;
    auto* eng = static_cast<octulip::Engine*>(engine);
    return eng->init();
}

OCTULIP_API void* octulip_engine_acquire_feed(OctulipEngineHandle engine, uint8_t pool_id) {
    if (!engine) [[unlikely]] return nullptr;
    if (pool_id >= octulip::core::POOL_COUNT) [[unlikely]] return nullptr;
    auto* eng = static_cast<octulip::Engine*>(engine);
    if (!eng->is_initialized()) [[unlikely]] return nullptr;
    try {
        auto* payload = eng->acquire_feed_buffer(pool_id);
        return static_cast<void*>(payload);
    } catch (...) {
        return nullptr;
    }
}

OCTULIP_API void octulip_engine_commit_feed(OctulipEngineHandle engine, uint8_t pool_id, uint32_t bytes_written) {
    if (!engine) [[unlikely]] return;
    if (pool_id >= octulip::core::POOL_COUNT) [[unlikely]] return;
    if (bytes_written > octulip::core::BankPayload::USABLE_DATA_SIZE) [[unlikely]] return;
    auto* eng = static_cast<octulip::Engine*>(engine);
    if (!eng->is_initialized()) [[unlikely]] return;
    eng->commit_feed_buffer(pool_id, bytes_written);
}

// --- V0.8.0: DONANIMSAL KRİPTO VE GÜVENLİK ---

OCTULIP_API bool octulip_encrypt_packet(OctulipPacket* packet, uint64_t key_low, uint64_t key_high) {
    if (!packet) [[unlikely]] return false;

    alignas(16) uint8_t plain[48];
    std::memcpy(plain, packet, 48);

    alignas(64) octulip::security::SecureCacheCell cell{};
    cell.header.sequence_id = packet->id;
    cell.header.pool_meta = static_cast<uint16_t>(packet->channel & 0xFFFFu);
    cell.header.flags = static_cast<uint16_t>((packet->channel >> 16) & 0xFFFFu);

    octulip::security::HardenedCodec::encode_cell(
        plain, cell, key_low, key_high,
        cell.header.sequence_id, cell.header.pool_meta
    );

    std::memcpy(packet, cell.payload.raw.data(), 48);
    // Preserve caller's packet->id and packet->channel (do not leak HardenedCodec flags bit 0x01 into channel bit 16).
    packet->flags = cell.header.auth_tag[0];
    std::memcpy(packet->reserved, cell.header.auth_tag.data() + 1, 7);
    secure_memzero(plain, sizeof(plain));
    secure_memzero(&cell, sizeof(cell));
    return true;
}

OCTULIP_API bool octulip_decrypt_packet(OctulipPacket* packet, uint64_t key_low, uint64_t key_high) {
    if (!packet) [[unlikely]] return false;

    alignas(64) octulip::security::SecureCacheCell cell{};
    std::memcpy(cell.payload.raw.data(), packet, 48);
    cell.header.sequence_id = packet->id;
    cell.header.pool_meta = static_cast<uint16_t>(packet->channel & 0xFFFFu);
    cell.header.flags = static_cast<uint16_t>(((packet->channel >> 16) & 0xFFFFu) | 0x01u);
    cell.header.auth_tag[0] = packet->flags;
    std::memcpy(cell.header.auth_tag.data() + 1, packet->reserved, 7);

    alignas(64) uint8_t dst_buf[48];
    if (bool valid = octulip::security::HardenedCodec::decode_cell(
        cell, dst_buf, key_low, key_high
    ); valid) [[likely]] {
        std::memcpy(packet, dst_buf, 48);
        // Caller's packet->id and packet->channel remain intact.
        secure_memzero(dst_buf, sizeof(dst_buf));
        secure_memzero(&cell, sizeof(cell));
        return true;
    }

    secure_memzero(dst_buf, sizeof(dst_buf));
    secure_memzero(&cell, sizeof(cell));
    return false;
}

// --- V1.1.0: RUNTIME TELEMETRY ---

OCTULIP_API void octulip_runtime_get_stats(OctulipRuntimeHandle rt, OctulipRuntimeStats* out_stats) {
    if (!rt || !out_stats) [[unlikely]] return;
    const auto* runtime = static_cast<const octulip::core::WorkStealingRuntime*>(rt);

    octulip::core::RuntimeStats cpp_stats = runtime->get_stats();

    out_stats->total_tasks_executed = cpp_stats.total_tasks_executed;
    out_stats->total_tasks_stolen = cpp_stats.total_tasks_stolen;
    out_stats->failed_steal_attempts = cpp_stats.failed_steal_attempts;
    out_stats->active_workers = cpp_stats.active_workers;
}

// --- V1.1.0: AŞAMA 3 SIMD MATEMATİK ---

OCTULIP_API void octulip_math_batch_transform_aos(OctulipMat4 mat, float* aos_data, uint32_t count) {
    if (!aos_data || count == 0) [[unlikely]] return;
    if (constexpr uint32_t kMaxBatchPoints = 1U << 24; count > kMaxBatchPoints) [[unlikely]] return;

    // Istisnalarin extern "C" sinirini asmasini engelle.
    try {
        std::vector<float> soa_x(count);
        std::vector<float> soa_y(count);
        std::vector<float> soa_z(count);

        octulip::math::AoSToSoA(aos_data, count, soa_x.data(), soa_y.data(), soa_z.data());

        octulip::math::Vec3SOA soa_data;
        soa_data.x = soa_x.data();
        soa_data.y = soa_y.data();
        soa_data.z = soa_z.data();

        octulip::math::Mat4 cpp_mat;
        std::memcpy(cpp_mat.m.data(), mat.m, sizeof(float) * 16);

        octulip::math::TransformPointsSOA(cpp_mat, soa_data, count);

        octulip::math::SoAToAOS(soa_x.data(), soa_y.data(), soa_z.data(), count, aos_data);
    } catch (...) {
        return;
    }
}

// --- V1.1.0: AŞAMA 7 ECS IMPLEMENTASYONU ---

OCTULIP_API OctulipEcsHandle octulip_ecs_create_registry(OctulipEngineHandle engine) {
    if (!engine) return nullptr;
    auto* eng = static_cast<octulip::Engine*>(engine);
    if (!eng->is_initialized()) return nullptr;
    try {
        auto* registry = new octulip::ecs::OctahedralRegistry(eng->raw_supervisor());
        return static_cast<OctulipEcsHandle>(registry);
    } catch (...) {
        return nullptr;
    }
}

OCTULIP_API void octulip_ecs_destroy_registry(OctulipEcsHandle ecs) {
    if (ecs) {
        auto* registry = static_cast<octulip::ecs::OctahedralRegistry*>(ecs);
        delete registry;
    }
}

OCTULIP_API uint64_t octulip_ecs_create_entity(OctulipEcsHandle ecs, uint8_t pool_id) {
    if (!ecs) return 0;
    if (pool_id >= octulip::core::POOL_COUNT) return 0;
    try {
        auto* registry = static_cast<octulip::ecs::OctahedralRegistry*>(ecs);
        octulip::ecs::Entity e = registry->create_entity(pool_id);
        return e.id;
    } catch (...) {
        return 0;
    }
}

// ============================================================================
// v1.8.0 FIX: ESKI VERSIYON her cagriga grant_slab_slot ile YENI 16KB bank
// aliyor ve isaretciyi hicbir yere kaydetmiyordu -> (1) entity basina 16KB
// sizinti, (2) dispatch icin entity->veri haritasi yok.
// YENI: veri, registry'nin dense arenasina yazilir (idx * component_size
// ofseti) — ayni cagri hem sizintiyi bitirir hem dispatch'in temelini atar.
// ============================================================================
OCTULIP_API bool octulip_ecs_set_component(OctulipEcsHandle ecs, uint64_t entity_id, const void* data, uint32_t size) {
    if (!ecs || !data || size == 0) return false;
    try {
        auto* registry = static_cast<octulip::ecs::OctahedralRegistry*>(ecs);

        octulip::ecs::Entity e(entity_id);
        if (!registry->is_valid(e)) return false;

        return registry->set_component_dense(e.pool_id(), e.index(), data, size);
    } catch (...) {
        return false;
    }
}

// ============================================================================
// v1.8.0: GERÇEK PARALEL ECS DAĞITIMI (stub kaldırıldı)
//
// Arenadaki bileşenler, chunk'lik dilimlere (<=256 bilesen) bolunup
// Work-Stealing'e kRoundRobin ile dagitilir. func(chunk_ptr, chunk_count,
// worker_id) imzasiyla cagrilir; chunk_ptr dogrudan bank verisine isaret
// eder (zero-copy). Chunk'lar ayri bellek bolgelerine yazdigindan paralel
// yazim guvenlidir (disjoint). Tasklar release fetch_sub ile bitirir, main
// acquire spin ile bekler (ARM dahil tasinabilir senkron).
// ============================================================================
OCTULIP_API void octulip_ecs_dispatch_system(
    OctulipRuntimeHandle runtime,
    OctulipEcsHandle ecs,
    uint8_t pool_id,
    uint32_t component_size,
    OctulipEcsSystemFunc func)
{
    if (!runtime || !ecs || !func) return;
    if (pool_id >= octulip::core::POOL_COUNT) return;

    try {
        auto* rt       = static_cast<octulip::core::WorkStealingRuntime*>(runtime);
        if (!rt->is_running()) return;

        const auto* registry = static_cast<const octulip::ecs::OctahedralRegistry*>(ecs);

        const auto* arena = registry->arena(pool_id);
        if (!arena || arena->component_size == 0 || arena->component_count == 0) return;
        if (component_size != 0 && component_size != arena->component_size) return;

        const uint32_t csz      = arena->component_size;
        const size_t   per_bank = size_t(octulip::core::BankPayload::USABLE_DATA_SIZE) / size_t(csz);
        if (per_bank == 0) return;

        // Chunk hedefi: task basina ~256 bilesen; bank siniri asilmaz.
        constexpr size_t kChunkComponents = 256;
        const size_t chunk = std::min(kChunkComponents, per_bank);

        // 1) Task sayisini onceden hesapla (context vektoru tek rezervasyonla).
        size_t num_tasks = 0;
        {
            size_t rem = arena->component_count;
            for ([[maybe_unused]] const auto* bank : arena->banks) {
                if (rem == 0) break;
                const size_t in_bank = std::min(rem, per_bank);
                num_tasks += (in_bank + chunk - 1) / chunk;
                rem -= in_bank;
            }
        }
        if (num_tasks == 0) return;

        std::atomic<size_t> remaining_tasks(num_tasks);

        struct ChunkCtx {
            uint8_t*             data;
            uint32_t             count;
            OctulipEcsSystemFunc func;
            std::atomic<size_t>* rem;
        };
        std::vector<ChunkCtx> contexts;
        contexts.reserve(num_tasks);

        // 2) Chunk context'lerini uret (bank sinirlarina sadik, stride=csz).
        {
            size_t rem = arena->component_count;
            for (octulip::core::BankPayload* bank : arena->banks) {
                if (rem == 0) break;
                auto* base = reinterpret_cast<uint8_t*>(bank->data);
                const size_t in_bank = std::min(rem, per_bank);
                for (size_t off = 0; off < in_bank; off += chunk) {
                    const size_t cnt = std::min(chunk, in_bank - off);
                    contexts.emplace_back(base + off * csz,
                                          static_cast<uint32_t>(cnt),
                                          func,
                                          &remaining_tasks);
                }
                rem -= in_bank;
            }
        }

        // 3) Dagitim: round-robin, worker'lar arasi adil yuk.
        uint64_t tid = 0;
        for (ChunkCtx& c : contexts) {
            octulip::core::OctulipTask task;
            task.fn = [](void* arg, uint32_t worker_id) {
                auto* cx = static_cast<ChunkCtx*>(arg);
                cx->func(cx->data, cx->count, worker_id);
                cx->rem->fetch_sub(1, std::memory_order_release);
            };
            task.arg      = &c;
            task.task_id  = tid++;
            if (!rt->submit(task, octulip::core::WorkStealingRuntime::kRoundRobin)) {
                remaining_tasks.fetch_sub(1, std::memory_order_release);
            }
        }

        // 4) Bitis bekleme (SystemDispatcher ile ayni senkron sozlesmesi)
        while (remaining_tasks.load(std::memory_order_acquire) > 0) {
            octulip::core::cpu_relax();
        }
    } catch (...) {
        return;
    }
}

// --- V2.0.2: KARARGAH İLETİŞİM SİSTEMİ (C-API Telemetri) ---

OCTULIP_API void octulip_get_core_stats(OctulipHandle handle, OctulipRuntimeHandle rt, OctulipCoreStats* out_stats) {
    if (!out_stats) [[unlikely]] return;

    out_stats->total_processed_packets = 0;
    out_stats->total_tasks_executed = 0;
    out_stats->total_tasks_stolen = 0;
    out_stats->active_workers = 0;
    out_stats->tma_bank_capacity = 0;
    out_stats->sentinel_isolations = 0;

    if (handle) {
        const auto* ctx = static_cast<const OctulipRuntimeContext*>(handle);
        out_stats->total_processed_packets = ctx->processed_count.load(std::memory_order_relaxed);
    }

    if (rt) {
        const auto* runtime = static_cast<const octulip::core::WorkStealingRuntime*>(rt);
        octulip::core::RuntimeStats cpp_stats = runtime->get_stats();

        out_stats->total_tasks_executed = cpp_stats.total_tasks_executed;
        out_stats->total_tasks_stolen = cpp_stats.total_tasks_stolen;
        out_stats->active_workers = cpp_stats.active_workers;
    }
}

// --- V1.4.0: KARARGAH BİRLEŞİMİ (Bloom, GPU, Fractal) ---

OCTULIP_API OctulipBloomHandle octulip_bloom_create(uint64_t seed) {
    try {
        return new (std::nothrow) octulip::security::AdaptiveBloomFilter(seed);
    } catch (...) {
        return nullptr;
    }
}

OCTULIP_API void octulip_bloom_destroy(OctulipBloomHandle bloom) {
    delete static_cast<octulip::security::AdaptiveBloomFilter*>(bloom);
}

OCTULIP_API void octulip_bloom_add(OctulipBloomHandle bloom, uint64_t signature) {
    auto* bf = static_cast<octulip::security::AdaptiveBloomFilter*>(bloom);
    if (bf) bf->add(signature);
}

OCTULIP_API bool octulip_bloom_check(OctulipBloomHandle bloom, uint64_t signature) {
    const auto* bf = static_cast<const octulip::security::AdaptiveBloomFilter*>(bloom);
    return bf ? bf->maybe_contains(signature) : false;
}

OCTULIP_API void octulip_bloom_clear(OctulipBloomHandle bloom) {
    auto* bf = static_cast<octulip::security::AdaptiveBloomFilter*>(bloom);
    if (bf) bf->clear();
}

OCTULIP_API OctulipGpuHandle octulip_gpu_create(void) {
#if OCTULIP_HAS_GPU_DISPATCH
    try {
        return new (std::nothrow) octulip::gpu::GpuDispatcher();
    } catch (...) {
        return nullptr;
    }
#else
    return nullptr;
#endif
}

OCTULIP_API void octulip_gpu_destroy(OctulipGpuHandle gpu) {
#if OCTULIP_HAS_GPU_DISPATCH
    delete static_cast<octulip::gpu::GpuDispatcher*>(gpu);
#else
    (void)gpu;
#endif
}

OCTULIP_API void octulip_gpu_prepare(OctulipGpuHandle gpu, const float* x, const float* y, const float* z, uint32_t count) {
#if OCTULIP_HAS_GPU_DISPATCH
    auto* disp = static_cast<octulip::gpu::GpuDispatcher*>(gpu);
    if (!disp || !x || !y || !z) return;

    octulip::math::Vec3SOA soa{const_cast<float*>(x), const_cast<float*>(y), const_cast<float*>(z), count};
    disp->prepare_dispatch(soa, count);
#else
    (void)gpu;
    (void)x;
    (void)y;
    (void)z;
    (void)count;
#endif
}

OCTULIP_API void octulip_gpu_dispatch(OctulipGpuHandle gpu) {
#if OCTULIP_HAS_GPU_DISPATCH
    auto* disp = static_cast<octulip::gpu::GpuDispatcher*>(gpu);
    if (disp) disp->dispatch();
#else
    (void)gpu;
#endif
}

OCTULIP_API uint32_t octulip_gpu_get_block_count(OctulipGpuHandle gpu) {
#if OCTULIP_HAS_GPU_DISPATCH
    const auto* disp = static_cast<const octulip::gpu::GpuDispatcher*>(gpu);
    return disp ? disp->get_command_buffer().block_count : 0;
#else
    (void)gpu;
    return 0;
#endif
}

// --- CORE RUNTIME ENGINE C-API (v1.9.x) ---

OCTULIP_API OctulipCoreEngineHandle octulip_core_engine_create(const OctulipCoreEngineConfig* cfg) {
    if (!g_license_validated.load(std::memory_order_relaxed)) return nullptr;

    try {
        octulip::runtime::CoreEngineConfig cpp_cfg{};
        if (cfg) {
            cpp_cfg.requested_workers = cfg->requested_workers;
            if (cfg->initial_slab_banks_per_pool > 0) {
                cpp_cfg.initial_slab_banks_per_pool = cfg->initial_slab_banks_per_pool;
            }
            cpp_cfg.enable_crash_protection = (cfg->enable_crash_protection != 0);
            cpp_cfg.enable_rt_guard         = (cfg->enable_rt_guard != 0);
            cpp_cfg.boost_worker_priority   = (cfg->boost_worker_priority != 0);
            using enum octulip::core::IdlePolicy;
            if (cfg->idle_policy == 0)      cpp_cfg.idle_policy = Hot;
            else if (cfg->idle_policy == 2) cpp_cfg.idle_policy = Eco;
            else                            cpp_cfg.idle_policy = Adaptive;
            if (cfg->duckdb_path && cfg->duckdb_path[0] != '\0') {
                cpp_cfg.duckdb.db_path = cfg->duckdb_path;
            }
            if (cfg->duckdb_threads > 0) {
                cpp_cfg.duckdb.duckdb_threads = cfg->duckdb_threads;
            }
        }

        auto eng_res = create_object<octulip::runtime::CoreRuntimeEngine>(std::move(cpp_cfg));
        if (!eng_res.has_value()) [[unlikely]] return nullptr;

        auto* eng = eng_res.value();
        if (!eng->initialize()) {
            delete eng;
            return nullptr;
        }
        return static_cast<OctulipCoreEngineHandle>(eng);
    } catch (...) {
        return nullptr;
    }
}

OCTULIP_API void octulip_core_engine_destroy(OctulipCoreEngineHandle engine) {
    if (!engine) [[unlikely]] return;
    auto* eng = static_cast<octulip::runtime::CoreRuntimeEngine*>(engine);
    eng->shutdown();
    delete eng;
}

OCTULIP_API void octulip_core_engine_submit(OctulipCoreEngineHandle engine,
                                            OctulipTaskFunc task_func,
                                            void* arg,
                                            uint32_t worker_id) {
    if (!engine || !task_func) [[unlikely]] return;
    auto* eng = static_cast<octulip::runtime::CoreRuntimeEngine*>(engine);
    octulip::core::OctulipTask task{};
    task.fn  = task_func;
    task.arg = arg;
    eng->submit(task, worker_id);
}

OCTULIP_API int32_t octulip_core_engine_wait_idle(OctulipCoreEngineHandle engine, uint64_t timeout_ns) {
    if (!engine) [[unlikely]] return -1;
    auto* eng = static_cast<octulip::runtime::CoreRuntimeEngine*>(engine);
    return eng->work_runtime().wait_idle(timeout_ns) ? 1 : 0;
}

OCTULIP_API bool octulip_core_engine_inspect_pool(OctulipCoreEngineHandle engine,
                                                  uint8_t pool_id,
                                                  bool anomaly_detected) {
    if (!engine) [[unlikely]] return false;
    auto* eng = static_cast<octulip::runtime::CoreRuntimeEngine*>(engine);
    return eng->inspect_and_defend_pool(pool_id, anomaly_detected);
}

OCTULIP_API bool octulip_core_engine_heal_pool(OctulipCoreEngineHandle engine, uint8_t pool_id) {
    if (!engine) [[unlikely]] return false;
    auto* eng = static_cast<octulip::runtime::CoreRuntimeEngine*>(engine);
    return eng->heal_pool(pool_id);
}

OCTULIP_API bool octulip_core_engine_is_pool_quarantined(OctulipCoreEngineHandle engine, uint8_t pool_id) {
    if (!engine) [[unlikely]] return false;
    auto* eng = static_cast<const octulip::runtime::CoreRuntimeEngine*>(engine);
    return eng->is_pool_quarantined(pool_id);
}

OCTULIP_API void octulip_core_engine_record_epoch(OctulipCoreEngineHandle engine,
                                                  float observed_p99_us,
                                                  uint16_t alloc_misses) {
    if (!engine) [[unlikely]] return;
    auto* eng = static_cast<octulip::runtime::CoreRuntimeEngine*>(engine);
    eng->record_epoch_telemetry(observed_p99_us, alloc_misses);
}

OCTULIP_API bool octulip_core_engine_get_summary(OctulipCoreEngineHandle engine,
                                                 uint32_t last_n,
                                                 OctulipTelemetrySummary* out_summary) {
    if (!engine || !out_summary) [[unlikely]] return false;
    auto* eng = static_cast<octulip::runtime::CoreRuntimeEngine*>(engine);
    const auto sum     = eng->telemetry().query_recent_summary(last_n);
    const auto profile = eng->active_tuning_profile();

    out_summary->avg_p99_us          = sum.avg_p99_us;
    out_summary->avg_ram_utilization = sum.avg_ram_utilization;
    out_summary->total_isolations    = sum.total_isolations;
    out_summary->sample_count        = sum.sample_count;
    out_summary->persisted_samples   = eng->telemetry().persisted_count();
    out_summary->dropped_samples     = eng->telemetry().dropped_count();
    out_summary->active_bandit_arm   = eng->active_bandit_arm();
    out_summary->active_chunk_size   = profile.ecs_chunk_size;
    out_summary->memory_locked       = eng->is_memory_locked() ? 1 : 0;
    out_summary->arena_backed        = eng->is_arena_backed() ? 1 : 0;
    return sum.ok;
}

} // extern "C"
