#include "../include/config.hpp"
#include "../include/payload.hpp"
#include "../backend/memory_os.hpp"
#include <iostream>
#include <cstdio>
#include <cstdlib>

#define OCTULIP_CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "CHECK FAILED: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
        std::exit(1); \
    } \
} while (0)

int main() {
    std::cout << "[Octulip] Sprint 1 Pinned Memory & Alignment Testi Baslatiliyor...\n";

    // Acil durum çökme korumasını etkinleştir
    octulip::backend::install_crash_protection();

    // 1. Tip ve Boyut Kontrolleri
    static_assert(sizeof(octulip::core::HaloHeader) == 64, "HaloHeader boyutu hatali!");
    static_assert(sizeof(octulip::core::BankPayload) == 16384, "BankPayload boyutu hatali!");
    static_assert(alignof(octulip::core::BankPayload) == 64, "BankPayload hizalamasi hatali!");

    // 2. OS Bellek Tahsisi
    octulip::backend::PinnedMemoryArena arena;
    bool success = arena.allocate(octulip::core::TOTAL_POOL_BYTES);

    OCTULIP_CHECK(success && "Bellek tahsisi basarisiz oldu!");
    OCTULIP_CHECK(arena.data() != nullptr && "Bellek isaretcisi null dondurdu!");
    OCTULIP_CHECK(arena.size() >= octulip::core::TOTAL_POOL_BYTES && "Ayrilan boyut yetersiz!");

    // 3. 64-Bayt Donanim Hizalama Kontrolü
    uintptr_t base_addr = reinterpret_cast<uintptr_t>(arena.data());
    OCTULIP_CHECK(base_addr % octulip::core::CACHE_LINE_SIZE == 0 && "Taban adresi 64 bayt sinirinda degil!");

    // 4. 24 Bank Yerleşim ve Bellek Bütünlüğü Testi
    auto* banks = reinterpret_cast<octulip::core::BankPayload*>(arena.data());
    for (size_t i = 0; i < octulip::core::TOTAL_BANK_COUNT; ++i) {
        uintptr_t bank_addr = reinterpret_cast<uintptr_t>(&banks[i]);
        OCTULIP_CHECK(bank_addr % octulip::core::CACHE_LINE_SIZE == 0 && "Bank adresi 64 bayta hizali degil!");

        // Belleğe veri yazımı ve sınır kontrolü
        banks[i].header.epoch_id = i + 100;
        banks[i].header.status = octulip::core::BankState::Ready;
        banks[i].data[0] = static_cast<uint8_t>(i & 0xFF);
        banks[i].data[octulip::core::BankPayload::USABLE_DATA_SIZE - 1] = 0x5A;
    }

    // 5. Yazılan Verilerin Doğrulanması
    for (size_t i = 0; i < octulip::core::TOTAL_BANK_COUNT; ++i) {
        OCTULIP_CHECK(banks[i].header.epoch_id == (i + 100));
        OCTULIP_CHECK(banks[i].header.status == octulip::core::BankState::Ready);
        OCTULIP_CHECK(banks[i].data[0] == static_cast<uint8_t>(i & 0xFF));
        OCTULIP_CHECK(banks[i].data[octulip::core::BankPayload::USABLE_DATA_SIZE - 1] == 0x5A);
    }

    std::cout << " -> Tahsis Edilen Boyut: " << arena.size() << " bayt (" << arena.size() / 1024 << " KB)\n";
    std::cout << " -> Kilit Durumu (mlock/VirtualLock): " << (arena.is_locked() ? "KILITLI" : "BEST-EFFORT") << "\n";
    std::cout << " -> 24 Bank 64-Bayt Hizalama & Erisim: KUSURSUZ\n";
    std::cout << "[Octulip] Sprint 1 Tum Kontroller Basariyla Gecti!\n";

    return 0;
}
