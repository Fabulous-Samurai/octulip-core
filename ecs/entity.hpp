#pragma once

#include <cstdint>
#include <cstddef>
#include <compare>

namespace octulip::ecs {

struct alignas(8) Entity {
    uint64_t id{0};

    static constexpr uint64_t INDEX_MASK  = 0x1FFFFFFF;       // 29 bit: ~536 milyon varlık
    static constexpr uint64_t POOL_MASK   = 0x07;             // 3 bit: 8 Oktahedral Havuz
    static constexpr uint64_t POOL_SHIFT  = 29;
    static constexpr uint64_t GEN_SHIFT   = 32;

    constexpr Entity() noexcept = default;
    constexpr explicit Entity(uint64_t raw_id) noexcept : id(raw_id) {}

    constexpr Entity(uint32_t index, uint8_t pool_id, uint32_t generation) noexcept
        : id((static_cast<uint64_t>(generation) << GEN_SHIFT) |
             (std::to_integer<uint64_t>(static_cast<std::byte>(pool_id) & std::byte{0x07}) << POOL_SHIFT) |
             (static_cast<uint64_t>(index) & INDEX_MASK)) {}

    [[nodiscard]] constexpr uint32_t index() const noexcept {
        return static_cast<uint32_t>(id & INDEX_MASK);
    }

    [[nodiscard]] constexpr uint8_t pool_id() const noexcept {
        return static_cast<uint8_t>((id >> POOL_SHIFT) & POOL_MASK);
    }

    [[nodiscard]] constexpr uint32_t generation() const noexcept {
        return static_cast<uint32_t>(id >> GEN_SHIFT);
    }

    [[nodiscard]] constexpr bool is_null() const noexcept { return id == 0; }

    constexpr auto operator<=>(const Entity&) const noexcept = default;
};

inline constexpr Entity NULL_ENTITY{0};

} // namespace octulip::ecs
