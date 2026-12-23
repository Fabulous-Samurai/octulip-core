#pragma once

#include <cstddef>
#include <cstdint>

namespace octulip::core {

// Temel görev yapısı
struct OctulipTask {
    // Görev fonksiyonu: void* arg, uint32_t worker_id
    void (*fn)(void*, uint32_t) = nullptr;
    void* arg = nullptr;
    size_t task_id = 0;
};

} // namespace octulip::core
