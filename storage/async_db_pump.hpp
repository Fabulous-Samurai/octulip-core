#pragma once

#include "../protocol/reorder_buffer.hpp"
#include "record_sink.hpp"
#include <atomic>
#include <chrono>
#include <thread>

namespace octulip::storage {

/// Background cold-plane pump draining committed cells from ReorderBuffer<64> into an IRecordSink.
class AsyncDBPump {
private:
    std::jthread worker_{};
    std::atomic<bool> running_{false};
    IRecordSink& sink_;
    protocol::ReorderBuffer<64>& ring_buffer_;

    void pump_loop(std::stop_token st) noexcept {
        using namespace std::chrono_literals;

        while (!st.stop_requested()) {
            bool wrote_to_sink{false};

            if (auto committed = ring_buffer_.commit_next(); committed.has_value()) {
                (void)sink_.ingest_record(committed.value());
                wrote_to_sink = true;
            }

            if (!wrote_to_sink) {
                std::this_thread::sleep_for(1ms);
            }
        }
    }

public:
    AsyncDBPump(IRecordSink& sink, protocol::ReorderBuffer<64>& buffer) noexcept
        : sink_{sink}, ring_buffer_{buffer} {}

    AsyncDBPump(const AsyncDBPump&) = delete;
    AsyncDBPump& operator=(const AsyncDBPump&) = delete;
    AsyncDBPump(AsyncDBPump&&) = delete;
    AsyncDBPump& operator=(AsyncDBPump&&) = delete;

    ~AsyncDBPump() { stop(); }

    void start() {
        if (running_.exchange(true)) {
            return;
        }
        worker_ = std::jthread([this](std::stop_token st) { pump_loop(st); });
    }

    void stop() {
        if (!running_.exchange(false)) {
            return;
        }
        if (worker_.joinable()) {
            worker_.request_stop();
            worker_.join();
        }

        // Drain any remaining committed records after worker exit.
        while (true) {
            auto committed = ring_buffer_.commit_next();
            if (!committed.has_value()) {
                break;
            }
            (void)sink_.ingest_record(committed.value());
        }
    }
};

} // namespace octulip::storage
