#pragma once

#include <algorithm>
#include <chrono>
#include <fstream>
#include <atomic>
#include <array>
#include <string>
#include <cstring>
#include <cstdio>
#include <format>
#include <memory>
#include <thread>

namespace octulip::core {

#ifdef OCTULIP_ENABLE_PROFILING
    #define OCTULIP_PROFILE_BEGIN(filepath) octulip::core::Profiler::get().begin_profile(filepath)
    #define OCTULIP_PROFILE_END() octulip::core::Profiler::get().end_profile()
    #define OCTULIP_PROFILE_SCOPE(name) octulip::core::ScopeTimer __scope_timer(name)
    #define OCTULIP_PROFILE_THREAD_START(name) octulip::core::Profiler::register_thread(name)
#else
    #define OCTULIP_PROFILE_BEGIN(filepath)
    #define OCTULIP_PROFILE_END()
    #define OCTULIP_PROFILE_SCOPE(name)
    #define OCTULIP_PROFILE_THREAD_START(name)
#endif

struct ProfileEvent {
    const char* name;
    const char* category;
    int64_t start_us;
    int64_t end_us;
    uint32_t thread_id;
};

constexpr size_t MAX_EVENTS_PER_THREAD = 65536;

struct alignas(64) ThreadBuffer {
    std::atomic<uint32_t> event_count{0};
    uint32_t thread_id{0};
    std::array<char, 32> name{};
    std::array<ProfileEvent, MAX_EVENTS_PER_THREAD> events;

    void add_event(const char* n, const char* c, int64_t s, int64_t e) noexcept {
        uint32_t idx = event_count.load(std::memory_order_relaxed);
        for (;;) {
            if (idx >= static_cast<uint32_t>(MAX_EVENTS_PER_THREAD)) return;
            if (event_count.compare_exchange_weak(idx, idx + 1u,
                                                  std::memory_order_relaxed,
                                                  std::memory_order_relaxed)) {
                events[idx] = {n, c, s, e, thread_id};
                return;
            }
        }
    }
};

class Profiler {
private:
    std::atomic<bool> is_active_{false};
    int64_t start_time_{0};

    static constexpr uint32_t MAX_THREADS = 64;
    std::atomic<uint32_t> thread_index_{0};
    std::array<std::unique_ptr<ThreadBuffer>, MAX_THREADS> thread_buffers_{};

    // Thread-local cache (Sadece 1 kere allocate edilir)
    static thread_local ThreadBuffer* current_thread_buffer_;

    Profiler() = default;

public:
    static Profiler& get() {
        static Profiler instance;
        return instance;
    }

    static int64_t get_timestamp_us() noexcept {
        auto now = std::chrono::high_resolution_clock::now();
        return std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
    }

    static ThreadBuffer& register_thread(const char* name) {
        // Eğer bu thread zaten kayıt edildiyse, direkt cache'lenen buffer'ı dön
        if (current_thread_buffer_) {
            return *current_thread_buffer_;
        }

        Profiler& profiler = get();
        uint32_t idx = profiler.thread_index_.load(std::memory_order_relaxed);
        for (;;) {
            if (idx >= MAX_THREADS) {
                // Fallback
                thread_local ThreadBuffer dummy_buf;
                current_thread_buffer_ = &dummy_buf;
                return dummy_buf;
            }
            if (profiler.thread_index_.compare_exchange_weak(
                    idx, idx + 1u, std::memory_order_relaxed,
                    std::memory_order_relaxed)) {
                break;
            }
        }

        auto buf = std::make_unique<ThreadBuffer>();
        buf->thread_id = idx;
        const auto res = std::format_to_n(buf->name.data(), buf->name.size() - 1, "{}", name ? name : "");
        *res.out = '\0';
        ThreadBuffer* raw = buf.get();
        profiler.thread_buffers_[idx] = std::move(buf);
        current_thread_buffer_ = raw;
        return *raw;
    }

    void begin_profile(const char* filepath = "octulip_trace.json") {
        (void) filepath;
        if (is_active_.exchange(true)) return;
        start_time_ = get_timestamp_us();
    }

    void end_profile(const char* filepath = "octulip_trace.json") {
        if (!is_active_.exchange(false)) return;

        std::ofstream output(filepath, std::ios::out | std::ios::trunc);
        if (!output.is_open()) return;

        output << "[";
        bool first_event = true;

        const uint32_t threads = std::min<uint32_t>(
            thread_index_.load(std::memory_order_relaxed), MAX_THREADS);
        for (uint32_t i = 0; i < threads; ++i) {
            ThreadBuffer* buf = thread_buffers_[i].get();
            if (!buf) continue;

            const uint32_t count = std::min<uint32_t>(
                buf->event_count.load(std::memory_order_relaxed),
                static_cast<uint32_t>(MAX_EVENTS_PER_THREAD));
            for (uint32_t j = 0; j < count; ++j) {
                const auto& evt = buf->events[j];
                if (!first_event) output << ",";
                first_event = false;

                output << R"({"name":")" << (evt.name ? evt.name : "") << R"(",)"
                       << R"("cat":")" << (evt.category ? evt.category : "") << R"(",)"
                       << R"("ph":"X",)"
                       << "\"ts\":" << (evt.start_us - start_time_) << ","
                       << "\"dur\":" << (evt.end_us - evt.start_us) << ","
                       << "\"pid\":1,"
                       << "\"tid\":" << evt.thread_id << "}";
            }
        }
        output << "]";
        output.close();
    }
};

// Thread-local static member tanımı
thread_local ThreadBuffer* Profiler::current_thread_buffer_ = nullptr;

class ScopeTimer {
private:
    const char* name_;
    const char* category_;
    int64_t start_;
    ThreadBuffer* buffer_;
public:
    explicit ScopeTimer(const char* name, const char* category = "core") noexcept
        : name_(name), category_(category) {
        start_ = Profiler::get_timestamp_us();
        buffer_ = &Profiler::register_thread(""); // Artık sadece 1 kere çalışır, Wait-Free!
    }

    ScopeTimer(const ScopeTimer&) = delete;
    ScopeTimer& operator=(const ScopeTimer&) = delete;
    ScopeTimer(ScopeTimer&&) = delete;
    ScopeTimer& operator=(ScopeTimer&&) = delete;

    ~ScopeTimer() noexcept {
        int64_t end = Profiler::get_timestamp_us();
        buffer_->add_event(name_, category_, start_, end);
    }
};

} // namespace octulip::core
