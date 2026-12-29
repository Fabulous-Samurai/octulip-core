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

#include <cstddef>
#include <cstdint>
#include <vector>
#include <algorithm>

#if defined(_WIN32)
  #include "win_compat.h"   // windows.h + SDK/intrinsic uyum katmani
#elif defined(__linux__)
  #include <cstdlib>
  #include <fstream>
  #include <map>
  #include <sched.h>
  #include <sstream>
  #include <string>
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
        if (mask & (1ULL << b)) return b;
    }
    return 0;
}

inline uint32_t count_set_bits(uint64_t mask) noexcept {
    uint32_t bits = 0;
    while (mask) { bits += static_cast<uint32_t>(mask & 1); mask >>= 1; }
    return bits;
}
#endif

namespace detail {

#if defined(_WIN32)
struct WindowsCoreRep {
    uint32_t logical;
    uint32_t eclass;
};

inline uint32_t append_windows_entry_cores(
    const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX& entry,
    std::vector<WindowsCoreRep>& cores,
    bool& smt_present) {
    uint32_t logical_added = 0;
    const WORD group_count = entry.Processor.GroupCount;
    for (WORD g = 0; g < group_count; ++g) {
        const uint64_t mask = entry.Processor.GroupMask[g].Mask;
        if (!mask) continue;
        const uint32_t logical =
            static_cast<uint32_t>(g) * 64u + first_set_bit(mask);
        cores.push_back({logical, entry.Processor.EfficiencyClass});
        const uint32_t bits = count_set_bits(mask);
        logical_added += bits;
        smt_present = smt_present || (bits > 1);
    }
    return logical_added;
}

inline void finalize_windows_cores(
    CpuTopology& t,
    std::vector<WindowsCoreRep>& cores,
    uint32_t logical_total) {
    t.num_physical = static_cast<uint32_t>(cores.size());
    t.num_logical  = logical_total ? logical_total : t.num_physical;

    std::ranges::stable_sort(cores,
                             [](const WindowsCoreRep& a, const WindowsCoreRep& b) {
                                 return a.eclass < b.eclass;
                             });

    uint32_t max_ec = 0;
    for (const auto& c : cores) {
        if (c.eclass > max_ec) max_ec = c.eclass;
    }
    t.hybrid = (max_ec > 0);

    for (const auto& c : cores) {
        t.worker_order.push_back(c.logical);
        if (t.hybrid && c.eclass == 0) ++t.e_core_count;
    }
}

inline void detect_cpu_topology_windows(CpuTopology& t) {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (len == 0) return;

    const size_t elem_count =
        (static_cast<size_t>(len) + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) - 1) /
        sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX);
    std::vector<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX> buf(elem_count);
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, buf.data(), &len)) {
        return;
    }

    std::vector<WindowsCoreRep> cores;
    uint32_t logical_total = 0;
    const auto* base = static_cast<const std::byte*>(static_cast<const void*>(buf.data()));
    size_t offset = 0;
    const auto total_bytes = static_cast<size_t>(len);
    while (offset + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) <= total_bytes) {
        const auto remaining = total_bytes - offset;
        const auto* entry = static_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(
            static_cast<const void*>(base + offset));
        if (entry->Size == 0 || static_cast<size_t>(entry->Size) > remaining) {
            break;
        }
        if (entry->Relationship == RelationProcessorCore) {
            logical_total += append_windows_entry_cores(*entry, cores, t.smt_present);
        }
        offset += entry->Size;
    }
    finalize_windows_cores(t, cores, logical_total);
}

#elif defined(__linux__)
struct LinuxCoreRep {
    uint32_t logical;
    uint64_t capacity;
};

inline bool read_uint_file(const std::string& path, uint64_t& out) {
    std::ifstream f(path);
    if (!f) return false;
    return static_cast<bool>(f >> out);
}

inline bool parse_sibling_token(
    const std::string& line,
    std::size_t& pos,
    unsigned long& a,
    unsigned long& b) {
    while (pos < line.size() && (line[pos] == ' ' || line[pos] == ',')) ++pos;
    if (pos >= line.size()) return false;
    char* endp = nullptr;
    a = std::strtoul(line.c_str() + pos, &endp, 10);
    if (endp == line.c_str() + pos) return false;
    pos = static_cast<std::size_t>(endp - line.c_str());
    b = a;
    if (pos < line.size() && line[pos] == '-') {
        ++pos;
        b = std::strtoul(line.c_str() + pos, &endp, 10);
        pos = static_cast<std::size_t>(endp - line.c_str());
    }
    return true;
}

