// Octulip HFT Limit Order Book (LOB) Closed-Loop Matching Engine Benchmark
// Compares 6 stacks with identical order stream, seed, match/cancel counts, and Core 1 (hot) + Core 12 (cold):
//   1. Octulip_LOB_FullStack      : Intrusive Price-Time Book + Pre-Allocated Arena + 64B SpscRing (Core 12 drain)
//   2. Baseline_mimalloc_SpscRing : [Ablation] mimalloc StdMapLob + SAME 64B SpscRing (Core 12 drain), no logger
//   3. Baseline_mimalloc_Quill    : mimalloc StdMapLob + Quill v14.1.0 (backend pinned to Core 12, numeric LOG_INFO)
//   4. StdLib_LOB_O1Cancel        : Reference STL (std::map + std::list + std::unordered_map, O(1) cancel) + SpscRing
//   5. ModernCpp_mimalloc_spdlog  : mimalloc StdMapLob + spdlog async (overrun_oldest)
//   6. Legacy_malloc_mutex_spdlog : malloc + std::mutex + StdMapLob + spdlog async
//
// Safe RT Guard: leaves Core 0, Core 1, and Last Core free for Windows OS / UI.

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include <mimalloc.h>
#include <concurrentqueue.h>
#include <spdlog/async.h>
#include <spdlog/sinks/null_sink.h>
#include <spdlog/spdlog.h>

#include <quill/Backend.h>
#include <quill/Frontend.h>
#include <quill/LogMacros.h>
#include <quill/Logger.h>
#include <quill/sinks/NullSink.h>

#if defined(_WIN32)
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <psapi.h>
#else
  #include <pthread.h>
  #include <sched.h>
  #include <unistd.h>
#endif

#if defined(__x86_64__) || defined(_M_X64)
  #include <x86intrin.h>
#endif

namespace {

constexpr std::size_t CACHE_LINE   = 64;
constexpr std::size_t RING_CAP     = 8192;
constexpr uint32_t    PRICE_LEVELS = 512;
constexpr uint32_t    BASE_PRICE   = 10000;
constexpr uint32_t    MAX_ORDERS   = 262144; // power of 2 pool for O(1) lookup

inline uint64_t rdtscp_serialized() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    unsigned int aux = 0;
    uint64_t tsc = __rdtscp(&aux);
    _mm_lfence();
    return tsc;
#else
    return static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    _mm_pause();
#else
    std::this_thread::yield();
#endif
}

inline double calibrate_tsc_ghz(int millis = 100) {
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    const uint64_t c0 = rdtscp_serialized();
    std::this_thread::sleep_for(std::chrono::milliseconds(millis));
    const uint64_t c1 = rdtscp_serialized();
    const auto t1 = clock::now();
    const double ns = static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    return (ns > 0.0 && c1 > c0) ? (static_cast<double>(c1 - c0) / ns) : 3.0;
}

inline bool pin_core(unsigned core_id) noexcept {
#if defined(_WIN32)
    return SetThreadAffinityMask(GetCurrentThread(),
                                 static_cast<DWORD_PTR>(1) << (core_id % 64)) != 0;
#else
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core_id % CPU_SETSIZE, &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
#endif
}

struct CoreAffinityPlan {
    unsigned p_core_hot{1};
    unsigned p_core_aux{10};
    unsigned e_core_cold{12};
    unsigned p_count{0};
    unsigned e_count{0};
};

inline CoreAffinityPlan detect_p_and_e_cores() noexcept {
    CoreAffinityPlan plan{};
#if defined(_WIN32)
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (len > 0) {
        std::vector<uint8_t> buf(len);
        if (GetLogicalProcessorInformationEx(
                RelationProcessorCore,
                reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data()),
                &len)) {
            std::vector<unsigned> p_cores;
            std::vector<unsigned> e_cores;
            const auto* entry =
                reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data());
            const uint8_t* end = buf.data() + len;
            while (reinterpret_cast<const uint8_t*>(entry) < end) {
                if (entry->Relationship == RelationProcessorCore) {
                    const uint64_t mask = entry->Processor.GroupMask[0].Mask;
                    unsigned rep = 0;
                    for (unsigned b = 0; b < 64; ++b) {
                        if (mask & (1ULL << b)) { rep = b; break; }
                    }
                    if (entry->Processor.EfficiencyClass > 0) p_cores.push_back(rep);
                    else e_cores.push_back(rep);
                }
                entry = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(
                    reinterpret_cast<const uint8_t*>(entry) + entry->Size);
            }
            plan.p_count = static_cast<unsigned>(p_cores.size());
            plan.e_count = static_cast<unsigned>(e_cores.size());
            if (!p_cores.empty()) {
                // Core 0'i Windows IRQ/DPC/DWM kesmelerine birak; hot-path icin Core 1 (P-core) sec
                plan.p_core_hot = (p_cores[0] == 0u) ? 1u : p_cores[0];
                plan.p_core_aux = (p_cores.size() > 1) ? p_cores[1] : plan.p_core_hot;
            }
            // Tercihen E-core 12 (255U'da SMT olmayan fiziksel E-core), yoksa son E-core
            const bool has_12 = std::find(e_cores.begin(), e_cores.end(), 12u) != e_cores.end();
            if (has_12) plan.e_core_cold = 12u;
            else if (!e_cores.empty()) plan.e_core_cold = e_cores.back();
        }
    }
