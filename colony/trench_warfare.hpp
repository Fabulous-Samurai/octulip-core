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
    void transfer(security::SecureCacheCell& cell, CovalentBond<64>& target_ring) noexcept {
        security::HardenedCodec::encode_cell(
            cell.payload.raw.data(), cell, key_low_, key_high_,
            cell.header.sequence_id, cell.header.pool_meta
        );
        target_ring.push(cell);
    }

    // Şifreli veriyi çöz ve bütünlüğünü doğrula (Auth Tag)
    bool receive(security::SecureCacheCell& cell, CovalentBond<64>& source_ring) noexcept {
        if (!source_ring.pop(cell)) {
            return false;
        }
        return security::HardenedCodec::decode_cell(cell, cell.payload.raw.data(), key_low_, key_high_);
    }
};

} // namespace octulip::colony
