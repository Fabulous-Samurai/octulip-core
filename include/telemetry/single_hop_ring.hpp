#pragma once

// ============================================================================
// include/telemetry/single_hop_ring.hpp — 56B Single-Hop Inline-Turn SPSC Ring
//
// Zero shared head_/tail_ cache lines: each 64B slot co-locates its monotonic
// turn counter with a 56B inline payload so every handoff traverses exactly
// one MESI cache-line transfer.
// ============================================================================

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>
#include <vector>

namespace octulip::telemetry {

template <typename T>
class SingleHopRing {
    static_assert(sizeof(T) <= 56 && std::is_trivially_copyable_v<T>,
                  "SingleHopRing requires trivially copyable T with sizeof(T) <= 56");

    struct alignas(64) Slot {
        std::atomic<std::uint64_t> turn{0}; // even = producer owns, odd = consumer owns
        alignas(8) std::array<std::byte, 56> payload{};
    };
    static_assert(sizeof(Slot) == 64 && alignof(Slot) == 64,
                  "SingleHopRing::Slot must occupy exactly one 64B cache line");

public:
    explicit SingleHopRing(std::size_t capacity)
        : capacity_(normalize_capacity(capacity)),
          mask_(capacity_ > 0 ? capacity_ - 1 : 0),
          shift_(capacity_ > 0 ? static_cast<unsigned int>(std::countr_zero(capacity_)) : 0u),
          slots_(capacity_),
          data_(slots_.data()) {}

    SingleHopRing(const SingleHopRing&)            = delete;
    SingleHopRing& operator=(const SingleHopRing&) = delete;
    SingleHopRing(SingleHopRing&&)                 = delete;
    SingleHopRing& operator=(SingleHopRing&&)      = delete;

    [[nodiscard]] bool push(const T& item) noexcept {
        if (capacity_ == 0) [[unlikely]] {
            return false;
        }
        const std::uint64_t seq = prod_seq_;
        const std::size_t idx = static_cast<std::size_t>(seq) & mask_;
        const std::uint64_t expected = (seq >> shift_) << 1U;
        Slot& slot = data_[idx];
        if (slot.turn.load(std::memory_order_acquire) != expected) [[unlikely]] {
            return false;
        }
        std::memcpy(slot.payload.data(), &item, sizeof(T));
        slot.turn.store(expected + 1ULL, std::memory_order_release);
        prod_seq_ = seq + 1ULL;
        return true;
    }

    [[nodiscard]] bool pop(T& out) noexcept {
        if (capacity_ == 0) [[unlikely]] {
            return false;
        }
        const std::uint64_t seq = cons_seq_;
        const std::size_t idx = static_cast<std::size_t>(seq) & mask_;
        const std::uint64_t expected = ((seq >> shift_) << 1U) + 1ULL;
        Slot& slot = data_[idx];
        if (slot.turn.load(std::memory_order_acquire) != expected) [[unlikely]] {
            return false;
        }
        std::memcpy(&out, slot.payload.data(), sizeof(T));
        slot.turn.store(expected + 1ULL, std::memory_order_release);
        cons_seq_ = seq + 1ULL;
        return true;
    }

    [[nodiscard]] std::size_t capacity() const noexcept {
        return capacity_;
    }

private:
    [[nodiscard]] static constexpr std::size_t normalize_capacity(std::size_t capacity) noexcept {
        constexpr std::size_t kMaxPowerOfTwo =
            std::size_t{1} << (std::numeric_limits<std::size_t>::digits - 1);
        if (capacity == 0 || capacity > kMaxPowerOfTwo) {
            return 0;
        }
        const std::size_t n = std::bit_ceil(capacity);
        if (n > (std::numeric_limits<std::size_t>::max() / sizeof(Slot))) {
            return 0;
        }
        return n;
    }

    alignas(64) const std::size_t capacity_{0};
    const std::size_t mask_{0};
    const unsigned int shift_{0};
    std::vector<Slot> slots_{};
    Slot* const data_{nullptr};
    alignas(64) std::uint64_t prod_seq_{0};
    alignas(64) std::uint64_t cons_seq_{0};
};

} // namespace octulip::telemetry