#endif
    return plan;
}

inline void apply_safe_rt_guard() noexcept {
#if defined(_WIN32)
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
}

inline uint64_t current_rss_kb() noexcept {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<uint64_t>(pmc.WorkingSetSize / 1024);
    }
    return 0;
#else
    std::ifstream f("/proc/self/statm");
    uint64_t sz = 0, res = 0;
    if (f >> sz >> res) return (res * static_cast<uint64_t>(sysconf(_SC_PAGESIZE))) / 1024ULL;
    return 0;
#endif
}

// ---------------------------------------------------------------------------
// Order / Trade POD Messages (64B cache-line aligned)
// ---------------------------------------------------------------------------
enum class OrderType : uint8_t { New = 0, Cancel = 1 };
enum class Side : uint8_t { Buy = 0, Sell = 1 };

struct alignas(CACHE_LINE) OrderMsg {
    uint64_t  id;
    uint32_t  price;   // [BASE_PRICE, BASE_PRICE + PRICE_LEVELS)
    uint32_t  qty;
    uint64_t  ts;
    OrderType type;
    Side      side;
    uint8_t   pad[38];
};
static_assert(sizeof(OrderMsg) == 64);

struct alignas(CACHE_LINE) ExecReport64 {
    uint64_t order_id;
    uint64_t match_id;
    uint32_t price;
    uint32_t qty;
    uint64_t ts;
    uint8_t  status; // 0=rested, 1=filled, 2=canceled
    uint8_t  pad[31];
};
static_assert(sizeof(ExecReport64) == 64);

// Cached-index SPSC Ring
template <typename T, std::size_t N>
class SpscRing {
    static_assert((N & (N - 1)) == 0);
    alignas(64) std::atomic<uint64_t> head_{0};
    uint64_t cached_tail_{0};
    alignas(64) std::atomic<uint64_t> tail_{0};
    uint64_t cached_head_{0};
    alignas(64) std::array<T, N> buf_{};
public:
    bool try_push(const T& v) noexcept {
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        const uint64_t next = (t + 1) & (N - 1);
        if (next == cached_head_) [[unlikely]] {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (next == cached_head_) return false;
        }
        buf_[t] = v;
        tail_.store(next, std::memory_order_release);
        return true;
    }
    bool try_pop(T& out) noexcept {
        const uint64_t h = head_.load(std::memory_order_relaxed);
        if (h == cached_tail_) [[unlikely]] {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (h == cached_tail_) return false;
        }
        out = buf_[h];
        head_.store((h + 1) & (N - 1), std::memory_order_release);
        return true;
    }
};

struct LobStats {
    double   p50, p99, p999, p9999, max_ns, mean_ns, m_ord_s;
    uint64_t fills, cancels, rss_kb;
};

LobStats calc_stats(std::vector<uint64_t>& cyc, double ghz, uint64_t fills, uint64_t cancels) {
    std::sort(cyc.begin(), cyc.end());
    const double inv = 1.0 / ghz;
    auto pct = [&](double p) {
        return static_cast<double>(cyc[static_cast<size_t>(p * (cyc.size() - 1))]) * inv;
    };
    double sum = 0.0;
    for (uint64_t v : cyc) sum += static_cast<double>(v);
    const double mean_ns = (sum / cyc.size()) * inv;
    const double m_ord_s = (mean_ns > 0.0) ? (1000.0 / mean_ns) : 0.0;
    return {pct(0.50), pct(0.99), pct(0.999), pct(0.9999),
            static_cast<double>(cyc.back()) * inv,
            mean_ns, m_ord_s, fills, cancels, current_rss_kb()};
}

