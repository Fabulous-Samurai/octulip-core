#pragma once

#include "../security/secure_cache_cell.hpp"
#include <array>
#include <atomic>
#include <cstdint>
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

public:
    constexpr ReorderBuffer() noexcept = default;

    // Asenkron paket alma (TLA+: ReceivePacket)
    // Dönen değer: Paket pencere sınırları içinde başarıyla kabul edildi mi?
    [[nodiscard]] bool receive_packet(const security::SecureCacheCell& cell) noexcept {
        const uint32_t seq = cell.header.sequence_id;
        const uint32_t expected = expected_seq_.load(std::memory_order_acquire);

        // TLA+ Kuralı: seq >= expected && seq < expected + WindowSize
        if (seq < expected || seq >= expected + WINDOW_SIZE) {
            return false; // Pencere dışı veya bayat paket
        }

        const size_t slot_idx = seq & MASK;
        Slot& target_slot = buffer_[slot_idx];

        // Slot yalnizca Empty durumundaysa tek bir atomik CAS ile sahiplen
        uint8_t expected_state = static_cast<uint8_t>(SlotState::Empty);
        if (!target_slot.state.compare_exchange_strong(
                expected_state,
                static_cast<uint8_t>(SlotState::Writing),
                std::memory_order_acquire,
                std::memory_order_relaxed)) {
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
        const uint32_t expected = expected_seq_.load(std::memory_order_relaxed);
        const size_t slot_idx = expected & MASK;
        Slot& target_slot = buffer_[slot_idx];

        uint8_t expected_state = static_cast<uint8_t>(SlotState::Ready);
        if (!target_slot.state.compare_exchange_strong(
                expected_state,
                static_cast<uint8_t>(SlotState::Reading),
                std::memory_order_acquire,
                std::memory_order_relaxed)) {
            return std::nullopt; // Sıradaki paket henüz gelmedi
        }

        // Güvenlik doğrulaması: Slot'taki seq beklenen ile tam eşleşmeli
        if (target_slot.sequence_id.load(std::memory_order_relaxed) != expected) {
            target_slot.state.store(static_cast<uint8_t>(SlotState::Ready), std::memory_order_release);
            return std::nullopt;
        }

        security::SecureCacheCell committed_cell = target_slot.cell;

        // Slotu sıfırla ve pencereyi kaydır
        target_slot.state.store(static_cast<uint8_t>(SlotState::Empty), std::memory_order_release);
        expected_seq_.store(expected + 1, std::memory_order_release);

        return committed_cell;
    }

    [[nodiscard]] uint32_t get_expected_seq() const noexcept {
        return expected_seq_.load(std::memory_order_acquire);
    }
};

} // namespace octulip::protocol
