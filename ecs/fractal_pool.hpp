#pragma once

#include "include/config.hpp"
#include <vector>
#include <cstddef>
#include <atomic>

namespace octulip::ecs {

// Fraktal Ping-Pong Component Pool
// Okuma ve yazma işlemleri farklı bellek kürelerinde (A ve B) yapıldığı için
// sistemler arası Data Race (Veri Yarışı) tamamen ortadan kalkar.
template <typename T>
class alignas(64) FractalPool {
private:
    alignas(64) std::vector<T> sphere_a_;
    alignas(64) std::vector<T> sphere_b_;
    alignas(64) std::atomic<bool> is_a_readable_{true};

public:
    explicit FractalPool(size_t capacity) {
        sphere_a_.resize(capacity);
        sphere_b_.resize(capacity);
    }

    // Sistemlerin okuyacağı aktif (önceki frame) veri
    [[nodiscard]] const T* read_data() const noexcept {
        return is_a_readable_.load(std::memory_order_acquire) ? sphere_a_.data() : sphere_b_.data();
    }

    // Sistemlerin yazacağı pasif (yeni frame) veri
    [[nodiscard]] T* write_data() noexcept {
        return is_a_readable_.load(std::memory_order_acquire) ? sphere_b_.data() : sphere_a_.data();
    }

    // Frame sonu: Kütleri yer değiştir (Ping-Pong)
    void swap_spheres() noexcept {
        is_a_readable_.store(!is_a_readable_.load(std::memory_order_relaxed), std::memory_order_release);
    }

    [[nodiscard]] size_t size() const noexcept {
        return sphere_a_.size();
    }
};

} // namespace octulip::ecs