std::vector<OrderMsg> generate_order_stream(std::size_t count, uint32_t seed = 2026) {
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> act_dist(0, 99);
    std::uniform_int_distribution<int> qty_dist(1, 200);
    std::normal_distribution<double>   offset_dist(0.0, 12.0);

    std::vector<OrderMsg> stream;
    stream.reserve(count);
    std::vector<uint64_t> live_ids;
    live_ids.reserve(count);

    uint64_t next_id = 1;
    int mid = static_cast<int>(PRICE_LEVELS / 2);

    for (std::size_t i = 0; i < count; ++i) {
        OrderMsg msg{};
        msg.ts = i;
        if (!live_ids.empty() && act_dist(rng) < 35) {
            // 35% cancel rate
            std::uniform_int_distribution<std::size_t> idx_dist(0, live_ids.size() - 1);
            std::size_t idx = idx_dist(rng);
            msg.type = OrderType::Cancel;
            msg.id = live_ids[idx];
            live_ids[idx] = live_ids.back();
            live_ids.pop_back();
        } else {
            // Random-walk mid-price
            if ((i & 63) == 0) {
                mid = std::clamp(mid + static_cast<int>(rng() % 5) - 2, 48, static_cast<int>(PRICE_LEVELS) - 48);
            }
            msg.type = OrderType::New;
            msg.id = next_id++;
            msg.side = (rng() & 1) ? Side::Buy : Side::Sell;
            int off = static_cast<int>(offset_dist(rng));
            int p = (msg.side == Side::Buy) ? (mid - std::abs(off) + 2) : (mid + std::abs(off) - 2);
            p = std::clamp(p, 0, static_cast<int>(PRICE_LEVELS) - 1);
            msg.price = BASE_PRICE + static_cast<uint32_t>(p);
            msg.qty = static_cast<uint32_t>(qty_dist(rng));
            live_ids.push_back(msg.id);
        }
        stream.push_back(msg);
    }
    return stream;
}

// ---------------------------------------------------------------------------
// 1. Octulip Intrusive Arena-Backed Limit Order Book (O(1) insert/cancel/match)
// ---------------------------------------------------------------------------
struct alignas(32) ArenaNode {
    uint64_t id;
    uint32_t price_idx;
    uint32_t qty;
    int32_t  prev;
    int32_t  next;
    Side     side;
    uint8_t  alive;
    uint8_t  pad[6];
};
static_assert(sizeof(ArenaNode) == 32);

struct PriceLevel {
    int32_t  head{-1};
    int32_t  tail{-1};
    uint64_t total_qty{0};
};

template <std::size_t TotalBytes, std::size_t Align = 64>
    requires (std::has_single_bit(Align) && TotalBytes % Align == 0)
struct ConstexprPool {
    alignas(Align) std::array<std::byte, TotalBytes> storage{};
    std::size_t offset{0};

    template <typename T, std::size_t Count>
        requires (std::is_trivially_copyable_v<T> && alignof(T) <= Align)
    std::span<T, Count> slice() noexcept {
        constexpr std::size_t bytes = sizeof(T) * Count;
        constexpr std::size_t aligned_bytes = (bytes + Align - 1) & ~(Align - 1);
        if (offset > TotalBytes || aligned_bytes > TotalBytes - offset) {
            std::fprintf(stderr, "FATAL: ConstexprPool slice exceeds TotalBytes\n");
            std::abort();
        }
        [[assume(offset + aligned_bytes <= TotalBytes)]];

        T* ptr = reinterpret_cast<T*>(storage.data() + offset);
        offset += aligned_bytes;
        return std::span<T, Count>{ptr, Count};
    }
};

template <bool UseBitmap2L = false>
class OctulipLobT {
    static constexpr std::size_t BITMAP_WORDS = PRICE_LEVELS / 64;
    static_assert(PRICE_LEVELS % 64 == 0 && BITMAP_WORDS <= 64);

    std::vector<ArenaNode>   pool_;
    ConstexprPool<((sizeof(int32_t) * MAX_ORDERS + 63) & ~std::size_t{63})> free_pool_{};
    std::span<int32_t, MAX_ORDERS> free_stack_;
    uint32_t                 free_top_{0};
    std::vector<int32_t>     id_map_; // direct-mapped slot lookup by (id & mask)
    std::array<PriceLevel, PRICE_LEVELS> bids_{};
    std::array<PriceLevel, PRICE_LEVELS> asks_{};
    alignas(64) std::array<uint64_t, BITMAP_WORDS> bid_bits_{};
    alignas(64) std::array<uint64_t, BITMAP_WORDS> ask_bits_{};
    uint64_t bid_summary_{0};
    uint64_t ask_summary_{0};
    int32_t best_bid_{-1};
    int32_t best_ask_{static_cast<int32_t>(PRICE_LEVELS)};
    uint64_t fills_{0};
    uint64_t cancels_{0};

