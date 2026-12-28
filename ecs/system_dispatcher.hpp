#pragma once

#include "ecs/registry.hpp"
#include "ecs/component_pool.hpp"
#include "ecs/fractal_pool.hpp" // V1.1.0 Fraktal havuz eklendi
#include "supervisor/epoch_guard.hpp"
#include "core/work_stealing_runtime.h"
#include "include/config.hpp" // cpu_relax için
#include <vector>
#include <atomic>
#include <algorithm>
#include <concepts>

namespace octulip::ecs {

class SystemDispatcher {
public:
    // --- MEVCUT SENKRON SİSTEMLER (Küçük işler için) ---

    template <typename T, typename KernelFn>
    requires std::invocable<KernelFn, std::span<T>>
    static void execute_system(BankComponentStorage<T>& storage, KernelFn&& kernel) noexcept {
        auto span = storage.as_span();
        if (!span.empty()) {
            kernel(span);
        }
    }

    template <typename T1, typename T2, typename KernelFn>
    requires std::invocable<KernelFn, std::span<T1>, std::span<T2>>
    static void execute_soa_system(
        BankComponentStorage<T1>& storage1,
        BankComponentStorage<T2>& storage2,
        KernelFn&& kernel) noexcept
    {
        const size_t count = std::min(storage1.size(), storage2.size());
        if (count > 0) {
            kernel(
                std::span<T1>(storage1.raw_data(), count),
                std::span<T2>(storage2.raw_data(), count)
            );
        }
    }

    // --- V0.5.0 PARALEL İŞ DAĞITIM SİSTEMLERİ (Work-Stealing) ---

    // Tekil bileşen deposu üzerinde PARALEL Work-Stealing dağıtımı yapar
    template <typename T, typename KernelFn>
    requires std::invocable<KernelFn, std::span<T>>
    static void execute_system_parallel(
        octulip::core::WorkStealingRuntime& runtime,
        BankComponentStorage<T>& storage,
        KernelFn&& kernel,
        size_t chunk_size = 1024) noexcept
    {
        auto span = storage.as_span();
        if (span.empty()) return;

        const size_t total_elements = span.size();
        if (chunk_size == 0) chunk_size = 1;
        const size_t num_tasks = (total_elements + chunk_size - 1) / chunk_size;

        // Task context'leri heap'te değil, stack'te tek blok olarak ayırıyoruz (Hızlı)
        struct ChunkCtx {
            T* data_ptr;
            size_t count;
            KernelFn* kernel_ptr;
            std::atomic<size_t>* remaining;
        };

        std::vector<ChunkCtx> contexts(num_tasks);
        std::atomic<size_t> remaining_tasks(num_tasks);

        for (size_t i = 0; i < num_tasks; ++i) {
            size_t start = i * chunk_size;
            size_t end = std::min(start + chunk_size, total_elements);

            contexts[i].data_ptr = span.data() + start;
            contexts[i].count = end - start;
            contexts[i].kernel_ptr = &kernel;
            contexts[i].remaining = &remaining_tasks;

            octulip::core::OctulipTask task;
            task.fn = [](void* arg, uint32_t) {
                auto* ctx = static_cast<ChunkCtx*>(arg);
                std::span<T> chunk_span(ctx->data_ptr, ctx->count);
                (*ctx->kernel_ptr)(chunk_span); // Kernel'ı çağır (Burada SIMD çalışır)
                // v1.8.0 FIX: release — kernel'in veri yazmalarini ana thread'in
                // acquire poll'una siralar (relaxed idi; ARM'da data race'iydi)
                ctx->remaining->fetch_sub(1, std::memory_order_release);
            };
            task.arg = &contexts[i];
            task.task_id = i;

            // v1.8.0 FIX: eskiden submit(task, 0) idi — TUM isler worker 0'in
            // kuyruguna yigilir, digerleri sadece hirsizlikla beslenirdi.
            // kRoundRobin -> 8 cekirdege esit dagitim.
            runtime.submit(task, octulip::core::WorkStealingRuntime::kRoundRobin);
        }

        // Tüm görevlerin bitmesini bekle (Spin-Wait)
        while (remaining_tasks.load(std::memory_order_acquire) > 0) {
            octulip::core::cpu_relax();
        }
    }

