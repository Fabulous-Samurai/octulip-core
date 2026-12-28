#pragma once

#include "simd/data_structs.hpp"
#include "simd/math_kernel.hpp"
#include "gpu/dispatch_kernel.hpp"
#include <cstddef>

namespace octulip::gpu {

// CPU-GPU Geçiş Karar Vericisi (Heterojen Dispatcher)
// Veri miktarına ve sistemin mevcut yüküne göre hesaplama yerini (CPU vs GPU) seçer.
class HeterogeneousDispatcher {
private:
    GpuDispatcher gpu_;
    size_t cpu_threshold_; // Bu sayının üstünde veri GPU'ya gider

public:
    explicit HeterogeneousDispatcher(size_t cpu_threshold = 4096) noexcept
        : cpu_threshold_(cpu_threshold) {}

    // Veriyi al, en uygun hedefe (CPU veya GPU) dispatch et
    void dispatch(const math::Vec3SOA& soa, size_t count) noexcept {
        if (count == 0) {
            gpu_.prepare_dispatch(soa, 0);
            return;
        }

        if (count > cpu_threshold_) {
            // Yüksek hacim: GPU'ya (AoSoA) gönder
            gpu_.prepare_dispatch(soa, count);
            gpu_.dispatch();
        } else {
            // Düşük hacim: CPU'da (SOA) SIMD ile hallet (Branchless & Fast)
            math::Vec3SOA local{soa.x, soa.y, soa.z, soa.count};
            math::NormalizeVec3SOA(local, count);
        }
    }

    [[nodiscard]] const GpuDispatcher& get_gpu_dispatcher() const noexcept { return gpu_; }
    void set_cpu_threshold(size_t threshold) noexcept { cpu_threshold_ = threshold; }
};

} // namespace octulip::gpu
