#pragma once

#include "include/config.hpp"
#include "security/secure_cache_cell.hpp" // Doğrudan SecureCacheCell kullanacağız
#include "security/hardened_codec.hpp"
#include <atomic>
#include <array>
#include <cstdint>

namespace octulip::colony {

// KOVALENT BAĞ (Covalent Bond)
// Aynı Hücre (Worker Sphere) içindeki atomlar arası Lock-Free iletişim hattı.
// Doğrudan SecureCacheCell (64 byte) nesneleri üzerinden çalışır.
template <size_t Capacity>
class alignas(64) CovalentBond {
    static_assert(Capacity > 0, "CovalentBond Capacity must be greater than zero");
private:
    // Bir Slot tam olarak 64 bayt olacak (1 L1 Cache Line)
    struct alignas(64) Slot {
        std::atomic<uint32_t> sequence{0};
        security::SecureCacheCell cell{};
    };

    alignas(64) std::array<Slot, Capacity> buffer_;
    alignas(64) std::atomic<uint32_t> head_{0};
    alignas(64) std::atomic<uint32_t> tail_{0};

public:
    CovalentBond() noexcept {
        for (size_t i = 0; i < Capacity; ++i) {
            buffer_[i].sequence.store(static_cast<uint32_t>(i), std::memory_order_relaxed);
        }
    }

    // Veriyi halkaya koy (Üretici)
    bool push(const security::SecureCacheCell& data) noexcept {
        uint32_t pos = head_.load(std::memory_order_relaxed);
        Slot& slot = buffer_[pos % Capacity];
        uint32_t seq = slot.sequence.load(std::memory_order_acquire);

        if (seq == pos) {
            slot.cell = data;
            slot.sequence.store(pos + 1, std::memory_order_release);
            head_.store(pos + 1, std::memory_order_relaxed);
            return true;
        }
        return false; // Tampon dolu
    }

    // Veriyi halkadan al (Tüketici)
    bool pop(security::SecureCacheCell& out_data) noexcept {
        uint32_t pos = tail_.load(std::memory_order_relaxed);
        Slot& slot = buffer_[pos % Capacity];
        uint32_t seq = slot.sequence.load(std::memory_order_acquire);

        if (seq == pos + 1) {
            out_data = slot.cell;
            slot.sequence.store(pos + Capacity, std::memory_order_release);
            tail_.store(pos + 1, std::memory_order_relaxed);
            return true;
        }
        return false; // Tampon boş
    }
};

// İYONİK BAĞ (Ionic Bond)
// Farklı Küreler (Siperler) arası izole ve kriptolu iletişim.
class IonicBond {
private:
    uint64_t key_low_;
    uint64_t key_high_;

public:
    IonicBond(uint64_t k_low, uint64_t k_high) : key_low_(k_low), key_high_(k_high) {}

    // Veriyi şifreleyip diğer siperin tamponuna bas
    bool transfer(security::SecureCacheCell& cell, CovalentBond<64>& target_ring) noexcept {
        const std::array<uint8_t, 48> plain = cell.payload.raw;
        const uint32_t sequence_id = cell.header.sequence_id;
        const uint16_t pool_meta = cell.header.pool_meta;
        security::SecureCacheCell encoded{};
        security::HardenedCodec::encode_cell(
            plain.data(), encoded, key_low_, key_high_,
            sequence_id, pool_meta
        );
        cell = encoded;
        return target_ring.push(cell);
    }

    // Şifreli veriyi çöz ve bütünlüğünü doğrula (Auth Tag)
    bool receive(security::SecureCacheCell& cell, CovalentBond<64>& source_ring) noexcept {
        if (!source_ring.pop(cell)) {
            return false;
        }
        std::array<uint8_t, 48> plain{};
        if (!security::HardenedCodec::decode_cell(cell, plain.data(), key_low_, key_high_)) {
            return false;
        }
        cell.payload.raw = plain;
        return true;
    }
};

} // namespace octulip::colony