    // İki bileşen deposu (Örn: Position + Velocity) üzerinde PARALEL Work-Stealing dağıtımı yapar
    template <typename T1, typename T2, typename KernelFn>
    requires std::invocable<KernelFn, std::span<T1>, std::span<T2>>
    static void execute_soa_system_parallel(
        octulip::core::WorkStealingRuntime& runtime,
        BankComponentStorage<T1>& storage1,
        BankComponentStorage<T2>& storage2,
        KernelFn&& kernel,
        size_t chunk_size = 1024) noexcept
    {
        const size_t total_elements = std::min(storage1.size(), storage2.size());
        if (total_elements == 0) return;
        if (chunk_size == 0) chunk_size = 1;

        const size_t num_tasks = (total_elements + chunk_size - 1) / chunk_size;

        struct ChunkCtx {
            T1* data1_ptr;
            T2* data2_ptr;
            size_t count;
            KernelFn* kernel_ptr;
            std::atomic<size_t>* remaining;
        };

        std::vector<ChunkCtx> contexts(num_tasks);
        std::atomic<size_t> remaining_tasks(num_tasks);

        for (size_t i = 0; i < num_tasks; ++i) {
            size_t start = i * chunk_size;
            size_t end = std::min(start + chunk_size, total_elements);

            contexts[i].data1_ptr = storage1.raw_data() + start;
            contexts[i].data2_ptr = storage2.raw_data() + start;
            contexts[i].count = end - start;
            contexts[i].kernel_ptr = &kernel;
            contexts[i].remaining = &remaining_tasks;

            octulip::core::OctulipTask task;
            task.fn = [](void* arg, uint32_t) {
                auto* ctx = static_cast<ChunkCtx*>(arg);
                std::span<T1> span1(ctx->data1_ptr, ctx->count);
                std::span<T2> span2(ctx->data2_ptr, ctx->count);
                (*ctx->kernel_ptr)(span1, span2);
                // v1.8.0 FIX: release (bkz. execute_system_parallel)
                ctx->remaining->fetch_sub(1, std::memory_order_release);
            };
            task.arg = &contexts[i];
            task.task_id = i;

            // v1.8.0 FIX: kRoundRobin (eskiden submit(task, 0))
            runtime.submit(task, octulip::core::WorkStealingRuntime::kRoundRobin);
        }

        while (remaining_tasks.load(std::memory_order_acquire) > 0) {
            octulip::core::cpu_relax();
        }
    }

    // --- V1.1.0: FRAKTAL ECS PING-PONG SİSTEMİ ---
    // Sistemler okuma ve yazmayı farklı kürelere yapar. Data Race sıfırdır.
    template <typename T, typename KernelFn>
    requires std::invocable<KernelFn, std::span<const T>, std::span<T>>
    static void execute_fractal_system_parallel(
        octulip::core::WorkStealingRuntime& runtime,
        FractalPool<T>& pool,
        size_t element_count,
        KernelFn&& kernel,
        size_t chunk_size = 1024) noexcept
    {
        if (element_count == 0) return;
        element_count = std::min(element_count, pool.size());
        if (element_count == 0) return;
        if (chunk_size == 0) chunk_size = 1;

        const T* read_ptr = pool.read_data();
        T* write_ptr = pool.write_data();

        const size_t num_tasks = (element_count + chunk_size - 1) / chunk_size;

        struct ChunkCtx {
            const T* read_ptr;
            T* write_ptr;
            size_t count;
            KernelFn* kernel_ptr;
            std::atomic<size_t>* remaining;
        };

        std::vector<ChunkCtx> contexts(num_tasks);
        std::atomic<size_t> remaining_tasks(num_tasks);

        for (size_t i = 0; i < num_tasks; ++i) {
            size_t start = i * chunk_size;
            size_t end = std::min(start + chunk_size, element_count);

            contexts[i].read_ptr = read_ptr + start;
            contexts[i].write_ptr = write_ptr + start;
            contexts[i].count = end - start;
            contexts[i].kernel_ptr = &kernel;
            contexts[i].remaining = &remaining_tasks;

            octulip::core::OctulipTask task;
            task.fn = [](void* arg, uint32_t) {
                auto* ctx = static_cast<ChunkCtx*>(arg);
                std::span<const T> read_span(ctx->read_ptr, ctx->count);
                std::span<T> write_span(ctx->write_ptr, ctx->count);
                (*ctx->kernel_ptr)(read_span, write_span); // Oku ve diğer küreğe yaz
                // v1.8.0 FIX: release (bkz. execute_system_parallel)
                ctx->remaining->fetch_sub(1, std::memory_order_release);
            };
            task.arg = &contexts[i];
            task.task_id = i;

            // v1.8.0 FIX: kRoundRobin (eskiden submit(task, 0))
            runtime.submit(task, octulip::core::WorkStealingRuntime::kRoundRobin);
        }

        // Tüm görevlerin bitmesini bekle
        while (remaining_tasks.load(std::memory_order_acquire) > 0) {
            octulip::core::cpu_relax();
        }

        // Tüm sistemler bitince kütleri yer değiştir
        pool.swap_spheres();
    }
};

} // namespace octulip::ecs
