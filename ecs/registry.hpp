#pragma once

#include "include/config.hpp"
#include "include/payload.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "ecs/entity.hpp"
#include "ecs/component_pool.hpp"

#include <array>
#include <concepts>
#include <cstdint>
#include <cassert>
#include <cstring>
#include <span>
#include <vector>

namespace octulip::ecs {

// Havuz başına maksimum yerel varlık sınırı (16 KB payload sınırlarına göre ölçeklenmiş)
inline constexpr size_t MAX_LOCAL_ENTITIES = 4096;

class OctahedralRegistry {
public:
    // =======================================================================
    // v1.8.0: Dense Component Arena (C-API dispatch temeli)
    //
    // Havuz basina TEK bileşen boyutu (stride) ile, entity index'ine gore
    // dense yerlesen veri bolgesi. Fiziksel depolama, supervisor'un slab
    // banklarindan olusan bir ZINCIRDIR (her bank ~16KB):
    //
    //   slot(i) = banks[i / per_bank]->data + (i % per_bank) * component_size
    //
    // Bu yerlesim sayesinde dispatch, arenayi <=256 bilesenlik chunk'lara
    // bolup Work-Stealing'e zero-copy dagitabilir (c_api dispatch).
    // =======================================================================
    struct ComponentArena {
        uint32_t component_size{0};            // ilk set_component'te sabitlenir
        std::vector<core::BankPayload*> banks; // supervisor slab zinciri
        uint32_t component_count{0};           // yazilan en yuksek idx + 1
    };

private:
    struct PoolContext {
        std::array<uint32_t, MAX_LOCAL_ENTITIES> generations{};
        std::array<uint32_t, MAX_LOCAL_ENTITIES> dense_to_entity{};
        uint32_t active_entity_count{0};

        PoolContext() noexcept {
            generations.fill(1);
        }
    };

    supervisor::OctahedralMemorySupervisor* supervisor_{nullptr};
    std::array<PoolContext, core::POOL_COUNT> pools_{};
    std::array<ComponentArena, core::POOL_COUNT> arenas_{};

    // Arenadaki banklari supervisor'un free-list'ine iade eder (sizinti yok)
    void release_arena(uint8_t pool_id) noexcept {
        ComponentArena& arena = arenas_[pool_id];
        if (supervisor_) {
            for (core::BankPayload* b : arena.banks) {
                supervisor_->return_slab_slot(pool_id, b);
            }
        }
        arena.banks.clear();
        arena.component_size  = 0;
        arena.component_count = 0;
    }

public:
    OctahedralRegistry() = default;

    explicit OctahedralRegistry(supervisor::OctahedralMemorySupervisor& supervisor) noexcept
        : supervisor_(&supervisor) {}

    // Arenadaki banklari iade et (supervisor, registry'den uzun yasar varsayimi
    // ile: Engine sahibi supervisor'dir; Unity/C-API kullaniminde ayni omrun
    // paylasilir. Bakiniz: octulip_ecs_create_registry / destroy_registry)
    ~OctahedralRegistry() {
        for (uint8_t p = 0; p < core::POOL_COUNT; ++p) {
            release_arena(p);
        }
    }

    OctahedralRegistry(const OctahedralRegistry&) = delete;
    OctahedralRegistry& operator=(const OctahedralRegistry&) = delete;
    OctahedralRegistry(OctahedralRegistry&&) = delete;
    OctahedralRegistry& operator=(OctahedralRegistry&&) = delete;

    void set_supervisor(supervisor::OctahedralMemorySupervisor& supervisor) noexcept {
        supervisor_ = &supervisor;
    }

    // İlgili havuzda yeni bir varlık yaratır
    [[nodiscard]] Entity create_entity(uint8_t pool_id) noexcept {
        if (pool_id >= core::POOL_COUNT) return Entity{};
        auto& ctx = pools_[pool_id];
        if (ctx.active_entity_count >= MAX_LOCAL_ENTITIES) return Entity{};

        const uint32_t idx = ctx.active_entity_count++;
        const uint32_t gen = ctx.generations[idx];
        ctx.dense_to_entity[idx] = idx;

        return Entity(idx, pool_id, gen);
    }

    [[nodiscard]] bool is_valid(Entity e) const noexcept {
        if (e.is_null()) return false;
        const uint8_t p = e.pool_id();
        if (p >= core::POOL_COUNT) return false;

        const auto& ctx = pools_[p];
        const uint32_t idx = e.index();
        if (idx >= ctx.active_entity_count) return false;

        return ctx.generations[idx] == e.generation();
    }

