#ifndef OCTULIP_C_API_H
#define OCTULIP_C_API_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* clang-format off */
#if defined(_WIN32) || defined(__CYGWIN__)
#if defined(OCTULIP_BUILD_SHARED)
#define OCTULIP_API __declspec(dllexport)
#elif defined(OCTULIP_USE_SHARED)
#define OCTULIP_API __declspec(dllimport)
#else
#define OCTULIP_API
#endif
#else
#if defined(__GNUC__) && __GNUC__ >= 4
#define OCTULIP_API __attribute__((visibility("default")))
#else
#define OCTULIP_API
#endif
#endif
/* clang-format on */

#ifdef __cplusplus
extern "C" {
    #endif

    /**
 * @file octulip_c_api.h
 * @brief Octulip Core C-API
 */

#if defined(_MSC_VER)
#define OCTULIP_ALIGNED_STRUCT(name, alignment) __declspec(align(alignment)) struct name
#elif defined(__GNUC__) || defined(__clang__)
#define OCTULIP_ALIGNED_STRUCT(name, alignment) struct __attribute__((aligned(alignment))) name
#else
#define OCTULIP_ALIGNED_STRUCT(name, alignment) struct name
#endif

    typedef OCTULIP_ALIGNED_STRUCT(OctulipPacket, 64) {
        float x;
        float y;
        float z;
        float w;
        float vx;
        float vy;
        float vz;
        float vw;
        float payload[4];
        uint32_t id;
        uint32_t channel;
        uint8_t flags;
        uint8_t reserved[7];
    } OctulipPacket;

#undef OCTULIP_ALIGNED_STRUCT

    typedef void* OctulipHandle;
    typedef void* OctulipRuntimeHandle;
    typedef void* OctulipEngineHandle;

    /* ---- v1.9.1: Lisans katmanları (itch fiyat katmanlarıyla birebir) ---- */

    typedef enum OctulipLicenseTier {
        OCTULIP_TIER_NONE  = 0,  /* lisans doğrulanmadı / geçersiz */
        OCTULIP_TIER_INDIE = 1,  /* OCTU-IND-... key (logo atıfı zorunlu)  */
        OCTULIP_TIER_JAM   = 2,  /* OCTU-JAM-... key (atıf opsiyonel)      */
        OCTULIP_TIER_TEAM  = 3   /* OCTU-TEAM-... key (atıf yok)           */
    } OctulipLicenseTier;

    OCTULIP_API bool octulip_verify_license(const char* license_key);

    /**
 * @brief Doğrulanmış lisansın katmanını döner (v1.9.1).
 *
 * octulip_verify_license başarılı olduktan sonra anlamlıdır.
 * @return OCTULIP_TIER_NONE | _INDIE | _JAM | _TEAM
 */
    OCTULIP_API int32_t octulip_get_license_tier(void);

    OCTULIP_API OctulipHandle octulip_create(void);
    OCTULIP_API void octulip_destroy(OctulipHandle handle);
    OCTULIP_API bool octulip_push_packet(OctulipHandle handle, const OctulipPacket* packet);
    OCTULIP_API bool octulip_pop_packet(OctulipHandle handle, OctulipPacket* out_packet);
    OCTULIP_API int32_t octulip_execute_sql(OctulipHandle handle, const char* sql, int32_t* out_duckdb_routed);
    OCTULIP_API uint64_t octulip_get_processed_count(OctulipHandle handle);

    typedef void (*OctulipTaskFunc)(void* arg, uint32_t worker_id);

    /* ---- v1.8.0: Topoloji-farkindali runtime kurulumu ---- */

    typedef enum OctulipCpuPolicy {
        OCTULIP_CPU_SEQUENTIAL = 0, /* worker i -> mantiksal core i (eski davranis)   */
        OCTULIP_CPU_AUTO       = 1, /* tespit: fiziksel core'lar, SMT kardes atlama,  */
        /* E-core once (255U'da 8 worker -> 8 E-core)     */
        OCTULIP_CPU_CUSTOM     = 2  /* core_map ile gelen sirayi kullan               */
    } OctulipCpuPolicy;

    typedef struct OctulipRuntimeConfig {
        uint32_t         num_workers;     /* 1..64                                          */
        OctulipCpuPolicy cpu_policy;
        const uint32_t*  core_map;        /* CUSTOM icin; uzunluk >= num_workers; yoksa NULL */
        int              pin_cores;       /* 0/1                                             */
        int              boost_priority;  /* 0/1 — worker'lar HIGHEST oncelik (wakeup 2x)    */
        int              idle_policy;     /* 0=Hot 1=Adaptive 2=Eco                          */
        size_t           inbox_capacity;  /* 0 = varsayilan 16384 (2'nin kuvveti olmali)     */
    } OctulipRuntimeConfig;

    /**
 * @brief Yapilandirilabilir runtime kurulumu (topoloji-farkindali).
 * AUTO mod SMT kardeslerini atlar ve E-core'lari once dizer.
 */
    OCTULIP_API OctulipRuntimeHandle octulip_runtime_create_ex(const OctulipRuntimeConfig* cfg);

    /**
 * @brief Etkin core map'i oku (tani/raporlama icin).
 * @return yazilan giris sayisi. AUTO/SEQUENTIAL'da fallback sirasi doner.
 */
    OCTULIP_API uint32_t octulip_runtime_get_core_map(OctulipRuntimeHandle rt,
                                                      uint32_t* out, uint32_t max_entries);

    OCTULIP_API OctulipRuntimeHandle octulip_runtime_create(uint32_t num_workers, bool enable_core_pinning);
    OCTULIP_API void octulip_runtime_destroy(OctulipRuntimeHandle rt);
    OCTULIP_API void octulip_runtime_start(OctulipRuntimeHandle rt);
    OCTULIP_API void octulip_runtime_stop(OctulipRuntimeHandle rt);

    /**
 * @brief Tüm kuyrukların boşalmasını bekler (v1.9.0: stop-before-drop sözleşmesi).
 *
 * Çağrı sırasında AKTİF SUBMIT OLMAMALIDIR (tek-üretici modeli; çağıran
 * thread submit'i bırakmış olmalı). stop() kuyruktaki işleri sessizce
 * DÜŞÜRÜR; wait_idle DÜŞÜRMEZ — destroy öncesinde bu çağrıyı kullanarak
 * tüm gönderilen görevlerin çalıştırıldığını garanti edersiniz
 * ("her görev tam bir kez" sözleşmesinin kapanış parçası).
 *
 * @param timeout_ns 0 = süresiz bekle; >0 = nanosaniye üst sınır.
 * @return 1 = quiesced (tüm kuyruklar boş), 0 = timeout, -1 = geçersiz handle.
 */
    OCTULIP_API int32_t octulip_runtime_wait_idle(OctulipRuntimeHandle rt, uint64_t timeout_ns);

    OCTULIP_API void octulip_runtime_submit(OctulipRuntimeHandle rt, OctulipTaskFunc task_func, void* arg, uint32_t worker_id);

    OCTULIP_API OctulipEngineHandle octulip_engine_create(void);
    OCTULIP_API bool octulip_engine_init(OctulipEngineHandle engine);
    OCTULIP_API void octulip_engine_destroy(OctulipEngineHandle engine);
    OCTULIP_API void* octulip_engine_acquire_feed(OctulipEngineHandle engine, uint8_t pool_id);
    OCTULIP_API void octulip_engine_commit_feed(OctulipEngineHandle engine, uint8_t pool_id, uint32_t bytes_written);

    OCTULIP_API bool octulip_encrypt_packet(OctulipPacket* packet, uint64_t key_low, uint64_t key_high);
    OCTULIP_API bool octulip_decrypt_packet(OctulipPacket* packet, uint64_t key_low, uint64_t key_high);

    typedef struct {
        uint64_t total_tasks_executed;
        uint64_t total_tasks_stolen;
        uint64_t failed_steal_attempts;
        uint32_t active_workers;
    } OctulipRuntimeStats;

    OCTULIP_API void octulip_runtime_get_stats(OctulipRuntimeHandle rt, OctulipRuntimeStats* out_stats);

    typedef struct {
        float m[16];
    } OctulipMat4;

    OCTULIP_API void octulip_math_batch_transform_aos(OctulipMat4 mat, float* aos_data, uint32_t count);

    /* --- ECS C-API --- */

    typedef void* OctulipEcsHandle;
    typedef void (*OctulipEcsSystemFunc)(void* data, uint32_t count, uint32_t worker_id);

    OCTULIP_API OctulipEcsHandle octulip_ecs_create_registry(OctulipEngineHandle engine);
    OCTULIP_API void octulip_ecs_destroy_registry(OctulipEcsHandle ecs);
    OCTULIP_API uint64_t octulip_ecs_create_entity(OctulipEcsHandle ecs, uint8_t pool_id);
    OCTULIP_API bool octulip_ecs_set_component(OctulipEcsHandle ecs, uint64_t entity_id, const void* data, uint32_t size);

    /**
 * @brief Havuzun dense bilesen arenasi uzerinde PARALEL chunk'li dagitim.
 *
 * Her chunk (<=256 bilesen) bir gorev olarak dagitilir; func(chunk_ptr,
 * chunk_count, worker_id) cagrilir. chunk_ptr dogrudan bank verisine isaret
 * eder (zero-copy). On kosul: entity'ler icin set_component cagrilmis olmali
 * (yazilmayan slotlar 0 okur). component_size=0 -> arena'nin kayitli boyutu
 * kullanilir; farkli bir deger -> no-op.
 */
    OCTULIP_API void octulip_ecs_dispatch_system(
        OctulipRuntimeHandle runtime,
        OctulipEcsHandle ecs,
        uint8_t pool_id,
        uint32_t component_size,
        OctulipEcsSystemFunc func
    );

    typedef struct {
        uint64_t total_processed_packets;
        uint64_t total_tasks_executed;
        uint64_t total_tasks_stolen;
        uint32_t active_workers;
        uint32_t tma_bank_capacity;
        uint32_t sentinel_isolations;
    } OctulipCoreStats;

    OCTULIP_API void octulip_get_core_stats(OctulipHandle handle, OctulipRuntimeHandle rt, OctulipCoreStats* out_stats);

    /* --- Bloom / GPU --- */

    typedef void* OctulipBloomHandle;
    OCTULIP_API OctulipBloomHandle octulip_bloom_create(uint64_t seed);
    OCTULIP_API void octulip_bloom_destroy(OctulipBloomHandle bloom);
    OCTULIP_API void octulip_bloom_add(OctulipBloomHandle bloom, uint64_t signature);
    OCTULIP_API bool octulip_bloom_check(OctulipBloomHandle bloom, uint64_t signature);
    OCTULIP_API void octulip_bloom_clear(OctulipBloomHandle bloom);

    typedef void* OctulipGpuHandle;
    OCTULIP_API OctulipGpuHandle octulip_gpu_create(void);
    OCTULIP_API void octulip_gpu_destroy(OctulipGpuHandle gpu);
    OCTULIP_API void octulip_gpu_prepare(OctulipGpuHandle gpu, const float* x, const float* y, const float* z, uint32_t count);
    OCTULIP_API void octulip_gpu_dispatch(OctulipGpuHandle gpu);
    OCTULIP_API uint32_t octulip_gpu_get_block_count(OctulipGpuHandle gpu);

    /* --- Core Runtime Engine (Pinned Arena + Supervisor + DuckDB + Sentinel + LinUCB) --- */

    typedef void* OctulipCoreEngineHandle;

    typedef struct OctulipCoreEngineConfig {
        uint32_t    requested_workers;           /* 0 = otomatik */
        size_t      initial_slab_banks_per_pool; /* 0 = varsayilan (16) */
        int         enable_crash_protection;     /* 0/1 */
        int         enable_rt_guard;             /* 0/1 */
        int         boost_worker_priority;       /* 0/1 */
        int         idle_policy;                 /* 0=Hot 1=Adaptive 2=Eco */
        const char* duckdb_path;                 /* NULL -> ":memory:" */
        uint32_t    duckdb_threads;              /* 0 = varsayilan (1) */
    } OctulipCoreEngineConfig;

    typedef struct OctulipTelemetrySummary {
        double   avg_p99_us;
        double   avg_ram_utilization;
        uint64_t total_isolations;
        uint64_t sample_count;
        uint64_t persisted_samples;
        uint64_t dropped_samples;
        int32_t  active_bandit_arm;
        uint32_t active_chunk_size;
        int32_t  memory_locked;
        int32_t  arena_backed;
    } OctulipTelemetrySummary;

    OCTULIP_API OctulipCoreEngineHandle octulip_core_engine_create(const OctulipCoreEngineConfig* cfg);
    OCTULIP_API void octulip_core_engine_destroy(OctulipCoreEngineHandle engine);
    OCTULIP_API void octulip_core_engine_submit(OctulipCoreEngineHandle engine, OctulipTaskFunc task_func, void* arg, uint32_t worker_id);
    OCTULIP_API int32_t octulip_core_engine_wait_idle(OctulipCoreEngineHandle engine, uint64_t timeout_ns);
    OCTULIP_API bool octulip_core_engine_inspect_pool(OctulipCoreEngineHandle engine, uint8_t pool_id, bool anomaly_detected);
    OCTULIP_API bool octulip_core_engine_heal_pool(OctulipCoreEngineHandle engine, uint8_t pool_id);
    OCTULIP_API bool octulip_core_engine_is_pool_quarantined(OctulipCoreEngineHandle engine, uint8_t pool_id);
    OCTULIP_API void octulip_core_engine_record_epoch(OctulipCoreEngineHandle engine, float observed_p99_us, uint16_t alloc_misses);
    OCTULIP_API bool octulip_core_engine_get_summary(OctulipCoreEngineHandle engine, uint32_t last_n, OctulipTelemetrySummary* out_summary);

    #ifdef __cplusplus
}
#endif

#endif // OCTULIP_C_API_H
