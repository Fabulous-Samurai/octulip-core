// c_api/octulip_ai.cpp
#define OCTULIP_BUILD_SHARED 1
#include "octulip_ai.h"
#include "../ai/bandit.hpp"
#include <new>

extern "C" {

OCTULIP_AI_API OctulipBanditHandle octulip_ai_bandit_create(uint32_t arm_count,
                                                            uint32_t context_dim,
                                                            double alpha, uint64_t seed) {
    if (arm_count == 0 || arm_count > octulip::ai::LinUcbBandit::kMaxArms) return nullptr;
    if (context_dim == 0 || context_dim > octulip::ai::LinUcbBandit::kMaxDim) return nullptr;
    auto* b = new (std::nothrow) octulip::ai::LinUcbBandit(arm_count, context_dim, alpha, seed);
    return static_cast<OctulipBanditHandle>(b);
}

OCTULIP_AI_API void octulip_ai_bandit_destroy(OctulipBanditHandle h) {
    delete static_cast<octulip::ai::LinUcbBandit*>(h);
}

OCTULIP_AI_API int32_t octulip_ai_bandit_choose(OctulipBanditHandle h, const float* context) {
    if (!h || !context) return -1;
    return static_cast<int32_t>(static_cast<octulip::ai::LinUcbBandit*>(h)->choose(context));
}

OCTULIP_AI_API int32_t octulip_ai_bandit_update(OctulipBanditHandle h, uint32_t arm,
                                                const float* context, double reward) {
    if (!h || !context) return -1;
    auto* bandit = static_cast<octulip::ai::LinUcbBandit*>(h);
    if (arm >= bandit->arm_count()) return -1;
    bandit->update(arm, context, reward);
    return 0;
}

} // extern "C"
