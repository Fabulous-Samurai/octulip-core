#pragma once

#include "task.h"
#include <atomic>
#include <memory>
#include <cstdint>
#include <cstddef>
#include <stdexcept>

namespace octulip::core {

// ============================================================================
// Chase-Lev Work-Stealing Deque (Lev & Herlihy 2005 — düzeltilmiş varyant)
//
// v1.8.0 FIX — GÖREV DUPLİKASYONU BUG'I (benchmark 3b EXPECT_EQ yakaladı):
//
//   Eski pop() son-eleman yarışında CAS kaybedildiğinde bottom'u "t + 1"
//   ile geri yüklüyordu. Ancak compare_exchange_strong başarısız olduğunda
//   ilk parametresini (t) GÜNCEL top değeriyle üzerine yazar. Böylece:
//
//     bottom = (güncel top) + 1  ->  FANTOM eleman!
//
//   Fantom slot, bir sonraki pop()/steal() çağrısında STALE görev olarak
//   dağıtılırdı -> aynı görev ikinci kez çalıştırılıyordu (20k görevde
//   +1..+3 fazla execute gözlemlendi; üretimde double-exec demek).
//
//   DÜZELTME: CAS sonrası her iki dalda da bottom = b + 1 (orijinal değer).
//
//   NOT: Bu bir veri yarışı DEĞİLDİR (tüm erişimler doğru sıralı atomik).
//   Algoritmik durum bozulmasıdır — TSAN bu hatayı göremez; yalnızca
//   sayaç-tabanlı tutarlılık testleri (submit vs execute sayımı) yakalar.
// ============================================================================
class alignas(64) ChaseLevDeque {
public:
    static constexpr size_t DEFAULT_CAPACITY = 262144; // 256K Slot

    struct alignas(64) Cell {
        OctulipTask task{};
    };

    explicit ChaseLevDeque(size_t capacity = DEFAULT_CAPACITY)
        : buffer_mask_(capacity - 1),
          buffer_(std::make_unique<Cell[]>(capacity)),
          top_(0),
          bottom_(0) {
        if (capacity == 0 || (capacity & (capacity - 1)) != 0) {
            throw std::invalid_argument("Capacity must be a power of 2");
        }
    }

    ~ChaseLevDeque() = default;

    ChaseLevDeque(const ChaseLevDeque&) = delete;
    ChaseLevDeque& operator=(const ChaseLevDeque&) = delete;

    // Owner push (LIFO tarafı). Yalnızca sahibi çağırır (single producer).
    bool push(const OctulipTask& task) noexcept {
        int64_t b = bottom_.load(std::memory_order_relaxed);
        int64_t t = top_.load(std::memory_order_acquire);

        // Kapasite kontrolü (signed ile güvenli)
        if (b - t >= static_cast<int64_t>(buffer_mask_ + 1)) {
            return false;
        }

        buffer_[b & buffer_mask_].task = task;
        bottom_.store(b + 1, std::memory_order_release);
        return true;
    }

    // Owner pop (LIFO). Yalnızca sahibi çağırır (single consumer).
    bool pop(OctulipTask& task) noexcept {
        int64_t b = bottom_.load(std::memory_order_relaxed) - 1;
        bottom_.store(b, std::memory_order_relaxed);

        // Owner'ın bottom decrement'i ile thief'in top CAS'ini serialleştir.
        std::atomic_thread_fence(std::memory_order_seq_cst);

        int64_t t = top_.load(std::memory_order_acquire);

        if (t > b) {
            // Deque boştu (veya thief az önce son elemanı aldı).
            // Orijinal bottom değerini geri yükle: b + 1.
            bottom_.store(b + 1, std::memory_order_relaxed);
            return false;
        }

        task = buffer_[b & buffer_mask_].task;

        if (t == b) {
            // Son eleman: thief ile yarış.
            if (!top_.compare_exchange_strong(t, t + 1,
                                              std::memory_order_seq_cst,
                                              std::memory_order_relaxed)) {
                // Thief kazandı. DİKKAT: başarısız CAS, t'yi GÜNCEL top ile
                // üzerine yazdı! Asla t+1 yazma (fantom üretir).
                // b + 1 = CAS öncesi orijinal bottom.
                bottom_.store(b + 1, std::memory_order_relaxed);
                return false;
            }
            bottom_.store(b + 1, std::memory_order_relaxed);
        }
        return true;
    }

    // Thief steal (FIFO tarafı). Birden fazla thief aynı anda çağırabilir.
    // Kazananı top CAS belirler: her eleman için TAM BİR kazanan olur.
    bool steal(OctulipTask& task) noexcept {
        int64_t t = top_.load(std::memory_order_acquire);
        int64_t b = bottom_.load(std::memory_order_acquire);

        if (t >= b) {
            return false;
        }

        task = buffer_[t & buffer_mask_].task;

        if (!top_.compare_exchange_strong(t, t + 1,
                                          std::memory_order_seq_cst,
                                          std::memory_order_relaxed)) {
            return false; // başka bir thief/owner kazandı
        }

        return true;
    }

    size_t size() const noexcept {
        int64_t t = top_.load(std::memory_order_relaxed);
        int64_t b = bottom_.load(std::memory_order_relaxed);
        return (b >= t) ? static_cast<size_t>(b - t) : 0;
    }

    bool empty() const noexcept {
        return size() == 0;
    }

private:
    const size_t buffer_mask_;
    const std::unique_ptr<Cell[]> buffer_;

    // İşaretli tam sayılar (underflow güvenli)
    alignas(64) std::atomic<int64_t> top_;
    alignas(64) std::atomic<int64_t> bottom_;
};

} // namespace octulip::core
