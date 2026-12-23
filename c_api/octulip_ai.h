// c_api/octulip_ai.h
#ifndef OCTULIP_AI_H
#define OCTULIP_AI_H
#include <stdint.h>
#if defined(_WIN32)
    #if defined(OCTULIP_BUILD_SHARED)
        #define OCTULIP_AI_API __declspec(dllexport)
    #elif defined(OCTULIP_USE_SHARED)
        #define OCTULIP_AI_API __declspec(dllimport)
    #else
        #define OCTULIP_AI_API
    #endif
#else
    #define OCTULIP_AI_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif

typedef void* OctulipBanditHandle;

OCTULIP_AI_API OctulipBanditHandle octulip_ai_bandit_create(uint32_t arm_count,
                                                            uint32_t context_dim,
                                                            double alpha, uint64_t seed);
OCTULIP_AI_API void octulip_ai_bandit_destroy(OctulipBanditHandle h);
OCTULIP_AI_API int32_t octulip_ai_bandit_choose(OctulipBanditHandle h, const float* context);
OCTULIP_AI_API int32_t octulip_ai_bandit_update(OctulipBanditHandle h, uint32_t arm,
                                                const float* context, double reward);

#ifdef __cplusplus
}
#endif
#endif
