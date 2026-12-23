#pragma once

#include "config.hpp" // Sabitler buradan geliyor!
#include <cstdint>
#include <cstddef>
#include <cstring>

namespace octulip::core {

// Bank denetim durumları
enum class BankState : uint32_t {
    Uninitialized = 0,
    Writing       = 1,
    Ready         = 2,
    Reading       = 3,
    Harvested     = 4
};

// 64-Baytlık Meta-Başlık (Halo Header)
struct alignas(CACHE_LINE_SIZE) HaloHeader {
    uint64_t  epoch_id{0};          // Supervisor jenerasyon kimliği
    uint32_t  payload_bytes{0};     // Aktif veri hacmi
    BankState status{BankState::Uninitialized};
    uint64_t  sequence_id{0};      // Deterministik sıra numarası
    uint64_t  tag{0};              // Yönlendirme / CRC doğrulama etiketi
    uint8_t   reserved[24]{0};     // 64 bayta tamamlayan dolgu
};

static_assert(sizeof(HaloHeader) == CACHE_LINE_SIZE, "HaloHeader 64 bayt olmalidir!");

// 16 KB Fiziksel Bank
struct alignas(CACHE_LINE_SIZE) BankPayload {
    static constexpr size_t USABLE_DATA_SIZE = BANK_PAGE_SIZE - sizeof(HaloHeader);

    HaloHeader header;
    uint8_t    data[USABLE_DATA_SIZE];

    // Bankı sıfırdan güvenle başlatma
    void clear() noexcept {
        header.epoch_id = 0;
        header.payload_bytes = 0;
        header.status = BankState::Uninitialized;
        header.sequence_id = 0;
        header.tag = 0;
        std::memset(header.reserved, 0, sizeof(header.reserved));
    }
};

static_assert(sizeof(BankPayload) == BANK_PAGE_SIZE, "BankPayload tam olarak 16 KB olmalidir!");

} // namespace octulip::core
