#pragma once

#include "task.h"
#include "../include/telemetry/tla_trace.hpp"
#include <atomic>
#include <bit>
#include <memory>
#include <span>
#include <cstdint>
#include <cstddef>
#include <cstdlib>
#include <stdexcept>
#if OCTULIP_ENABLE_TLA_TRACE
#include <mutex>
#endif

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
    static constexpr size_t DEFAULT_CAPACITY = 4096; // 4K Slot (256 KiB/worker; aligned with kDrainDepth)

    struct alignas(64) Cell {
        std::atomic<void (*)(void*, uint32_t)> fn{nullptr};
        std::atomic<void*> arg{nullptr};
        std::atomic<size_t> task_id{0};

        void store_relaxed(const OctulipTask& t) noexcept {
            fn.store(t.fn, std::memory_order_relaxed);
            arg.store(t.arg, std::memory_order_relaxed);
            task_id.store(t.task_id, std::memory_order_relaxed);
        }

        [[nodiscard]] OctulipTask load_relaxed() const noexcept {
            return OctulipTask{
                fn.load(std::memory_order_relaxed),
                arg.load(std::memory_order_relaxed),
                task_id.load(std::memory_order_relaxed)
            };
        }
    };

    explicit ChaseLevDeque(size_t capacity = DEFAULT_CAPACITY)
        : buffer_mask_(validate_capacity(capacity) - 1),
          owned_buffer_(std::make_unique<Cell[]>(capacity)),
          buffer_(owned_buffer_.get()) {}

    // Non-owning constructor for zero-heap arena-backed deques (e.g. PinnedMemoryArena).
    explicit ChaseLevDeque(std::span<Cell> external_buffer)
        : buffer_mask_(validate_capacity(external_buffer.size()) - 1),
          buffer_(external_buffer.data()) {}

    ~ChaseLevDeque() = default;

    ChaseLevDeque(const ChaseLevDeque&) = delete;
    ChaseLevDeque& operator=(const ChaseLevDeque&) = delete;

    // Owner push (LIFO tarafı). Yalnızca sahibi çağırır (single producer).
    bool push(const OctulipTask& task) noexcept {
#if OCTULIP_ENABLE_TLA_TRACE
        auto& rec = octulip::telemetry::TlaTraceRecorder::instance();
        std::lock_guard<std::mutex> trace_lock{rec.mutex()};
#endif
        const int64_t b = bottom_.load(std::memory_order_relaxed);

        // Kapasite kontrolü (signed ile güvenli); owner-local cached_top_ ile
        // gereksiz çapraz-çekirdek top_ MESI ping-pong'unu engelle.
        int64_t t = cached_top_;
        if (b - t >= static_cast<int64_t>(buffer_mask_ + 1)) [[unlikely]] {
            t = top_.load(std::memory_order_acquire);
            cached_top_ = t;
            if (b - t >= static_cast<int64_t>(buffer_mask_ + 1)) [[unlikely]] {
                return false;
            }
        }

        buffer_[b & buffer_mask_].store_relaxed(task);
        bottom_.store(b + 1, std::memory_order_release);
#if OCTULIP_ENABLE_TLA_TRACE
        rec.emit_chase_lev_locked(
            "Push", true, 0u, static_cast<std::uint64_t>(task.task_id),
            b, 0, true, top_.load(std::memory_order_relaxed), b + 1);
#endif
        return true;
    }

    // Owner pop (LIFO). Yalnızca sahibi çağırır (single consumer).
    bool pop(OctulipTask& task) noexcept {
        int64_t b = 0;
        {
#if OCTULIP_ENABLE_TLA_TRACE
            auto& rec = octulip::telemetry::TlaTraceRecorder::instance();
            std::lock_guard<std::mutex> trace_lock{rec.mutex()};
#endif
            b = bottom_.load(std::memory_order_relaxed) - 1;
            // Release preserves C++20/RC11 release-sequence semantics (P0982R1) so
            // steal()'s bottom_.load(acquire) still synchronizes-with prior push() writes.
            bottom_.store(b, std::memory_order_release);

            // Owner'ın bottom decrement'i ile thief'in top CAS'ini serialleştir.
            std::atomic_thread_fence(std::memory_order_seq_cst);
#if OCTULIP_ENABLE_TLA_TRACE
            rec.emit_chase_lev_locked(
                "OwnerPopDecBottom", true, 0u, 0u,
                b, 0, false, top_.load(std::memory_order_relaxed), b);
#endif
        }

        int64_t t = 0;
        {
#if OCTULIP_ENABLE_TLA_TRACE
            auto& rec = octulip::telemetry::TlaTraceRecorder::instance();
            std::lock_guard<std::mutex> trace_lock{rec.mutex()};
#endif
            t = top_.load(std::memory_order_acquire);
#if OCTULIP_ENABLE_TLA_TRACE
            rec.emit_chase_lev_locked(
                "OwnerPopReadTop", true, 0u, 0u,
                b, t, false, t, bottom_.load(std::memory_order_relaxed));
#endif
        }

        {
#if OCTULIP_ENABLE_TLA_TRACE
            auto& rec = octulip::telemetry::TlaTraceRecorder::instance();
            std::lock_guard<std::mutex> trace_lock{rec.mutex()};
#endif
            if (t > b) {
                // Deque boştu (veya thief az önce son elemanı aldı).
                // Orijinal bottom değerini geri yükle: b + 1.
                bottom_.store(b + 1, std::memory_order_relaxed);
#if OCTULIP_ENABLE_TLA_TRACE
                rec.emit_chase_lev_locked(
                    "OwnerPopResolve", true, 0u, 0u,
                    b, t, false, top_.load(std::memory_order_relaxed), b + 1);
#endif
                return false;
            }

            task = buffer_[b & buffer_mask_].load_relaxed();

            if (t == b) {
                // Son eleman: thief ile yarış.
#if OCTULIP_ENABLE_TLA_TRACE
                const int64_t read_t = t;
#endif
                const bool cas_ok = top_.compare_exchange_strong(
                    t, t + 1, std::memory_order_seq_cst, std::memory_order_relaxed);
                // DİKKAT: başarısız CAS, t'yi GÜNCEL top ile üzerine yazdı!
                // Asla t+1 yazma (fantom üretir). b + 1 = CAS öncesi orijinal bottom.
                bottom_.store(b + 1, std::memory_order_relaxed);
#if OCTULIP_ENABLE_TLA_TRACE
                rec.emit_chase_lev_locked(
                    "OwnerPopResolve", true, 0u,
                    cas_ok ? static_cast<std::uint64_t>(task.task_id) : 0u,
                    b, read_t, cas_ok, top_.load(std::memory_order_relaxed), b + 1);
#endif
                return cas_ok;
            }

#if OCTULIP_ENABLE_TLA_TRACE
            rec.emit_chase_lev_locked(
                "OwnerPopResolve", true, 0u, static_cast<std::uint64_t>(task.task_id),
                b, t, true, top_.load(std::memory_order_relaxed), b);
#endif
            return true;
        }
    }

    // Thief steal (FIFO tarafı). Birden fazla thief aynı anda çağırabilir.
    // Kazananı top CAS belirler: her eleman için TAM BİR kazanan olur.
    bool steal(OctulipTask& task) noexcept {
#if OCTULIP_ENABLE_TLA_TRACE
        const std::uint32_t actor_id = octulip::telemetry::get_tla_trace_actor_id();
#endif
        int64_t t = 0;
        {
#if OCTULIP_ENABLE_TLA_TRACE
            auto& rec = octulip::telemetry::TlaTraceRecorder::instance();
            std::lock_guard<std::mutex> trace_lock{rec.mutex()};
#endif
            t = top_.load(std::memory_order_acquire);
            // Required on weak memory models (ARM64) per Le et al., PPoPP 2013.
            std::atomic_thread_fence(std::memory_order_seq_cst);
#if OCTULIP_ENABLE_TLA_TRACE
            rec.emit_chase_lev_locked(
                "StealReadTop", false, actor_id, 0u,
                0, t, false, t, bottom_.load(std::memory_order_relaxed));
#endif
        }

        {
#if OCTULIP_ENABLE_TLA_TRACE
            auto& rec = octulip::telemetry::TlaTraceRecorder::instance();
            std::lock_guard<std::mutex> trace_lock{rec.mutex()};
#endif
            const int64_t b = bottom_.load(std::memory_order_acquire);
            if (t >= b) {
#if OCTULIP_ENABLE_TLA_TRACE
                rec.emit_chase_lev_locked(
                    "StealReadBottom", false, actor_id, 0u,
                    b, t, false, top_.load(std::memory_order_relaxed), b);
#endif
                return false;
            }
            task = buffer_[t & buffer_mask_].load_relaxed();
#if OCTULIP_ENABLE_TLA_TRACE
            rec.emit_chase_lev_locked(
                "StealReadBottom", false, actor_id, static_cast<std::uint64_t>(task.task_id),
                b, t, true, top_.load(std::memory_order_relaxed), b);
#endif
        }

        {
#if OCTULIP_ENABLE_TLA_TRACE
            auto& rec = octulip::telemetry::TlaTraceRecorder::instance();
            std::lock_guard<std::mutex> trace_lock{rec.mutex()};
            const int64_t read_t = t;
#endif
            const bool cas_ok = top_.compare_exchange_strong(
                t, t + 1, std::memory_order_seq_cst, std::memory_order_relaxed);
#if OCTULIP_ENABLE_TLA_TRACE
            rec.emit_chase_lev_locked(
                "StealCommit", false, actor_id,
                cas_ok ? static_cast<std::uint64_t>(task.task_id) : 0u,
                0, read_t, cas_ok, top_.load(std::memory_order_relaxed),
                bottom_.load(std::memory_order_relaxed));
#endif
            return cas_ok;
        }
    }

    size_t size() const noexcept {
        int64_t t = top_.load(std::memory_order_acquire);
        int64_t b = bottom_.load(std::memory_order_acquire);
        return (b >= t) ? static_cast<size_t>(b - t) : 0;
    }

    bool empty() const noexcept {
        return size() == 0;
    }

private:
    [[nodiscard]] static size_t validate_capacity(size_t capacity) {
        if (capacity == 0 || !std::has_single_bit(capacity)) {
#if defined(__cpp_exceptions)
            throw std::invalid_argument("Capacity must be a power of 2");
#else
            std::abort();
#endif
        }
        return capacity;
    }

    const size_t buffer_mask_;
    const std::unique_ptr<Cell[]> owned_buffer_;
    Cell* const buffer_;

    // İşaretli tam sayılar (underflow güvenli)
    alignas(64) std::atomic<int64_t> top_{0};
    alignas(64) std::atomic<int64_t> bottom_{0};
    int64_t cached_top_{0}; // owner-private cache line (bottom_ ile paylaşılır)
};

} // namespace octulip::core
