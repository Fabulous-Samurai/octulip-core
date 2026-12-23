#pragma once
// ============================================================================
// core/topology.h — v1.8.0 CPU topoloji taramasi (SMT + hibrit bilinci)
//
// Windows: GetLogicalProcessorInformationEx(RelationProcessorCore)
//   - Her kayit = bir FIZIKSEL cekirdek; maskedeki bit sayisi SMT thread'i.
//   - EfficiencyClass: 0 = E-core, >0 = P-core (Intel hibrit tespitinin
//     resmi yolu — coreinfo'ya gerek birakmaz).
//   - Temsil secimi: maskenin EN DUSUK biti (SMT kardesi atlanir).
// Worker sirasi (AUTO): E-core once, P-core sonra. 255U: 8 worker -> 8 E-core;
// 2 P-core main thread'e kalir.
// ============================================================================

#include <cstdint>
#include <vector>
#include <algorithm>

#if defined(_WIN32)
  #include "win_compat.h"   // windows.h + SDK/intrinsic uyum katmani
#elif defined(__linux__)
  #include <sched.h>
#endif

namespace octulip::core {

struct CpuTopology {
    std::vector<uint32_t> worker_order; // worker k -> mantiksal core worker_order[k]
    uint32_t num_physical = 0;
    uint32_t num_logical  = 0;
    uint32_t e_core_count = 0;
    bool     hybrid       = false;
    bool     smt_present  = false;
};

#if defined(_WIN32)
inline uint32_t first_set_bit(uint64_t mask) noexcept {
    for (uint32_t b = 0; b < 64; ++b) {
        if (mask & (1ull << b)) return b;
    }
    return 0;
}

inline uint32_t count_set_bits(uint64_t mask) noexcept {
    uint32_t bits = 0;
    while (mask) { bits += static_cast<uint32_t>(mask & 1); mask >>= 1; }
    return bits;
}
#endif

inline CpuTopology detect_cpu_topology() {
    CpuTopology t{};

#if defined(_WIN32)
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (len == 0) return t;
    std::vector<uint8_t> buf(len);
    if (!GetLogicalProcessorInformationEx(
            RelationProcessorCore,
            reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data()),
            &len)) {
        return t;
    }

    struct CoreRep { uint32_t logical; uint32_t eclass; };
    std::vector<CoreRep> cores;
    uint32_t logical_total = 0;

    const auto* entry =
        reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data());
    const uint8_t* end = buf.data() + len;
    while (reinterpret_cast<const uint8_t*>(entry) < end) {
        if (entry->Relationship == RelationProcessorCore) {
            const uint64_t mask = entry->Processor.GroupMask[0].Mask;
            if (mask) {
                cores.push_back({first_set_bit(mask), entry->Processor.EfficiencyClass});
                const uint32_t bits = count_set_bits(mask);
                logical_total += bits;
                t.smt_present = t.smt_present || (bits > 1);
            }
        }
        entry = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(
            reinterpret_cast<const uint8_t*>(entry) + entry->Size);
    }

    t.num_physical = static_cast<uint32_t>(cores.size());
    t.num_logical  = logical_total ? logical_total : t.num_physical;

    std::stable_sort(cores.begin(), cores.end(),
                     [](const CoreRep& a, const CoreRep& b) {
                         return a.eclass < b.eclass;
                     });

    uint32_t max_ec = 0;
    for (const auto& c : cores)
        if (c.eclass > max_ec) max_ec = c.eclass;
    t.hybrid = (max_ec > 0);

    for (const auto& c : cores) {
        t.worker_order.push_back(c.logical);
        if (t.hybrid && c.eclass == 0) ++t.e_core_count;
    }

#elif defined(__linux__)
    cpu_set_t set;
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        for (uint32_t i = 0; i < CPU_SETSIZE; ++i)
            if (CPU_ISSET(static_cast<int>(i), &set))
                t.worker_order.push_back(i);
        t.num_logical  = static_cast<uint32_t>(t.worker_order.size());
        t.num_physical = t.num_logical; // SMT ayristirmasi: sonraki sprint
    }
#endif

    return t;
}

} // namespace octulip::core