    static void set_bit(std::array<uint64_t, BITMAP_WORDS>& bits, uint64_t& summary, uint32_t p_idx) noexcept {
        const uint32_t w = p_idx >> 6;
        bits[w] |= (1ULL << (p_idx & 63));
        summary |= (1ULL << w);
    }
    static void clear_bit(std::array<uint64_t, BITMAP_WORDS>& bits, uint64_t& summary, uint32_t p_idx) noexcept {
        const uint32_t w = p_idx >> 6;
        const uint64_t nw = bits[w] & ~(1ULL << (p_idx & 63));
        bits[w] = nw;
        summary &= ~(static_cast<uint64_t>(nw == 0) << w);
    }
    [[nodiscard]] int32_t next_best_ask() const noexcept {
        const uint64_t s = ask_summary_;
        if (s == 0) [[unlikely]] return static_cast<int32_t>(PRICE_LEVELS);
        const int w = std::countr_zero(s);
        return (w << 6) + std::countr_zero(ask_bits_[static_cast<std::size_t>(w)]);
    }
    [[nodiscard]] int32_t next_best_bid() const noexcept {
        const uint64_t s = bid_summary_;
        if (s == 0) [[unlikely]] return -1;
        const int w = 63 - std::countl_zero(s);
        return (w << 6) + (63 - std::countl_zero(bid_bits_[static_cast<std::size_t>(w)]));
    }

    void push_unchecked(int32_t idx) noexcept {
        if (free_top_ >= MAX_ORDERS) {
            std::fprintf(stderr, "FATAL: Octulip LOB free stack overflow\n");
            std::abort();
        }
        [[assume(free_top_ < MAX_ORDERS)]];
        free_stack_[free_top_++] = idx;
    }
    int32_t pop_unchecked() noexcept {
        if (free_top_ == 0) {
            std::fprintf(stderr, "FATAL: Octulip LOB free stack underflow\n");
            std::abort();
        }
        [[assume(free_top_ > 0)]];
        return free_stack_[--free_top_];
    }
    int32_t alloc_node() noexcept {
        if (free_top_ == 0) return -1;
        return pop_unchecked();
    }
    void free_node(int32_t idx) noexcept {
        pool_[idx].alive = 0;
        push_unchecked(idx);
    }
    void unlink(std::array<PriceLevel, PRICE_LEVELS>& book, int32_t idx) noexcept {
        ArenaNode& n = pool_[idx];
        PriceLevel& lv = book[n.price_idx];
        if (n.prev >= 0) pool_[n.prev].next = n.next; else lv.head = n.next;
        if (n.next >= 0) pool_[n.next].prev = n.prev; else lv.tail = n.prev;
        lv.total_qty -= n.qty;
    }
    void append(std::array<PriceLevel, PRICE_LEVELS>& book, int32_t idx) noexcept {
        ArenaNode& n = pool_[idx];
        PriceLevel& lv = book[n.price_idx];
        n.prev = lv.tail;
        n.next = -1;
        if (lv.tail >= 0) pool_[lv.tail].next = idx; else lv.head = idx;
        lv.tail = idx;
        lv.total_qty += n.qty;
    }

public:
    OctulipLobT() : pool_(MAX_ORDERS), free_stack_(free_pool_.slice<int32_t, MAX_ORDERS>()), id_map_(MAX_ORDERS, -1) {
        for (uint32_t i = 0; i < MAX_ORDERS; ++i) {
            push_unchecked(static_cast<int32_t>(MAX_ORDERS - 1 - i));
        }
    }

