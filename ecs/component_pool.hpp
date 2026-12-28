#pragma once

#include "include/config.hpp"
#include "include/payload.hpp"
#include "ecs/entity.hpp"

#include <algorithm>
#include <span>
#include <concepts>
#include <cstdint>
#include <cassert>
#include <limits>

namespace octulip::ecs {

template <typename T>
concept TriviallyCopyableComponent = std::is_trivially_copyable_v<T>;

// 16 KB'lik bir BankPayload'a yerlesik Sifir-Tahsisli Bilesen Havuzu
template <TriviallyCopyableComponent T>
class BankComponentStorage {
public:
    // 16 KB'a sığabilecek azami bileşen sayısı
    static constexpr size_t MAX_CAPACITY = core::BankPayload::USABLE_DATA_SIZE / sizeof(T);
    static_assert(MAX_CAPACITY > 0, "Component type must fit in a single bank");

private:
    core::BankPayload* bank_{nullptr};
    uint32_t count_{0};

public:
    BankComponentStorage() = default;

    explicit BankComponentStorage(core::BankPayload* bank) noexcept : bank_(bank) {
        if (bank_) {
            const size_t raw = static_cast<size_t>(bank_->header.payload_bytes) / sizeof(T);
            count_ = static_cast<uint32_t>(std::min(raw, MAX_CAPACITY));
        }
    }

    void bind_bank(core::BankPayload* bank) noexcept {
        bank_ = bank;
        if (bank_) {
            const size_t raw = static_cast<size_t>(bank_->header.payload_bytes) / sizeof(T);
            count_ = static_cast<uint32_t>(std::min(raw, MAX_CAPACITY));
        } else {
            count_ = 0;
        }
    }

    [[nodiscard]] bool can_allocate(size_t additional = 1) const noexcept {
        if (count_ > MAX_CAPACITY) return false;
        return additional <= (MAX_CAPACITY - count_);
    }

    // Yeni bileşeni doğrudan banka belleğine yazar
    uint32_t push(const T& component) noexcept {
        if (bank_ == nullptr || count_ >= MAX_CAPACITY) {
            return std::numeric_limits<uint32_t>::max();
        }

        auto* storage = reinterpret_cast<T*>(bank_->data);
        const uint32_t idx = count_++;
        storage[idx] = component;

        bank_->header.payload_bytes = count_ * sizeof(T);
        return idx;
    }

    [[nodiscard]] T& get(uint32_t index) noexcept {
        assert(bank_ != nullptr && index < count_);
        return reinterpret_cast<T*>(bank_->data)[index];
    }

    [[nodiscard]] const T& get(uint32_t index) const noexcept {
        assert(bank_ != nullptr && index < count_);
        return reinterpret_cast<const T*>(bank_->data)[index];
    }

    // SIMD kernel'lari icin araliksiz ham bellek isaretcisi
    [[nodiscard]] T* raw_data() noexcept {
        return bank_ ? reinterpret_cast<T*>(bank_->data) : nullptr;
    }

    [[nodiscard]] const T* raw_data() const noexcept {
        return bank_ ? reinterpret_cast<const T*>(bank_->data) : nullptr;
    }

    [[nodiscard]] std::span<T> as_span() noexcept {
        return {raw_data(), count_};
    }

    [[nodiscard]] std::span<const T> as_span() const noexcept {
        return {raw_data(), count_};
    }

    [[nodiscard]] uint32_t size() const noexcept { return count_; }
    [[nodiscard]] static constexpr size_t capacity() noexcept { return MAX_CAPACITY; }

    void clear() noexcept {
        count_ = 0;
        if (bank_) {
            bank_->header.payload_bytes = 0;
        }
    }
};

} // namespace octulip::ecs
