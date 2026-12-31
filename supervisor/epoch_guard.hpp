#pragma once

#include "../include/config.hpp"
#include "../supervisor/memory_supervisor.hpp"
#include <cstdint>

namespace octulip::supervisor {

// OS zamanlayicisina (sleep_for / yield) dusmeden deterministik spin-backoff.
// WorkStealingRuntime::IdlePolicy::Adaptive ile ayni ilke: 64'te doyan rampa,
// sifir syscall, sifir OS wakeup gecikmesi.
class EpochGuard {
    private:
    static inline void backoff(uint32_t& pauses) noexcept {
        for (uint32_t i = 0; i < pauses; ++i) {
            octulip::core::cpu_relax();
        }
        if (pauses < 64u) {
            pauses <<= 1;
        }
    }

    public:
    template <typename Supervisor>
    [[nodiscard]] static core::BankPayload* acquire_feed_lossless(
        Supervisor& supervisor, uint8_t pool_id) noexcept
    {
        if (pool_id >= octulip::core::POOL_COUNT) return nullptr;
        uint32_t pauses = 1;
        while (true) {
            if (auto* slot = supervisor.grant_feed_slot(pool_id); slot != nullptr) return slot;
            backoff(pauses);
        }
    }

    template <typename Supervisor>
    [[nodiscard]] static core::BankPayload* acquire_grain_lossless(
        Supervisor& supervisor, uint8_t pool_id) noexcept
    {
        if (pool_id >= octulip::core::POOL_COUNT) return nullptr;
        uint32_t pauses = 1;
        while (true) {
            if (auto* slot = supervisor.grant_grain_slot(pool_id); slot != nullptr) return slot;
            backoff(pauses);
        }
    }

    template <typename Supervisor>
    [[nodiscard]] static core::BankPayload* acquire_harvest_lossless(
        Supervisor& supervisor, uint8_t pool_id) noexcept
    {
        if (pool_id >= octulip::core::POOL_COUNT) return nullptr;
        uint32_t pauses = 1;
        while (true) {
            if (auto* slot = supervisor.grant_harvest_slot(pool_id); slot != nullptr) return slot;
            backoff(pauses);
        }
    }

    template <typename Supervisor>
    static void release_harvest_lossless(
        Supervisor& supervisor, uint8_t pool_id) noexcept
    {
        if (pool_id >= octulip::core::POOL_COUNT) return;
        uint32_t pauses = 1;
        while (!supervisor.release_harvest_slot(pool_id)) {
            backoff(pauses);
        }
    }

    template <typename Supervisor>
    static void release_harvest_lossless(
        Supervisor& supervisor, uint8_t pool_id, const core::BankPayload* bank) noexcept
    {
        if (pool_id >= octulip::core::POOL_COUNT || !bank) return;
        uint32_t pauses = 1;
        while (!supervisor.release_harvest_slot(pool_id, bank)) {
            backoff(pauses);
        }
    }
};

} // namespace octulip::supervisor