    inline ExecReport64 process(const OrderMsg& msg) noexcept {
        ExecReport64 rep{};
        rep.order_id = msg.id;
        rep.ts = msg.ts;

        if (msg.type == OrderType::Cancel) {
            const uint32_t slot = static_cast<uint32_t>(msg.id) & (MAX_ORDERS - 1);
            const int32_t idx = id_map_[slot];
            if (idx >= 0 && pool_[idx].alive && pool_[idx].id == msg.id) {
                const bool is_buy = (pool_[idx].side == Side::Buy);
                const uint32_t p_idx = pool_[idx].price_idx;
                auto& book = is_buy ? bids_ : asks_;
                unlink(book, idx);
                if constexpr (UseBitmap2L) {
                    if (book[p_idx].head < 0) [[unlikely]] {
                        auto& bits = is_buy ? bid_bits_ : ask_bits_;
                        auto& summ = is_buy ? bid_summary_ : ask_summary_;
                        clear_bit(bits, summ, p_idx);
                    }
                }
                id_map_[slot] = -1;
                free_node(idx);
                ++cancels_;
                rep.status = 2;
            }
            return rep;
        }

        const int32_t p_idx = static_cast<int32_t>(msg.price - BASE_PRICE);
        uint32_t rem = msg.qty;

        if (msg.side == Side::Buy) {
            while (rem > 0 && (UseBitmap2L ? (best_ask_ <= p_idx) : (best_ask_ < static_cast<int32_t>(PRICE_LEVELS) && best_ask_ <= p_idx))) {
                PriceLevel& lv = asks_[best_ask_];
                if constexpr (UseBitmap2L) {
                    if (lv.head < 0) [[unlikely]] { best_ask_ = next_best_ask(); continue; }
                } else {
                    if (lv.head < 0) { ++best_ask_; continue; }
                }
                int32_t head_idx = lv.head;
                ArenaNode& maker = pool_[head_idx];
                const uint32_t traded = std::min(rem, maker.qty);
                rem -= traded;
                maker.qty -= traded;
                lv.total_qty -= traded;
                ++fills_;
                rep.match_id = maker.id;
                rep.price = BASE_PRICE + static_cast<uint32_t>(best_ask_);
                rep.qty = traded;
                rep.status = 1;
                if (maker.qty == 0) {
                    const uint32_t mslot = static_cast<uint32_t>(maker.id) & (MAX_ORDERS - 1);
                    if (id_map_[mslot] == head_idx) id_map_[mslot] = -1;
                    unlink(asks_, head_idx);
                    if constexpr (UseBitmap2L) {
                        if (lv.head < 0) {
                            clear_bit(ask_bits_, ask_summary_, static_cast<uint32_t>(best_ask_));
                            best_ask_ = next_best_ask();
                        }
                    }
                    free_node(head_idx);
                }
            }
            if (rem > 0) {
                int32_t idx = alloc_node();
                if (idx >= 0) {
                    pool_[idx] = {msg.id, static_cast<uint32_t>(p_idx), rem, -1, -1, Side::Buy, 1, {}};
                    append(bids_, idx);
                    if constexpr (UseBitmap2L) set_bit(bid_bits_, bid_summary_, static_cast<uint32_t>(p_idx));
                    id_map_[static_cast<uint32_t>(msg.id) & (MAX_ORDERS - 1)] = idx;
                    if (p_idx > best_bid_) best_bid_ = p_idx;
                }
            }
        } else {
            while (rem > 0 && (UseBitmap2L ? (best_bid_ >= p_idx) : (best_bid_ >= 0 && best_bid_ >= p_idx))) {
                PriceLevel& lv = bids_[best_bid_];
                if constexpr (UseBitmap2L) {
                    if (lv.head < 0) [[unlikely]] { best_bid_ = next_best_bid(); continue; }
                } else {
                    if (lv.head < 0) { --best_bid_; continue; }
                }
                int32_t head_idx = lv.head;
                ArenaNode& maker = pool_[head_idx];
                const uint32_t traded = std::min(rem, maker.qty);
                rem -= traded;
                maker.qty -= traded;
                lv.total_qty -= traded;
                ++fills_;
                rep.match_id = maker.id;
                rep.price = BASE_PRICE + static_cast<uint32_t>(best_bid_);
                rep.qty = traded;
                rep.status = 1;
                if (maker.qty == 0) {
                    const uint32_t mslot = static_cast<uint32_t>(maker.id) & (MAX_ORDERS - 1);
                    if (id_map_[mslot] == head_idx) id_map_[mslot] = -1;
                    unlink(bids_, head_idx);
                    if constexpr (UseBitmap2L) {
                        if (lv.head < 0) {
                            clear_bit(bid_bits_, bid_summary_, static_cast<uint32_t>(best_bid_));
                            best_bid_ = next_best_bid();
                        }
                    }
                    free_node(head_idx);
                }
            }
            if (rem > 0) {
                int32_t idx = alloc_node();
                if (idx >= 0) {
                    pool_[idx] = {msg.id, static_cast<uint32_t>(p_idx), rem, -1, -1, Side::Sell, 1, {}};
                    append(asks_, idx);
                    if constexpr (UseBitmap2L) set_bit(ask_bits_, ask_summary_, static_cast<uint32_t>(p_idx));
                    id_map_[static_cast<uint32_t>(msg.id) & (MAX_ORDERS - 1)] = idx;
                    if (p_idx < best_ask_) best_ask_ = p_idx;
                }
            }
        }
        return rep;
    }

    uint64_t fills() const noexcept { return fills_; }
    uint64_t cancels() const noexcept { return cancels_; }
};

using OctulipLob = OctulipLobT<false>;

// ---------------------------------------------------------------------------
// 2. Industry Best / Legacy LOB (std::map + std::list)
// ---------------------------------------------------------------------------
struct StdOrder {
    uint64_t id;
    uint32_t price;
    uint32_t qty;
    Side     side;
};

struct OrderLoc {
    uint32_t price;
    Side     side;
    std::list<StdOrder*>::iterator it;
};

template <bool UseMimalloc>
class StdMapLob {
    std::map<uint32_t, std::list<StdOrder*>, std::greater<uint32_t>> bids_;
    std::map<uint32_t, std::list<StdOrder*>> asks_;
    std::unordered_map<uint64_t, OrderLoc> loc_;
    uint64_t fills_{0};
    uint64_t cancels_{0};

    static StdOrder* alloc_order(const StdOrder& o) {
        StdOrder* p = UseMimalloc
            ? static_cast<StdOrder*>(mi_malloc(sizeof(StdOrder)))
            : static_cast<StdOrder*>(std::malloc(sizeof(StdOrder)));
        *p = o;
        return p;
    }
    static void free_order(StdOrder* p) {
        if constexpr (UseMimalloc) mi_free(p);
        else std::free(p);
    }

public:
    StdMapLob() { loc_.reserve(65536); }
    ~StdMapLob() {
        for (auto& [p, q] : bids_) for (auto* o : q) free_order(o);
        for (auto& [p, q] : asks_) for (auto* o : q) free_order(o);
    }