// Parse lowest sibling id and whether >1 sibling exists (handles "0,4" and "0-3").
inline bool parse_sibling_list(
    const std::string& line,
    uint32_t default_cpu,
    uint32_t& rep,
    bool& has_smt) {
    uint32_t first_id = default_cpu;
    bool parsed_first = false;
    uint32_t count = 0;
    std::size_t pos = 0;
    unsigned long a = 0;
    unsigned long b = 0;
    while (parse_sibling_token(line, pos, a, b)) {
        if (!parsed_first) {
            first_id = static_cast<uint32_t>(a);
            parsed_first = true;
        }
        if (b >= a) {
            count += static_cast<uint32_t>(b - a + 1);
        }
    }
    if (!parsed_first) return false;
    rep = first_id;
    has_smt = (count > 1);
    return true;
}

inline bool read_first_sibling_group(uint32_t cpu, uint32_t& rep, bool& has_smt) {
    std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(cpu) +
                    "/topology/thread_siblings_list");
    if (!f) return false;
    std::string line;
    if (!std::getline(f, line) || line.empty()) return false;
    return parse_sibling_list(line, cpu, rep, has_smt);
}

inline std::vector<uint32_t> collect_allowed_cpus() {
    std::vector<uint32_t> allowed;
    cpu_set_t set;
    if (sched_getaffinity(0, sizeof(set), &set) != 0) {
        return allowed;
    }
    for (uint32_t i = 0; i < CPU_SETSIZE; ++i) {
        if (CPU_ISSET(static_cast<int>(i), &set)) {
            allowed.push_back(i);
        }
    }
    return allowed;
}

inline uint64_t read_cpu_capacity(uint32_t cpu) {
    uint64_t cap = 0;
    const std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(cpu);
    if (!read_uint_file(base + "/cpu_capacity", cap)) {
        read_uint_file(base + "/cpufreq/cpuinfo_max_freq", cap);
    }
    return cap;
}

inline void classify_linux_hybrid(
    CpuTopology& t,
    std::vector<LinuxCoreRep>& cores) {
    uint64_t min_cap = UINT64_MAX;
    uint64_t max_cap = 0;
    for (const auto& cr : cores) {
        if (cr.capacity == 0) continue;
        min_cap = std::min(min_cap, cr.capacity);
        max_cap = std::max(max_cap, cr.capacity);
    }
    if (min_cap == UINT64_MAX || max_cap <= min_cap) {
        return;
    }
    t.hybrid = true;
    std::stable_sort(cores.begin(), cores.end(),
                     [](const LinuxCoreRep& a, const LinuxCoreRep& b) {
                         return a.capacity < b.capacity;
                     });
    for (const auto& cr : cores) {
        if (cr.capacity < max_cap) ++t.e_core_count;
    }
}

inline void finalize_linux_cores(
    CpuTopology& t,
    const std::map<uint32_t, LinuxCoreRep>& phys_map) {
    std::vector<LinuxCoreRep> cores;
    cores.reserve(phys_map.size());
    for (const auto& [_, cr] : phys_map) {
        cores.push_back(cr);
    }
    classify_linux_hybrid(t, cores);
    t.num_physical = static_cast<uint32_t>(cores.size());
    t.worker_order.reserve(cores.size());
    for (const auto& cr : cores) {
        t.worker_order.push_back(cr.logical);
    }
}

inline void detect_cpu_topology_linux(CpuTopology& t) {
    std::vector<uint32_t> allowed = collect_allowed_cpus();
    if (allowed.empty()) return;

    t.num_logical = static_cast<uint32_t>(allowed.size());
    std::map<uint32_t, LinuxCoreRep> phys_map;
    bool sysfs_ok = false;

    for (uint32_t cpu : allowed) {
        uint32_t rep = cpu;
        bool has_smt = false;
        if (read_first_sibling_group(cpu, rep, has_smt)) {
            sysfs_ok = true;
            t.smt_present = t.smt_present || has_smt;
        }
        if (phys_map.find(rep) == phys_map.end()) {
            phys_map.emplace(rep, LinuxCoreRep{cpu, read_cpu_capacity(cpu)});
        }
    }

    if (sysfs_ok && !phys_map.empty()) {
        finalize_linux_cores(t, phys_map);
    } else {
        t.worker_order = std::move(allowed);
        t.num_physical = t.num_logical;
    }
}
#endif

} // namespace detail

inline CpuTopology detect_cpu_topology() {
    CpuTopology t{};
#if defined(_WIN32)
    detail::detect_cpu_topology_windows(t);
#elif defined(__linux__)
    detail::detect_cpu_topology_linux(t);
#endif
    return t;
}

} // namespace octulip::core
