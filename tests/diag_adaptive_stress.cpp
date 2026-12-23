// ============================================================================
// tests/diag_adaptive_stress.cpp — 0xC0000409 izolasyon repro'su
//
// AMAÇ: test_adaptive_allocator'daki rastgele fastfail'i iki dünya arasında
// ayırt etmek:
//   A) Header bug'i        -> bu dosyada reproduce OLMALI (DLL'siz, GTest'siz)
//   B) DLL/CRT etkileşimi  -> bu dosya TEMIZ kalmali
//
// Derleme (CMake'e gerek yok — header-only):
//   g++ -O2 -std=c++26 -I . tests/diag_adaptive_stress.cpp -o build/diag_adaptive_stress.exe
//
// Kullanim: ./diag_adaptive_stress.exe [iterasyon]   (varsayilan 200000)
// ============================================================================

#include "core/cellular_allocator.hpp"

#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <string>

using octulip::core::CellularAllocator;

int main(int argc, char** argv) {
    const uint64_t iters = (argc > 1) ? std::strtoull(argv[1], nullptr, 10) : 200'000;

    std::printf("[diag] CellularAllocator stres: %llu iterasyon, DLL'siz/GTest'siz\n",
                static_cast<unsigned long long>(iters));

    // ---- Desen 1: GTest InflateAndDeflate'in birebir kopyasi ---------------
    {
        uint64_t ok = 0;
        for (uint64_t i = 0; i < iters; ++i) {
            CellularAllocator<256> alloc;
            void* p1 = alloc.allocate(128);
            if (!p1) { std::printf("[diag] A: allocate(128) nullptr @ %llu\n",
                                   (unsigned long long)i); return 2; }

            void* p2 = alloc.allocate(512);
            if (p2)  { std::printf("[diag] A: allocate(512) reddedilmedi @ %llu\n",
                                   (unsigned long long)i); return 3; }

            if (!alloc.inflate(1024)) { std::printf("[diag] A: inflate false @ %llu\n",
                                        (unsigned long long)i); return 4; }
            if (alloc.get_capacity() != 1024) { std::printf("[diag] A: kapasite @ %llu\n",
                                        (unsigned long long)i); return 5; }

            void* p3 = alloc.allocate(512);
            if (!p3) { std::printf("[diag] A: allocate(512) nullptr @ %llu\n",
                                  (unsigned long long)i); return 6; }
            (void)p3;

            alloc.swap_banks();
            if (!alloc.deflate(256)) { std::printf("[diag] A: deflate false @ %llu\n",
                                      (unsigned long long)i); return 7; }
            if (alloc.get_capacity() != 256) { std::printf("[diag] A: deflate kapasite @ %llu\n",
                                        (unsigned long long)i); return 8; }
            ++ok;
        }
        std::printf("[diag] Desen A (inflate/deflate) temiz: %llu\n",
                    static_cast<unsigned long long>(ok));
    }

    // ---- Desen 2: write -> inflate -> swap -> read (veri kaybi?) ------------
    {
        uint64_t ok = 0;
        for (uint64_t i = 0; i < iters; ++i) {
            CellularAllocator<128> alloc;
            uint8_t* data = static_cast<uint8_t*>(alloc.allocate(64));
            if (!data) { std::printf("[diag] B: allocate nullptr @ %llu\n",
                                    (unsigned long long)i); return 12; }
            *data = 42;
            if (!alloc.inflate(512)) { std::printf("[diag] B: inflate false @ %llu\n",
                                      (unsigned long long)i); return 13; }
            alloc.swap_banks();
            const uint8_t* rd = static_cast<const uint8_t*>(alloc.get_active_data());
            if (!rd || *rd != 42) { std::printf("[diag] B: veri kaybi @ %llu\n",
                                    (unsigned long long)i); return 14; }
            ++ok;
        }
        std::printf("[diag] Desen B (veri koruma) temiz: %llu\n",
                    static_cast<unsigned long long>(ok));
    }

    // ---- Desen 3: Rastgele karisik stres (yeri gelerken inflate/deflate) -----
    {
        std::mt19937_64 rng(12345);
        uint64_t ops = 0;
        for (uint64_t i = 0; i < iters / 10; ++i) {
            CellularAllocator<512> alloc;
            size_t cap = 512;
            for (int step = 0; step < 64; ++step) {
                const uint32_t r = static_cast<uint32_t>(rng() % 5);
                if (r == 0) {
                    const size_t nc = 256 + (rng() % 4096);
                    if (alloc.inflate(nc)) cap = nc;
                } else if (r == 1) {
                    const size_t nc = 256 + (rng() % 2048);
                    if (nc < cap && alloc.deflate(nc)) cap = nc;
                } else if (r == 2) {
                    alloc.swap_banks(false); // clear'siz varyant da taranir
                } else if (r == 3) {
                    alloc.swap_banks(true);
                } else {
                    void* p = alloc.allocate(1 + (rng() % 128));
                    if (p) std::memset(p, 0, 16); // kucuk dokunus
                }
                ++ops;
            }
        }
        std::printf("[diag] Desen C (rastgele %llu op) temiz\n",
                    static_cast<unsigned long long>(ops));
    }

    std::printf("[diag] TUM DESENLER TEMIZ -> header bug'i dislandi, suclu DLL/CRT etkilesimi\n");
    return 0;
}
