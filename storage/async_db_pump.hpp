#pragma once

#include "hybrid_engine.hpp"
#include "protocol/reorder_buffer.hpp"
#include <atomic>
#include <chrono>
#include <thread>


namespace octulip::storage {

// Arka planda ReorderBuffer'ı dinleyip diske (SQLite/DuckDB) asenkron yazan
// pompa
class AsyncDBPump {
private:
  std::jthread worker_;
  std::atomic<bool> running_{false};
  HybridDatabaseEngine &db_;
  protocol::ReorderBuffer<64> &ring_buffer_;

  void pump_loop(std::stop_token st) noexcept {
    using namespace std::chrono_literals;

    while (!st.stop_requested()) {
      bool wrote_to_db = false;

      // ReorderBuffer'dan commit edilmiş verileri çekmeye çalış
      // (commit_next fonksiyonun thread-safe olduğunu varsayıyoruz)
      auto committed = ring_buffer_.commit_next();
      if (committed.has_value()) {
        (void)db_.ingest_record(committed.value());
        wrote_to_db = true;
      }

      // Eğer disk yazdıysa beklemeden devam et (Daha çok veri varsa diye)
      // Eğer yazacak veri yoksa, CPU'yu yormamak için 1ms uyuma dal (I/O
      // bekleme)
      if (!wrote_to_db) {
        std::this_thread::sleep_for(1ms);
      }
    }
  }

public:
  AsyncDBPump(HybridDatabaseEngine &db, protocol::ReorderBuffer<64> &buffer)
      : db_(db), ring_buffer_(buffer) {}

  ~AsyncDBPump() { stop(); }

  void start() {
    if (running_.exchange(true))
      return;
    // jthread otomatik stop_token'ı döngüye paslar
    worker_ = std::jthread([this](std::stop_token st) { pump_loop(st); });
  }

  void stop() {
    if (!running_.exchange(false))
      return;
    if (worker_.joinable()) {
      worker_.request_stop();
      worker_.join();
    }

    // Thread kapanırken kuyrukta kalan son verileri de diske boşalt (Drain)
    while (true) {
      auto committed = ring_buffer_.commit_next();
      if (!committed.has_value())
        break;
      (void)db_.ingest_record(committed.value());
    }
  }
};

} // namespace octulip::storage