    // =======================================================================
    // v1.8.0: Dense bileşen yazımı (C-API set_component'in gerçek motoru)
    //
    // ESKİ C-API yolu her cagriga YENI slab bank grant edip isaretciyi
    // kaydetmiyordu: (1) entity basina 16KB sizinti, (2) dispatch icin
    // entity->veri haritasi yok. Artik veri arenaya DENSE yazilir:
    //   arenada idx slotu = idx * component_size ofseti
    //
    // Kural: havuz basina tek bileşen boyutu — ilk set_component boyutu
    // sabitler, farkli boyut reddedilir (C-API dispatch imzasi stride
    // ister; karisik boyut dense yerlesimi bozar).
    // =======================================================================
    [[nodiscard]] bool set_component_dense(uint8_t pool_id, uint32_t entity_index,
                                           const void* data, uint32_t size) noexcept {
        if (!supervisor_ || !data || size == 0) return false;
        if (pool_id >= core::POOL_COUNT) return false;
        if (entity_index >= MAX_LOCAL_ENTITIES) return false;

        ComponentArena& arena = arenas_[pool_id];
        const bool size_was_unset = (arena.component_size == 0);
        if (!size_was_unset && arena.component_size != size) {
            return false; // havuz basina tek bileşen boyutu kurali
        }

        const size_t per_bank = size_t(core::BankPayload::USABLE_DATA_SIZE) / size_t(size);
        if (per_bank == 0) {
            // Tarihsel davranis: asiri buyuk boyut component_size'i kilitler.
            if (size_was_unset) arena.component_size = size;
            return false; // bileşen tek bankaya bile sigmiyor
        }

        const size_t needed_banks = (size_t(entity_index) / per_bank) + 1;
        const size_t original_banks = arena.banks.size();
        while (arena.banks.size() < needed_banks) {
            core::BankPayload* bank = supervisor_->grant_slab_slot(pool_id);
            if (!bank) {
                while (arena.banks.size() > original_banks) {
                    supervisor_->return_slab_slot(pool_id, arena.banks.back());
                    arena.banks.pop_back();
                }
                if (size_was_unset) arena.component_size = 0;
                return false;
            }
            bank->clear(); // yeni bank: kullanicinin yazmadigi slotlar sifir
            arena.banks.push_back(bank);
        }

        if (size_was_unset) arena.component_size = size;
        const auto slot = size_t(entity_index);
        auto* base = reinterpret_cast<uint8_t*>(arena.banks[slot / per_bank]->data);
        const size_t off = (slot % per_bank) * size_t(size);
        std::memcpy(base + off, data, size);

        if (entity_index >= arena.component_count) {
            arena.component_count = entity_index + 1;
        }
        return true;
    }

    // C-API dispatch'in okudugu salt-okunur arena gorunumu
    [[nodiscard]] const ComponentArena* arena(uint8_t pool_id) const noexcept {
        return (pool_id < core::POOL_COUNT) ? &arenas_[pool_id] : nullptr;
    }

    // Bir bankı ilgili bileşen tipi için depolama alanına dönüştürür
    template <TriviallyCopyableComponent T>
    [[nodiscard]] BankComponentStorage<T> bind_storage(core::BankPayload* bank) noexcept {
        assert(bank != nullptr);
        return BankComponentStorage<T>(bank);
    }

    // V1.1.0: C-API ve Dispatcher'ın TMA Supervisor'a erişmesi için
    [[nodiscard]] supervisor::OctahedralMemorySupervisor& raw_supervisor() noexcept {
        assert(supervisor_ != nullptr);
        return *supervisor_;
    }

    [[nodiscard]] uint32_t active_count(uint8_t pool_id) const noexcept {
        if (pool_id >= core::POOL_COUNT) return 0;
        return pools_[pool_id].active_entity_count;
    }

    void reset_pool(uint8_t pool_id) noexcept {
        if (pool_id >= core::POOL_COUNT) return;
        auto& ctx = pools_[pool_id];
        for (size_t i = 0; i < ctx.active_entity_count; ++i) {
            ctx.generations[i]++; // Eski entity'leri geçersiz kıl
        }
        ctx.active_entity_count = 0;

        // v1.8.0: arena verisi de gecersiz — banklari supervisor'a iade et
        release_arena(pool_id);
    }
};

} // namespace octulip::ecs