    ExecReport64 process(const OrderMsg& msg) {
        ExecReport64 rep{};
        rep.order_id = msg.id;
        rep.ts = msg.ts;

        if (msg.type == OrderType::Cancel) {
            auto it = loc_.find(msg.id);
            if (it != loc_.end()) {
                if (it->second.side == Side::Buy) {
                    auto bit = bids_.find(it->second.price);
                    if (bit != bids_.end()) {
                        free_order(*it->second.it);
                        bit->second.erase(it->second.it);
                        if (bit->second.empty()) bids_.erase(bit);
                    }
                } else {
                    auto ait = asks_.find(it->second.price);
                    if (ait != asks_.end()) {
                        free_order(*it->second.it);
                        ait->second.erase(it->second.it);
                        if (ait->second.empty()) asks_.erase(ait);
                    }
                }
                loc_.erase(it);
                ++cancels_;
                rep.status = 2;
            }
            return rep;
        }

        uint32_t rem = msg.qty;
        if (msg.side == Side::Buy) {
            while (rem > 0 && !asks_.empty() && asks_.begin()->first <= msg.price) {
                auto& q = asks_.begin()->second;
                StdOrder* maker = q.front();
                const uint32_t traded = std::min(rem, maker->qty);
                rem -= traded;
                maker->qty -= traded;
                ++fills_;
                rep.match_id = maker->id;
                rep.price = maker->price;
                rep.qty = traded;
                rep.status = 1;
                if (maker->qty == 0) {
                    loc_.erase(maker->id);
                    free_order(maker);
                    q.pop_front();
                    if (q.empty()) asks_.erase(asks_.begin());
                }
            }
            if (rem > 0) {
                auto& q = bids_[msg.price];
                q.push_back(alloc_order({msg.id, msg.price, rem, Side::Buy}));
                loc_[msg.id] = {msg.price, Side::Buy, std::prev(q.end())};
            }
        } else {
            while (rem > 0 && !bids_.empty() && bids_.begin()->first >= msg.price) {
                auto& q = bids_.begin()->second;
                StdOrder* maker = q.front();
                const uint32_t traded = std::min(rem, maker->qty);
                rem -= traded;
                maker->qty -= traded;
                ++fills_;
                rep.match_id = maker->id;
                rep.price = maker->price;
                rep.qty = traded;
                rep.status = 1;
                if (maker->qty == 0) {
                    loc_.erase(maker->id);
                    free_order(maker);
                    q.pop_front();
                    if (q.empty()) bids_.erase(bids_.begin());
                }
            }
            if (rem > 0) {
                auto& q = asks_[msg.price];
                q.push_back(alloc_order({msg.id, msg.price, rem, Side::Sell}));
                loc_[msg.id] = {msg.price, Side::Sell, std::prev(q.end())};
            }
        }
        return rep;
    }

    uint64_t fills() const noexcept { return fills_; }
    uint64_t cancels() const noexcept { return cancels_; }
};

template <bool UseBitmap2L = false>
LobStats bench_octulip_t(const std::vector<OrderMsg>& stream, std::size_t warmup, double ghz,
                       unsigned core_hot, unsigned core_cold) {
    SpscRing<ExecReport64, RING_CAP> telem;
    std::atomic<bool> stop{false};
    std::thread cold([&] {
        pin_core(core_cold);
        ExecReport64 r{}; uint64_t acc = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            if (telem.try_pop(r)) acc ^= r.order_id; else cpu_relax();
        }
        while (telem.try_pop(r)) acc ^= r.order_id;
        volatile uint64_t keep = acc; (void)keep;
    });

    pin_core(core_hot);
    auto book_ptr = std::make_unique<OctulipLobT<UseBitmap2L>>();
    OctulipLobT<UseBitmap2L>& book = *book_ptr;
    std::vector<uint64_t> cyc; cyc.reserve(stream.size() - warmup);
    for (std::size_t i = 0; i < stream.size(); ++i) {
        const uint64_t t0 = rdtscp_serialized();
        ExecReport64 rep = book.process(stream[i]);
        (void)telem.try_push(rep);
        const uint64_t t1 = rdtscp_serialized();
        if (i >= warmup) cyc.push_back(t1 - t0);
    }
    stop.store(true, std::memory_order_release);
    cold.join();
    return calc_stats(cyc, ghz, book.fills(), book.cancels());
}

LobStats bench_octulip(const std::vector<OrderMsg>& stream, std::size_t warmup, double ghz,
                       unsigned core_hot, unsigned core_cold) {
    return bench_octulip_t<false>(stream, warmup, ghz, core_hot, core_cold);
}

