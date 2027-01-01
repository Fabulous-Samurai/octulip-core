#pragma once

#include "../security/secure_cache_cell.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <bit>

namespace octulip::protocol {

template <size_t WINDOW_SIZE = 16>
    requires (std::has_single_bit(WINDOW_SIZE)) // Pencere boyutu 2'nin kuvveti olmalıdır
class alignas(64) ReorderBuffer {
public:
    static constexpr size_t MASK = WINDOW_SIZE - 1;

    enum class SlotState : uint8_t {
        Empty = 0,
        Writing = 1,
        Ready = 2,
        Reading = 3
    };

    struct alignas(64) Slot {
        security::SecureCacheCell cell;
        std::atomic<uint32_t> sequence_id{0};
        std::atomic<uint8_t> state{static_cast<uint8_t>(SlotState::Empty)};
    };

private:
    alignas(64) std::array<Slot, WINDOW_SIZE> buffer_{};
    alignas(64) std::atomic<uint32_t> expected_seq_{1};

    static_assert(sizeof(security::SecureCacheCell) == 64 &&
                      alignof(security::SecureCacheCell) >= alignof(uint64_t),
                  "SecureCacheCell must be 64B and at least 8B aligned");

    static void wipe_slot(Slot& slot) noexcept {
        auto* p = reinterpret_cast<volatile uint64_t*>(&slot.cell);
        for (size_t i = 0; i < sizeof(slot.cell) / sizeof(uint64_t); ++i) {
            p[i] = 0ULL;
        }
        slot.sequence_id.store(0, std::memory_order_relaxed);
    }

public:
    constexpr ReorderBuffer() noexcept = default;
    explicit constexpr ReorderBuffer(uint32_t initial_expected_seq) noexcept
        : expected_seq_{initial_expected_seq == 0 ? 1u : initial_expected_seq} {}

    // Asenkron paket alma (TLA+: ReceivePacket)
    // Dönen değer: Paket [1, UINT32_MAX - 1] ve pencere sınırları içinde başarıyla kabul edildi mi?
    [[nodiscard]] bool receive_packet(const security::SecureCacheCell& cell) noexcept {
        const uint32_t seq = cell.header.sequence_id;
        if (seq >= std::numeric_limits<uint32_t>::max()) {
            return false;
        }

        // TLA+ Kuralı: expected < UINT32_MAX, seq >= expected && seq < expected + WindowSize
        if (const uint32_t expected = expected_seq_.load(std::memory_order_acquire);
            expected >= std::numeric_limits<uint32_t>::max() ||
            seq < expected ||
            static_cast<uint64_t>(seq) >=
                static_cast<uint64_t>(expected) + static_cast<uint64_t>(WINDOW_SIZE)) {
            return false; // Pencere dışı, sınır üstü veya bayat paket
        }

        const size_t slot_idx = seq & MASK;
        Slot& target_slot = buffer_[slot_idx];

        // TTAS ön-kontrol: dolu/meşgul slotta gereksiz RFO/CAS invalidation fırtınasını önle.
        if (target_slot.state.load(std::memory_order_relaxed) != static_cast<uint8_t>(SlotState::Empty)) [[unlikely]] {
            return false;
        }
        // Slot yalnizca Empty durumundaysa tek bir atomik CAS ile sahiplen
        if (auto expected_state = static_cast<uint8_t>(SlotState::Empty); !target_slot.state.compare_exchange_strong(
                expected_state,
                static_cast<uint8_t>(SlotState::Writing),
                std::memory_order_acquire,
                std::memory_order_relaxed)) {
            return false;
        }

        // CAS sonrasi pencere kaymis olabilir: bayat seq'in slotu kilitlemesini onle.
        if (const uint32_t expected_now = expected_seq_.load(std::memory_order_acquire);
            expected_now >= std::numeric_limits<uint32_t>::max() ||
            seq < expected_now ||
            static_cast<uint64_t>(seq) >=
                static_cast<uint64_t>(expected_now) + static_cast<uint64_t>(WINDOW_SIZE)) {
            target_slot.state.store(static_cast<uint8_t>(SlotState::Empty), std::memory_order_release);
            return false;
        }

        // Veriyi kopyala ve slotu Ready olarak yayinla
        target_slot.cell = cell;
        target_slot.sequence_id.store(seq, std::memory_order_relaxed);
        target_slot.state.store(static_cast<uint8_t>(SlotState::Ready), std::memory_order_release);

        return true;
    }

    // Tüketiciye sıradaki paketi teslim etme (TLA+: CommitNextPacket)
    // Sıradaki paket hazırsa döner, değilse std::nullopt
    [[nodiscard]] std::optional<security::SecureCacheCell> commit_next() noexcept {
        const uint32_t expected = expected_seq_.load(std::memory_order_acquire);
        if (expected >= std::numeric_limits<uint32_t>::max()) {
            return std::nullopt;
        }
        const size_t slot_idx = expected & MASK;
        Slot& target_slot = buffer_[slot_idx];

        // TTAS ön-kontrol: boş slotta polling yapan tüketicinin gereksiz RFO üretmesini önle.
        if (target_slot.state.load(std::memory_order_relaxed) != static_cast<uint8_t>(SlotState::Ready)) {
            return std::nullopt;
        }
        if (auto expected_state = static_cast<uint8_t>(SlotState::Ready); !target_slot.state.compare_exchange_strong(
                expected_state,
                static_cast<uint8_t>(SlotState::Reading),
                std::memory_order_acquire,
                std::memory_order_relaxed)) {
            return std::nullopt; // Sıradaki paket henüz gelmedi
        }

        // Güvenlik doğrulaması: Slot'taki seq beklenen ile tam eşleşmeli.
        // Bayat paket (< expected) gelmişse slotu temizleyip Empty yaparak livelock'ı önle.
        if (const uint32_t slot_seq = target_slot.sequence_id.load(std::memory_order_relaxed); slot_seq != expected) {
            if (slot_seq < expected) {
                wipe_slot(target_slot);
                target_slot.state.store(static_cast<uint8_t>(SlotState::Empty), std::memory_order_release);
            } else {
                target_slot.state.store(static_cast<uint8_t>(SlotState::Ready), std::memory_order_release);
            }
            return std::nullopt;
        }

        security::SecureCacheCell committed_cell = target_slot.cell;

        // Slotu sıfırla, pencereyi kaydır ve ancak ondan sonra slotu serbest bırak.
        wipe_slot(target_slot);
        expected_seq_.store(expected + 1, std::memory_order_release);
        target_slot.state.store(static_cast<uint8_t>(SlotState::Empty), std::memory_order_release);

        return committed_cell;
    }

    [[nodiscard]] uint32_t get_expected_seq() const noexcept {
        return expected_seq_.load(std::memory_order_acquire);
    }
};

} // namespace octulip::protocol
