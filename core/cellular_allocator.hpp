#pragma once

#include "include/config.hpp"
#include <cstdint>
#include <cstddef>
#include <atomic>
#include <cstring>
#include <vector>

namespace octulip::core {

// Hücresel Ping-Pong Allocator (Fraktal Balon)
//
// v1.8.x KRİTİK DÜZELTME — İKİ HEAP OVERFLOW (test_adaptive_allocator'ın
// 0xC0000374 / 0xC0000005 / 0xC0000409 üçlüsünün kök nedeni):
//
//   Bug 1 (swap_banks): clear, current_capacity_ ile yapılıyordu; ama o bank
//     fiziksel olarak daha küçük olabiliyordu (inflate yalnızca YAZMA
//     hedefini büyütür). Örn: inflate(1024) sonrası swap -> 256B'lik banka
//     1024B memset -> 768B heap overflow.
//   Bug 2 (allocate): sinir kontrolü current_capacity_ ile yapılıyordu;
//     swap sonrası küçük bankaya current_capacity_ kadar yazılabiliyordu.
//
//   Yeni model: her bankın FİZİKSEL boyutu ayrı izlenir (size_a_/size_b_);
//   allocate() sınırı ve swap memset'i HER ZAMAN ilgili bankın kendi
//   boyutunu kullanır. inflate/deflate yalnızca YAZMA HEDEFİ bankada
//   çalışır — okuyan taraf hiç bölünmez.
//
// SÖZLEŞME:
//  1) allocate() dönen işaretçiler sonraki inflate/deflate/swap ile
//     geçersizleşebilir (std::vector realloc) — frame sınırında kullanın.
//  2) inflate/deflate noexcept; bad_alloc içte yakalanır, bool döner.
//     Kurucu noexcept DEĞİL (bad_alloc çağırana düşer, terminate yok).
//  3) get_capacity() = YAZMA HEDEFİ bankanın fiziksel boyutu.
//  4) swap_banks(clear=true): yeni yazma hedefine dönen banka kendi
//     boyutunda sıfırlanır.
template <size_t InitialBankSizeBytes>
class CellularAllocator {
private:
    alignas(64) std::vector<uint8_t> bank_a_;
    alignas(64) std::vector<uint8_t> bank_b_;

    alignas(64) std::atomic<bool> is_bank_a_active_{true}; // true: a okunur, b'ye yazılır
    size_t offset_a_{0};
    size_t offset_b_{0};

    size_t size_a_;  // bank_a_ FİZİKSEL boyutu
    size_t size_b_;  // bank_b_ FİZİKSEL boyutu

    std::vector<uint8_t>& write_bank() noexcept {
        return is_bank_a_active_.load(std::memory_order_relaxed) ? bank_b_ : bank_a_;
    }
    [[nodiscard]] size_t write_size() const noexcept {
        return is_bank_a_active_.load(std::memory_order_relaxed) ? size_b_ : size_a_;
    }
    void set_write_size(size_t s) noexcept {
        if (is_bank_a_active_.load(std::memory_order_relaxed)) size_b_ = s;
        else                                                   size_a_ = s;
    }

public:
    CellularAllocator()
        : size_a_(InitialBankSizeBytes), size_b_(InitialBankSizeBytes) {
        bank_a_.resize(size_a_);
        bank_b_.resize(size_b_);
        std::memset(bank_a_.data(), 0, size_a_);
        std::memset(bank_b_.data(), 0, size_b_);
    }

    // Kapasiteyi dinamik olarak artır (Şişirme - Inflate)
    // Yalnızca YAZMA HEDEFİ banka büyütülür; okunan banka hiç bölünmez.
    // DÖNÜŞ: true = başarı | false = tahsis başarısız (bad_alloc yakalandı).
    [[nodiscard]] bool inflate(size_t new_capacity_bytes) noexcept {
        const size_t old = write_size();
        if (new_capacity_bytes <= old) return true;
        std::vector<uint8_t>& wb = write_bank();
        try {
            const size_t prev = wb.size();
            wb.resize(new_capacity_bytes);
            std::memset(wb.data() + prev, 0, new_capacity_bytes - prev);
        } catch (...) {
            return false; // tahsis başarısız — state değişmedi
        }
        set_write_size(new_capacity_bytes);
        return true;
    }

    // Kapasiteyi dinamik olarak azalt (Söndürme - Deflate)
    [[nodiscard]] bool deflate(size_t new_capacity_bytes) noexcept {
        const size_t cur = write_size();
        if (new_capacity_bytes >= cur || new_capacity_bytes == 0) return true;
        std::vector<uint8_t>& wb = write_bank();
        try {
            wb.resize(new_capacity_bytes);
            set_write_size(new_capacity_bytes);
            wb.shrink_to_fit();
        } catch (...) {
            return false;
        }
        return true;
    }

    // Yazma hedefi bankadan tahsis — sınır O BANKIN kendi fiziksel boyutu.
    [[nodiscard]] void* allocate(size_t size) noexcept {
        const auto advance_offset = [](size_t offset) noexcept -> size_t {
            constexpr size_t kAlignMask = 63;
            return (offset > (~size_t{0}) - kAlignMask)
                ? (~size_t{0})
                : ((offset + kAlignMask) & ~kAlignMask);
        };

        if (is_bank_a_active_.load(std::memory_order_relaxed)) {
            if (offset_b_ > size_b_ || size > (size_b_ - offset_b_)) return nullptr;
            void* ptr = bank_b_.data() + offset_b_;
            offset_b_ = advance_offset(offset_b_ + size);
            return ptr;
        } else {
            if (offset_a_ > size_a_ || size > (size_a_ - offset_a_)) return nullptr;
            void* ptr = bank_a_.data() + offset_a_;
            offset_a_ = advance_offset(offset_a_ + size);
            return ptr;
        }
    }

    [[nodiscard]] const void* get_active_data() const noexcept {
        return is_bank_a_active_.load(std::memory_order_relaxed) ?
               static_cast<const void*>(bank_a_.data()) :
               static_cast<const void*>(bank_b_.data());
    }

    // v1.8.x FIX: clear, geçiş yapan bankın KENDİ boyutunda yapılır
    // (current_capacity_ DEĞİL — eski kod küçük bankayı büyük memset ile
    // taşıyordu).
    void swap_banks(bool clear = true) noexcept {
        if (is_bank_a_active_.load(std::memory_order_relaxed)) {
            offset_a_ = 0;
            if (clear) std::memset(bank_a_.data(), 0, size_a_);   // FIX
            is_bank_a_active_.store(false, std::memory_order_release);
        } else {
            offset_b_ = 0;
            if (clear) std::memset(bank_b_.data(), 0, size_b_);   // FIX
            is_bank_a_active_.store(true, std::memory_order_release);
        }
    }

    // YAZMA HEDEFİ bankanın fiziksel boyutu (sonraki frame'in kapasitesi).
    [[nodiscard]] size_t get_capacity() const noexcept { return write_size(); }
};

} // namespace octulip::core
