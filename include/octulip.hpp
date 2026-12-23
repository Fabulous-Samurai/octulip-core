#pragma once

#include "include/config.hpp"
#include "include/payload.hpp"
#include "include/petal_slab_view.hpp"
#include "backend/memory_os.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "supervisor/epoch_guard.hpp"
#include "supervisor/topology_matrix.hpp"

#include <span>
#include <concepts>
#include <functional>
#include <cassert>
#include <cstring>

namespace octulip {

// HPC İstemci Konfigürasyonu
struct EngineConfig {
    bool enable_crash_protection{true};
};

class Engine {
private:
    supervisor::OctahedralMemorySupervisor supervisor_;
    bool is_initialized_{false};

public:
    Engine() = default;

    ~Engine() noexcept = default;

    [[nodiscard]] bool init(const EngineConfig& cfg = {}) noexcept {
        if (cfg.enable_crash_protection) {
            backend::install_crash_protection();
        }
        is_initialized_ = supervisor_.initialize();
        return is_initialized_;
    }

    // --- 1. VERİ BESLEME (FEED) ---
    template <typename T>
    requires (sizeof(T) <= core::BankPayload::USABLE_DATA_SIZE)
    void push_packet(uint8_t pool_id, const T* data_ptr, size_t count = 1, uint64_t tag = 0) noexcept {
        assert(is_initialized_);
        const size_t total_bytes = sizeof(T) * count;
        assert(total_bytes <= core::BankPayload::USABLE_DATA_SIZE);

        auto* bank = supervisor::EpochGuard::acquire_feed_lossless(supervisor_, pool_id);
        bank->header.tag = tag;

        std::memcpy(bank->data, data_ptr, total_bytes);
        supervisor_.commit_feed(pool_id, static_cast<uint32_t>(total_bytes));
    }

    // --- 1b. SIFIR PARCALANMALI SLAB TOPLU BESLEME (PetalSlabView<T>) ---
    template <core::SlabElement T>
    [[nodiscard]] size_t push_slab_batch(uint8_t pool_id, std::span<const T> items, uint64_t tag = 0) noexcept {
        assert(is_initialized_);
        auto* bank = supervisor::EpochGuard::acquire_feed_lossless(supervisor_, pool_id);
        bank->header.tag = tag;
        core::PetalSlabView<T> slab(*bank);
        slab.reset();
        const size_t written = slab.push_bulk(items);
        supervisor_.commit_feed(pool_id, bank->header.payload_bytes);
        return written;
    }

    template <core::SlabElement T, typename Fn>
    requires std::invocable<Fn, std::span<const T>>
    void harvest_slab_batch(uint8_t pool_id, Fn&& consume_span) noexcept {
        assert(is_initialized_);
        auto* bank = supervisor::EpochGuard::acquire_harvest_lossless(supervisor_, pool_id);
        core::PetalSlabView<T> slab(const_cast<core::BankPayload&>(*bank));
        consume_span(slab.span());
        supervisor::EpochGuard::release_harvest_lossless(supervisor_, pool_id);
    }

    // Doğrudan banka işaretçisi alıp yerinde (in-place) yazmak isteyen HPC modülleri için
    [[nodiscard]] core::BankPayload* acquire_feed_buffer(uint8_t pool_id) noexcept {
        assert(is_initialized_);
        return supervisor::EpochGuard::acquire_feed_lossless(supervisor_, pool_id);
    }

    void commit_feed_buffer(uint8_t pool_id, uint32_t bytes_written, uint64_t tag = 0) noexcept {
        (void)tag; // Şimdilik tag kullanılmıyor, header güncellenebilir.
        // Bank zaten acquire_feed_buffer ile alındı, sadece durumu commit ediliyor.
        supervisor_.commit_feed(pool_id, bytes_written);
    }

    // --- 2. HESAPLAMA / İŞLEME (GRAIN) ---
    template <typename Fn>
    requires std::invocable<Fn, core::BankPayload&>
    void process_in_place(uint8_t pool_id, Fn&& compute_kernel) noexcept {
        assert(is_initialized_);
        auto* bank = supervisor::EpochGuard::acquire_grain_lossless(supervisor_, pool_id);

        compute_kernel(*bank);

        supervisor_.commit_grain(pool_id);
    }

    // --- 3. KOMŞULUK VE LAGRANGE KÖPRÜSÜ (TOPOLOJİK TAKAS) ---
    [[nodiscard]] std::span<const std::byte> acquire_neighbor_view(uint8_t local_pool, uint8_t edge_idx) noexcept {
        assert(is_initialized_);
        const auto* bridge_bank = supervisor_.bridge_harvest_acquire(local_pool, edge_idx);
        if (!bridge_bank) return {};

        return {reinterpret_cast<const std::byte*>(bridge_bank->data), bridge_bank->header.payload_bytes};
    }

    void release_neighbor_view(uint8_t local_pool, uint8_t edge_idx, uint64_t target_epoch) noexcept {
        assert(is_initialized_);
        supervisor_.bridge_harvest_release(local_pool, edge_idx, target_epoch);
    }

    // --- 4. TÜKETİM / HASAT (HARVEST) ---
    template <typename Fn>
    requires std::invocable<Fn, const core::BankPayload&>
    void harvest_packet(uint8_t pool_id, Fn&& consume_kernel) noexcept {
        assert(is_initialized_);
        auto* bank = supervisor::EpochGuard::acquire_harvest_lossless(supervisor_, pool_id);

        consume_kernel(*bank);

        supervisor::EpochGuard::release_harvest_lossless(supervisor_, pool_id);
    }

    [[nodiscard]] supervisor::OctahedralMemorySupervisor& raw_supervisor() noexcept {
        return supervisor_;
    }
};

} // namespace octulip
