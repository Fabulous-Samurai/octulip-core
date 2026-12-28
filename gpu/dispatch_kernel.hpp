#pragma once

#include "simd/data_structs.hpp"
#include <algorithm>
#include <vector>
#include <cstdint>
#include <cstring>

namespace octulip::gpu {

// GPU Komuta Tamponu (Simüle edilmiş)
struct alignas(64) GpuCommandBuffer {
    static constexpr size_t MAX_BLOCKS = 1024;
    math::AoSoA8x3 blocks[MAX_BLOCKS];
    uint32_t block_count{0};
    uint32_t dispatch_x{0};
    uint32_t dispatch_y{0};
    uint32_t dispatch_z{0};
    bool is_dispatched{false};
};

class GpuDispatcher {
private:
    GpuCommandBuffer command_buffer_;

public:
    GpuDispatcher() = default;

    // CPU'daki SOA verisini al, AoSoA'ya çevir ve GPU komuta tamponuna paketle
    void prepare_dispatch(const math::Vec3SOA& soa, size_t count) noexcept {
        if (count == 0) {
            command_buffer_.block_count = 0;
            command_buffer_.dispatch_x = 0;
            command_buffer_.dispatch_y = 0;
            command_buffer_.dispatch_z = 0;
            command_buffer_.is_dispatched = false;
            return;
        }

        const size_t safe_count = std::min(count, GpuCommandBuffer::MAX_BLOCKS * 8);
        const size_t num_blocks = (safe_count + 7) / 8; // Her blok 8 eleman

        // SOA'dan AoSoA'ya çevir (Highway kullanmadan standart döngü)
        size_t block_idx = 0;
        size_t i = 0;
        while (i < safe_count) {
            auto& block = command_buffer_.blocks[block_idx++];
            block = math::AoSoA8x3{};
            for (size_t j = 0; j < 8 && i < safe_count; ++j, ++i) {
                block.x[j] = soa.x[i];
                block.y[j] = soa.y[i];
                block.z[j] = soa.z[i];
            }
        }

        command_buffer_.block_count = static_cast<uint32_t>(num_blocks);
        command_buffer_.dispatch_x = static_cast<uint32_t>(num_blocks);
        command_buffer_.dispatch_y = 1;
        command_buffer_.dispatch_z = 1;
        command_buffer_.is_dispatched = false;
    }

    // GPU'ya gönderim emrini ver (Simülasyon)
    void dispatch() noexcept {
        if (command_buffer_.block_count > 0) {
            command_buffer_.is_dispatched = true;
        }
    }

    [[nodiscard]] const GpuCommandBuffer& get_command_buffer() const noexcept {
        return command_buffer_;
    }
};

} // namespace octulip::gpu
