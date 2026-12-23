// ============================================================================
// c_api/octulip_rt.h — v1.9.0 RT Guard C-API
//
// Müşteri tarafı determinizm önkoşulları. Unity (P/Invoke) ve UE5'ten
// doğrudan çağrılabilir.
//
// Kullanım deseni:
//   octulip_rt_process_enter();               // uygulama başında
//   ... runtime kurulumları ...
//   // her RT thread başında:
//   octulip_rt_thread_enter(core_id);         // opsiyonel pin + öncelik
//   ... işler ...
//   octulip_rt_thread_exit();                 // (opsiyonel)
//   octulip_rt_process_exit();                // uygulama kapanışında
//
// Teşhis: octulip_rt_fingerprint_json() — destek talebinde isteyin.
// ============================================================================

#ifndef OCTULIP_RT_H
#define OCTULIP_RT_H

#include <stdint.h>

#if defined(_WIN32)
    #if defined(OCTULIP_BUILD_SHARED)
        #define OCTULIP_RT_API __declspec(dllexport)
    #elif defined(OCTULIP_USE_SHARED)
        #define OCTULIP_RT_API __declspec(dllimport)
    #else
        #define OCTULIP_RT_API
    #endif
#else
    #define OCTULIP_RT_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define OCTULIP_RT_NO_CORE 0xFFFFFFFFu

typedef struct OctulipRtEnvironment {
    uint32_t logical_cores;
    uint32_t physical_cores;
    int32_t  hybrid;          /* 0/1 */
    uint32_t e_core_count;
    int32_t  smt_present;     /* 0/1 */
    double   ns_per_tick;
    double   freq_ratio_api;  /* raporlama — teşhis için clock-ovh kullanın */
    uint32_t max_mhz_api;
    uint32_t cur_mhz_api;
} OctulipRtEnvironment;

typedef struct OctulipRtDiagnosis {
    char     verdict[128];    /* "nominal" | "ramp-boosted" | "frequency-capped" */
    int32_t  ramp_detected;   /* 0/1 */
    int32_t  cap_detected;    /* 0/1 */
} OctulipRtDiagnosis;

/* Süreç seviyesi önkoşullar (öncelik sınıfı + güç isteği) */
OCTULIP_RT_API int32_t octulip_rt_process_enter(void);
OCTULIP_RT_API void    octulip_rt_process_exit(void);

/* Thread seviyesi önkoşullar (opsiyonel pin + öncelik) */
OCTULIP_RT_API int32_t octulip_rt_thread_enter(uint32_t core_hint);
OCTULIP_RT_API void    octulip_rt_thread_exit(void);

/* Ortam parmak izi (bir kez; ~200ms kalibrasyon) */
OCTULIP_RT_API int32_t octulip_rt_probe_environment(OctulipRtEnvironment* out);

/* Gerçek frekans teşhisi (clock-ovh yöntemi) */
OCTULIP_RT_API int32_t octulip_rt_clock_begin(uint64_t* out_start_ovh);
OCTULIP_RT_API int32_t octulip_rt_clock_end(uint64_t start_ovh, uint64_t* out_end_ovh,
                                            OctulipRtDiagnosis* out_diag);

/* Kombine JSON parmak izi (destek talebine ekin) */
OCTULIP_RT_API int32_t octulip_rt_fingerprint_json(char* out, uint32_t cap);

/* Duvar saati — müşteri kodunun kendi ölçümleri için */
OCTULIP_RT_API uint64_t octulip_rt_now_ns(void);

#ifdef __cplusplus
}
#endif

#endif // OCTULIP_RT_H