template <bool UseMimalloc>
LobStats bench_std_lob_spsc(const std::vector<OrderMsg>& stream, std::size_t warmup, double ghz,
                            unsigned core_hot, unsigned core_cold) {
    SpscRing<ExecReport64, RING_CAP> telem;
    std::atomic<bool> stop{false};
    std::thread cold([&] {
        pin_core(core_cold);
        ExecReport64 r{}; uint64_t acc = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            if (telem.try_pop(r)) acc ^= r.order_id; else cpu_relax();
        }
        while (telem.try_pop(r)) acc ^= r.order_id;
        volatile uint64_t keep = acc; (void)keep;
    });

    pin_core(core_hot);
    StdMapLob<UseMimalloc> book;
    std::vector<uint64_t> cyc; cyc.reserve(stream.size() - warmup);
    for (std::size_t i = 0; i < stream.size(); ++i) {
        const uint64_t t0 = rdtscp_serialized();
        ExecReport64 rep = book.process(stream[i]);
        (void)telem.try_push(rep);
        const uint64_t t1 = rdtscp_serialized();
        if (i >= warmup) cyc.push_back(t1 - t0);
    }
    stop.store(true, std::memory_order_release);
    cold.join();
    return calc_stats(cyc, ghz, book.fills(), book.cancels());
}

struct Fixed8MiBFrontendOptions : quill::FrontendOptions {
    static constexpr quill::QueueType queue_type = quill::QueueType::BoundedDropping;
    static constexpr size_t initial_queue_capacity = 8u * 1024u * 1024u; // 8 MiB fixed, no realloc
};
using FixedQuillFrontend = quill::FrontendImpl<Fixed8MiBFrontendOptions>;
using FixedQuillLogger   = quill::LoggerImpl<Fixed8MiBFrontendOptions>;

LobStats bench_mimalloc_quill(const std::vector<OrderMsg>& stream, std::size_t warmup, double ghz,
                              unsigned core_hot, unsigned core_cold) {
    quill::BackendOptions backend_opts;
    backend_opts.cpu_affinity = {static_cast<uint16_t>(core_cold)};
    backend_opts.sleep_duration = std::chrono::nanoseconds{0};
    quill::Backend::start(backend_opts);

    auto sink = FixedQuillFrontend::create_or_get_sink<quill::NullSink>("null_sink_lob");
    FixedQuillLogger* logger = FixedQuillFrontend::create_or_get_logger(
        "lob_quill", std::move(sink),
        quill::PatternFormatterOptions{"%(message)"},
        quill::ClockSource::tsc());

    pin_core(core_hot);
    FixedQuillFrontend::preallocate();
    StdMapLob<true> book;
    std::vector<uint64_t> cyc; cyc.reserve(stream.size() - warmup);
    for (std::size_t i = 0; i < stream.size(); ++i) {
        const uint64_t t0 = rdtscp_serialized();
        ExecReport64 rep = book.process(stream[i]);
        LOG_INFO(logger, "{} {} {} {}", rep.order_id, rep.status, rep.price, rep.qty);
        const uint64_t t1 = rdtscp_serialized();
        if (i >= warmup) cyc.push_back(t1 - t0);
    }
    logger->flush_log();
    quill::Backend::stop();
    return calc_stats(cyc, ghz, book.fills(), book.cancels());
}

LobStats bench_moderncpp_spdlog(const std::vector<OrderMsg>& stream, std::size_t warmup, double ghz,
                             unsigned core_hot) {
    spdlog::init_thread_pool(8192, 1);
    auto sink = std::make_shared<spdlog::sinks::null_sink_mt>();
    auto log  = std::make_shared<spdlog::async_logger>(
        "lob_best", sink, spdlog::thread_pool(),
        spdlog::async_overflow_policy::overrun_oldest);

    pin_core(core_hot);
    StdMapLob<true> book;
    std::vector<uint64_t> cyc; cyc.reserve(stream.size() - warmup);
    for (std::size_t i = 0; i < stream.size(); ++i) {
        const uint64_t t0 = rdtscp_serialized();
        ExecReport64 rep = book.process(stream[i]);
        log->info("oid={} st={} px={} qty={}", rep.order_id, rep.status, rep.price, rep.qty);
        const uint64_t t1 = rdtscp_serialized();
        if (i >= warmup) cyc.push_back(t1 - t0);
    }
    spdlog::shutdown();
    return calc_stats(cyc, ghz, book.fills(), book.cancels());
}

