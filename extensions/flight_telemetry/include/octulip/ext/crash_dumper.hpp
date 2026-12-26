#pragma once

// ============================================================================
// extensions/flight_telemetry/include/octulip/ext/crash_dumper.hpp
// Octulip v2.3.0 — Signal-safe black-box crash dumper using pre-opened handle.
// Zero heap allocations, zero stdio/iostreams, zero locks on dump path.
// ============================================================================

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace octulip::ext::flight {

inline constexpr uint64_t kFlightDumpMagic = 0x5448474C4654434FULL; // "OCTFLGHT"
inline constexpr uint32_t kFlightDumpVersion = 1u;
inline constexpr uint32_t kDefaultTelemetrySampleSize = 64u;

// Standard 64-bit FNV-1a checksum (signal-safe, zero allocations).
[[nodiscard]] inline uint64_t compute_fnv1a64(const std::byte *data,
                                              std::size_t bytes) noexcept {
  uint64_t hash = 14695981039346656037ULL;
  if (!data)
    return hash;
  for (std::size_t i = 0; i < bytes; ++i) {
    hash ^= static_cast<uint64_t>(std::to_integer<uint8_t>(data[i]));
    hash *= 1099511628211ULL;
  }
  return hash;
}

// 64-byte crash dump header written ahead of tail/span telemetry payload.
struct alignas(8) FlightDumpHeader {
  uint64_t magic{kFlightDumpMagic};
  uint32_t version{kFlightDumpVersion};
  uint32_t sample_size{kDefaultTelemetrySampleSize};
  uint64_t sample_count{0};
  uint64_t payload_bytes{0};
  uint64_t checksum_fnv1a64{0};
  uint8_t reserved[24]{};
};
static_assert(sizeof(FlightDumpHeader) == 64,
              "FlightDumpHeader must be exactly 64 bytes");
static_assert(std::is_trivially_copyable_v<FlightDumpHeader>,
              "FlightDumpHeader must be trivially copyable");

class CrashDumper {
public:
#if defined(_WIN32)
  using NativeHandle = HANDLE;
  static inline const NativeHandle kInvalidHandle = INVALID_HANDLE_VALUE;
#else
  using NativeHandle = int;
  static constexpr NativeHandle kInvalidHandle = -1;
#endif

private:
  NativeHandle handle_{kInvalidHandle};
  const std::byte *buffer_ptr_{nullptr};
  std::size_t buffer_bytes_{0};
  std::atomic<bool> dumped_{false};

  [[nodiscard]] std::size_t
  write_all_signal_safe(const std::byte *data,
                        std::size_t bytes) const noexcept {
    if (handle_ == kInvalidHandle || !data || bytes == 0)
      return 0;
    std::size_t written_total = 0;
    while (written_total < bytes) {
      const std::size_t remaining = bytes - written_total;
#if defined(_WIN32)
      const DWORD chunk = (remaining > 0x40000000ULL)
                              ? static_cast<DWORD>(0x40000000ULL)
                              : static_cast<DWORD>(remaining);
      DWORD written = 0;
      if (!WriteFile(handle_, data + written_total, chunk, &written, nullptr) ||
          written == 0) {
        break;
      }
      written_total += static_cast<std::size_t>(written);
#else
      const ssize_t rc = ::write(handle_, data + written_total, remaining);
      if (rc > 0) {
        written_total += static_cast<std::size_t>(rc);
      } else if (rc < 0 && errno == EINTR) {
        continue;
      } else {
        break;
      }
#endif
    }
    return written_total;
  }

public:
  CrashDumper() noexcept = default;
  ~CrashDumper() noexcept { close(); }

  CrashDumper(const CrashDumper &) = delete;
  CrashDumper &operator=(const CrashDumper &) = delete;

  // Pre-open destination file on the cold/init path before entering hot loops.
  [[nodiscard]] bool open_file(const char *path) noexcept {
    close();
    if (!path)
      return false;
#if defined(_WIN32)
    handle_ = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
    handle_ = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
#endif
    dumped_.store(false, std::memory_order_release);
    return handle_ != kInvalidHandle;
  }

  // Bind pre-allocated snapshot buffer (must outlive dump call).
  void bind_buffer(std::span<const std::byte> buffer) noexcept {
    buffer_ptr_ = buffer.data();
    buffer_bytes_ = buffer.size();
  }

  void close() noexcept {
    if (handle_ != kInvalidHandle) {
#if defined(_WIN32)
      CloseHandle(handle_);
#else
      ::close(handle_);
#endif
      handle_ = kInvalidHandle;
    }
  }

  [[nodiscard]] bool is_open() const noexcept {
    return handle_ != kInvalidHandle;
  }
  [[nodiscard]] bool already_dumped() const noexcept {
    return dumped_.load(std::memory_order_acquire);
  }

  // Signal-safe: dumps up to max_bytes from the tail of the bound buffer.
  // Performs ZERO heap allocations and uses only WriteFile / POSIX write.
  [[nodiscard]] std::size_t dump_last_bytes(std::size_t max_bytes) noexcept {
    bool expected = false;
    if (!dumped_.compare_exchange_strong(expected, true,
                                         std::memory_order_acq_rel)) {
      return 0;
    }
    if (handle_ == kInvalidHandle || !buffer_ptr_ || buffer_bytes_ == 0 ||
        max_bytes == 0) {
      return 0;
    }
    const std::size_t to_write =
        (max_bytes < buffer_bytes_) ? max_bytes : buffer_bytes_;
    const std::byte *start = buffer_ptr_ + (buffer_bytes_ - to_write);

    FlightDumpHeader hdr{};
    hdr.sample_size = kDefaultTelemetrySampleSize;
    hdr.sample_count = to_write / kDefaultTelemetrySampleSize;
    hdr.payload_bytes = to_write;
    hdr.checksum_fnv1a64 = compute_fnv1a64(start, to_write);

    const std::size_t hwritten = write_all_signal_safe(
        reinterpret_cast<const std::byte *>(&hdr), sizeof(hdr));
    return hwritten + write_all_signal_safe(start, to_write);
  }

  // Direct signal-safe dump for an arbitrary contiguous span (e.g. a
  // FrozenView).
  [[nodiscard]] std::size_t
  dump_span(std::span<const std::byte> data) noexcept {
    bool expected = false;
    if (!dumped_.compare_exchange_strong(expected, true,
                                         std::memory_order_acq_rel)) {
      return 0;
    }
    FlightDumpHeader hdr{};
    hdr.sample_size = kDefaultTelemetrySampleSize;
    hdr.sample_count = data.size() / kDefaultTelemetrySampleSize;
    hdr.payload_bytes = data.size();
    hdr.checksum_fnv1a64 = compute_fnv1a64(data.data(), data.size());

    const std::size_t hwritten = write_all_signal_safe(
        reinterpret_cast<const std::byte *>(&hdr), sizeof(hdr));
    return hwritten + write_all_signal_safe(data.data(), data.size());
  }
};

} // namespace octulip::ext::flight
