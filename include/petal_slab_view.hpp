#pragma once

#include "config.hpp"
#include "payload.hpp"
#include "telemetry/octulip_trace.h"
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>

namespace octulip::core {

template <typename T>
concept SlabElement = std::is_trivially_copyable_v<T> &&
                      (alignof(T) <= CACHE_LINE_SIZE) &&
                      (sizeof(T) > 0) &&
                      (sizeof(T) <= BankPayload::USABLE_DATA_SIZE);

// 16 KB BankPayload icinde kucuk sabit boyutlu POD ogeleri
// sifir ic parcalanma ile paketleyen cache-line hizali gorunum.
template <SlabElement T>
class PetalSlabView {
public:
    static constexpr size_t ELEMENT_SIZE = sizeof(T);
    static constexpr size_t MAX_CAPACITY = BankPayload::USABLE_DATA_SIZE / ELEMENT_SIZE;

private:
    BankPayload* bank_{nullptr};

public:
    constexpr explicit PetalSlabView(BankPayload& bank) noexcept : bank_(&bank) {}

    [[nodiscard]] static constexpr size_t capacity() noexcept { return MAX_CAPACITY; }

    [[nodiscard]] size_t size() const noexcept {
        const size_t count =
            static_cast<size_t>(bank_->header.payload_bytes) / ELEMENT_SIZE;
        return (count < MAX_CAPACITY) ? count : MAX_CAPACITY;
    }

    [[nodiscard]] bool empty() const noexcept { return size() == 0; }
    [[nodiscard]] bool full() const noexcept { return size() >= MAX_CAPACITY; }

    [[nodiscard]] double utilization() const noexcept {
        return static_cast<double>(size() * ELEMENT_SIZE) /
               static_cast<double>(BankPayload::USABLE_DATA_SIZE);
    }

    void reset() noexcept {
        bank_->header.payload_bytes = 0;
    }

    [[nodiscard]] bool try_push(const T& item) noexcept {
        const size_t idx = size();
        if (idx >= MAX_CAPACITY) return false;
        std::memcpy(bank_->data + (idx * ELEMENT_SIZE), &item, ELEMENT_SIZE);
        bank_->header.payload_bytes = static_cast<uint32_t>((idx + 1) * ELEMENT_SIZE);
        return true;
    }

    [[nodiscard]] size_t push_bulk(std::span<const T> items) noexcept {
        OCTULIP_ZONE("PetalSlab::Allocate");
        const size_t cur = size();
        const size_t avail = (cur < MAX_CAPACITY) ? (MAX_CAPACITY - cur) : 0;
        const size_t n = (items.size() < avail) ? items.size() : avail;
        if (n > 0 && items.data() != nullptr) {
            std::memcpy(bank_->data + (cur * ELEMENT_SIZE), items.data(), n * ELEMENT_SIZE);
            bank_->header.payload_bytes = static_cast<uint32_t>((cur + n) * ELEMENT_SIZE);
        }
        return n;
    }

    [[nodiscard]] std::span<T> mutable_span() noexcept {
        const size_t count = size();
        if (count == 0) return {};
        return {std::launder(reinterpret_cast<T*>(bank_->data)), count};
    }

    [[nodiscard]] std::span<const T> span() const noexcept {
        const size_t count = size();
        if (count == 0) return {};
        return {std::launder(reinterpret_cast<const T*>(bank_->data)), count};
    }
};

} // namespace octulip::core