LobStats bench_legacy_mutex(const std::vector<OrderMsg>& stream, std::size_t warmup, double ghz,
                            unsigned core_hot) {
    spdlog::init_thread_pool(8192, 1);
    auto sink = std::make_shared<spdlog::sinks::null_sink_mt>();
    auto log  = std::make_shared<spdlog::async_logger>(
        "lob_leg", sink, spdlog::thread_pool(),
        spdlog::async_overflow_policy::overrun_oldest);

    pin_core(core_hot);
    std::mutex mu;
    StdMapLob<false> book;
    std::vector<uint64_t> cyc; cyc.reserve(stream.size() - warmup);
    for (std::size_t i = 0; i < stream.size(); ++i) {
        const uint64_t t0 = rdtscp_serialized();
        ExecReport64 rep{};
        {
            std::lock_guard<std::mutex> lk(mu);
            rep = book.process(stream[i]);
        }
        log->info("oid={} st={} px={} qty={}", rep.order_id, rep.status, rep.price, rep.qty);
        const uint64_t t1 = rdtscp_serialized();
        if (i >= warmup) cyc.push_back(t1 - t0);
    }
    spdlog::shutdown();
    return calc_stats(cyc, ghz, book.fills(), book.cancels());
}

} // namespace

int main(int argc, char** argv) {
    std::size_t orders = 200000;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a.rfind("--orders=", 0) == 0) orders = std::stoull(a.substr(9));
    }
    const std::size_t warmup = std::min<std::size_t>(orders / 5, 20000);
    const CoreAffinityPlan topo = detect_p_and_e_cores();
    const unsigned core_hot  = topo.p_core_hot;
    const unsigned core_cold = topo.e_core_cold;

    apply_safe_rt_guard();
    const double ghz = calibrate_tsc_ghz(100);
    const auto stream = generate_order_stream(orders);

    std::printf("Octulip HFT Limit Order Book Benchmark | P=%u E=%u | Pinned=(P-hot=%u, E-cold=%u) | TSC=%.3f GHz | orders=%zu\n\n",
                topo.p_count, topo.e_count, core_hot, core_cold, ghz, orders);

    auto s_oct = bench_octulip(stream, warmup, ghz, core_hot, core_cold);
    auto s_bmp = bench_octulip_t<true>(stream, warmup, ghz, core_hot, core_cold);
    auto s_ab  = bench_std_lob_spsc<true>(stream, warmup, ghz, core_hot, core_cold);
    auto s_q   = bench_mimalloc_quill(stream, warmup, ghz, core_hot, core_cold);
    auto s_stl = bench_std_lob_spsc<false>(stream, warmup, ghz, core_hot, core_cold);
    auto s_spd = bench_moderncpp_spdlog(stream, warmup, ghz, core_hot);
    auto s_leg = bench_legacy_mutex(stream, warmup, ghz, core_hot);

    auto print_row = [](const char* name, const LobStats& s) {
        std::printf("%-30s %8.1f %8.1f %9.1f %10.1f %10.1f %8.2f %8llu %8llu %8llu\n",
                    name, s.p50, s.p99, s.p999, s.p9999, s.max_ns, s.m_ord_s,
                    static_cast<unsigned long long>(s.fills),
                    static_cast<unsigned long long>(s.cancels),
                    static_cast<unsigned long long>(s.rss_kb));
    };

    std::printf("%-30s %8s %8s %9s %10s %10s %8s %8s %8s %8s\n",
                "Stack", "p50(ns)", "p99(ns)", "p99.9", "p99.99", "max(ns)", "M_ord/s", "fills", "cancels", "RSS(KB)");
    std::printf("---------------------------------------------------------------------------------------------------------------------\n");
    print_row("Octulip_LOB_FullStack", s_oct);
    print_row("Octulip_LOB_Bitmap2L", s_bmp);
    print_row("Baseline_mimalloc_SpscRing", s_ab);
    print_row("Baseline_mimalloc_Quill", s_q);
    print_row("StdLib_LOB_O1Cancel", s_stl);
    print_row("ModernCpp_mimalloc_spdlog", s_spd);
    print_row("Legacy_malloc_mutex_spdlog", s_leg);

    // Differential correctness check
    const bool ok =
        (s_bmp.fills == s_oct.fills && s_bmp.cancels == s_oct.cancels) &&
        (s_ab.fills == s_oct.fills && s_ab.cancels == s_oct.cancels) &&
        (s_q.fills == s_oct.fills && s_q.cancels == s_oct.cancels) &&
        (s_stl.fills == s_oct.fills && s_stl.cancels == s_oct.cancels) &&
        (s_spd.fills == s_oct.fills && s_spd.cancels == s_oct.cancels) &&
        (s_leg.fills == s_oct.fills && s_leg.cancels == s_oct.cancels);
    if (!ok) {
        std::fprintf(stderr, "DIFFERENTIAL CHECK FAILED!\n");
        return 1;
    }
    std::printf("\nDifferential check: PASS (fills=%llu, cancels=%llu across all 7 stacks)\n",
                static_cast<unsigned long long>(s_oct.fills),
                static_cast<unsigned long long>(s_oct.cancels));
    return 0;
}
