#pragma once

#include <cassert>
#include <cstdint>
#include <bit>

namespace octulip::security {

// 48-Bit Virtual Address + 16-Bit Hardware Metadata Tagging.
// The address must fit in the low 48 bits; 52-bit (LA57) or 57-bit VAs
// cannot be represented and fail closed in the constructor.
template <typename T>
class TaggedPointer {
private:
    uintptr_t raw_value_{0};

    // x86-64 / ARM64 Canonical 48-bit Maskesi
    static constexpr uintptr_t ADDRESS_MASK = 0x0000FFFFFFFFFFFFULL;
    static constexpr uintptr_t TAG_MASK     = 0xFFFF000000000000ULL;
    static constexpr size_t    TAG_SHIFT    = 48;

public:
    constexpr TaggedPointer() noexcept = default;

    constexpr TaggedPointer(T* ptr, uint16_t tag) noexcept {
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        const bool representable = (addr & ~ADDRESS_MASK) == 0;
        assert(representable && "TaggedPointer address exceeds 48-bit VA space");
        raw_value_ = representable
            ? ((addr & ADDRESS_MASK) | (static_cast<uintptr_t>(tag) << TAG_SHIFT))
            : 0;
    }

    // İşaretçiyi dereference etmeden CPU yazmacında tek döngüde etiket denetimi
    [[nodiscard]] constexpr uint16_t get_tag() const noexcept {
        return static_cast<uint16_t>(raw_value_ >> TAG_SHIFT);
    }

    [[nodiscard]] constexpr uint8_t get_pool_id() const noexcept {
        return static_cast<uint8_t>((get_tag() >> 12) & 0x07); // 3-bit Pool ID (0-7)
    }

    [[nodiscard]] constexpr uint8_t get_epoch_token() const noexcept {
        return static_cast<uint8_t>(get_tag() & 0xFF);
    }

    // Adrese gitmeden önce canonical formata dönüştür (Sign extension / Temiz adres)
    [[nodiscard]] T* get_raw_pointer() const noexcept {
        return reinterpret_cast<T*>(raw_value_ & ADDRESS_MASK);
    }

    [[nodiscard]] bool is_pool_valid(uint8_t expected_pool) const noexcept {
        return get_pool_id() == (expected_pool & 0x07);
    }

    T& operator*() const noexcept { return *get_raw_pointer(); }
    T* operator->() const noexcept { return get_raw_pointer(); }
};

} // namespace octulip::security
