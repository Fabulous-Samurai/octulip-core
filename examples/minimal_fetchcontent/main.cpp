#include "backend/memory_os.hpp"
#include "supervisor/memory_supervisor.hpp"

#include <iostream>

int main() {
    constexpr size_t kSlabsPerPool = 4;
    const size_t total_banks =
        octulip::core::POOL_COUNT * (octulip::core::PETALS_PER_POOL + kSlabsPerPool);

    octulip::backend::PinnedMemoryArena arena;
    if (!arena.allocate(total_banks * octulip::core::BANK_PAGE_SIZE)) {
        std::cerr << "PinnedMemoryArena allocation failed\n";
        return 1;
    }

    octulip::supervisor::OctahedralMemorySupervisor supervisor;
    if (!supervisor.initialize_in_arena(arena.data(), arena.size(), kSlabsPerPool)) {
        std::cerr << "OctahedralMemorySupervisor init failed\n";
        return 1;
    }

    std::cout << "octulip::core smoke OK (pools=" << octulip::core::POOL_COUNT
              << ", arena_bytes=" << arena.size() << ")\n";
    return 0;
}
