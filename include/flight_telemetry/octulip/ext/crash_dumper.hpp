#pragma once

// ============================================================================
// include/flight_telemetry/octulip/ext/crash_dumper.hpp
// Octulip v2.6 — Signal-safe black-box crash dumper using pre-opened handle.
// Zero heap allocations, zero stdio/iostreams, zero locks on dump path.
// Promoted from private extension to public octulip-core per ADR-0003.
// ============================================================================

#include <atomic>
#include <bit>
#include <csignal>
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
inline constexpr uint32_t kFlightDumpVersionChunked = 2u;
inline constexpr uint32_t kDefaultTelemetrySampleSize = 64u;
inline constexpr uint32_t kFlightDumpFlagRingUnwrapped = 1u << 0;
inline constexpr uint32_t kFlightDumpFlagFsynced = 1u << 1;
inline constexpr uint32_t kFlightDumpFlagGuardSlot = 1u << 2;
inline constexpr uint32_t kFlightDumpFlagChunked = 1u << 3;
inline constexpr uint32_t kFlightChunkMagic = 0x4B48434Fu; // "OCHK"
inline constexpr std::size_t kDefaultChunkSamples = 64u; // 4096 B per chunk

// 32-byte per-chunk header for v2 chunked crash dumps (partial recovery).
struct alignas(8) FlightChunkHeader {
  uint32_t magic{kFlightChunkMagic};
  uint32_t chunk_index{0};
  uint32_t sample_count{0};
  uint32_t payload_bytes{0};
  uint64_t checksum_fnv1a64{0};
  uint64_t reserved{0};
};
static_assert(sizeof(FlightChunkHeader) == 32,
              "FlightChunkHeader must be exactly 32 bytes");
static_assert(std::is_trivially_copyable_v<FlightChunkHeader>,
              "FlightChunkHeader must be trivially copyable");

// Incremental 64-bit FNV-1a update (signal-safe, zero allocations).
[[nodiscard]] inline uint64_t compute_fnv1a64_update(uint64_t hash,
                                                     const std::byte *data,
                                                     std::size_t bytes) noexcept {
  if (!data)
    return hash;
  for (std::size_t i = 0; i < bytes; ++i) {
    hash ^= static_cast<uint64_t>(std::to_integer<uint8_t>(data[i]));
    hash *= 1099511628211ULL;
  }
  return hash;
}

// Standard 64-bit FNV-1a checksum (signal-safe, zero allocations).
[[nodiscard]] inline uint64_t compute_fnv1a64(const std::byte *data,
                                              std::size_t bytes) noexcept {
  return compute_fnv1a64_update(14695981039346656037ULL, data, bytes);
}

// 64-byte crash dump header written ahead of tail/span/ring telemetry payload.
struct alignas(8) FlightDumpHeader {
  uint64_t magic{kFlightDumpMagic};
  uint32_t version{kFlightDumpVersion};
  uint32_t sample_size{kDefaultTelemetrySampleSize};
  uint64_t sample_count{0};
  uint64_t payload_bytes{0};
  uint64_t checksum_fnv1a64{0};
  uint64_t tsc_freq_hz{0};
  uint32_t dump_flags{0};
  uint32_t reserved_u32{0};
  uint8_t reserved[8]{};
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
  std::atomic<NativeHandle> handle_{kInvalidHandle};
  std::atomic<const std::byte *> buffer_ptr_{nullptr};
  std::atomic<std::size_t> buffer_bytes_{0};
  std::atomic<const std::byte *> ring_ptr_{nullptr};
  std::atomic<std::size_t> ring_slot_count_{0};
  std::atomic<std::size_t> ring_slot_bytes_{0};
  std::atomic<const std::atomic<uint64_t> *> ring_write_seq_ptr_{nullptr};
  std::atomic<uint64_t> ring_tsc_freq_hz_{0};
  std::atomic<bool> ring_chunked_{false};
  std::atomic<bool> dumped_{false};

  static_assert(std::atomic<bool>::is_always_lock_free,
                "CrashDumper requires lock-free atomic<bool>");

  NativeHandle load_handle() const noexcept {
    return handle_.load(std::memory_order_acquire);
  }

  static void flush_handle(NativeHandle fd) noexcept {
    if (fd == kInvalidHandle)
      return;
#if defined(_WIN32)
    (void)FlushFileBuffers(fd);
#else
    (void)::fsync(fd);
#endif
  }

  [[nodiscard]] std::size_t
  write_all_signal_safe(NativeHandle fd, const std::byte *data,
                        std::size_t bytes) const noexcept {
    if (fd == kInvalidHandle || !data || bytes == 0)
      return 0;
    std::size_t written_total = 0;
    while (written_total < bytes) {
      const std::size_t remaining = bytes - written_total;
#if defined(_WIN32)
      const DWORD chunk = (remaining > 0x40000000ULL)
                              ? static_cast<DWORD>(0x40000000ULL)
                              : static_cast<DWORD>(remaining);
      DWORD written = 0;
      if (!WriteFile(fd, data + written_total, chunk, &written, nullptr) ||
          written == 0) {
        break;
      }
      written_total += static_cast<std::size_t>(written);
#else
      const ssize_t rc = ::write(fd, data + written_total, remaining);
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
    const NativeHandle h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                       CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
    const NativeHandle h = ::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
#endif
    handle_.store(h, std::memory_order_release);
    dumped_.store(false, std::memory_order_release);
    return h != kInvalidHandle;
  }

  // Bind pre-allocated snapshot buffer (must outlive dump call).
  void bind_buffer(std::span<const std::byte> buffer) noexcept {
    buffer_ptr_.store(buffer.data(), std::memory_order_release);
    buffer_bytes_.store(buffer.size(), std::memory_order_release);
  }

  // Bind power-of-two overwrite ring buffer + monotonic write counter.
  void bind_ring_buffer(const std::byte *ring_base, std::size_t slot_count,
                        std::size_t slot_bytes,
                        const std::atomic<uint64_t> *write_seq_ptr,
                        uint64_t tsc_freq_hz = 0,
                        bool chunked = false) noexcept {
    ring_ptr_.store(ring_base, std::memory_order_release);
    ring_slot_count_.store(slot_count, std::memory_order_release);
    ring_slot_bytes_.store(slot_bytes, std::memory_order_release);
    ring_write_seq_ptr_.store(write_seq_ptr, std::memory_order_release);
    ring_tsc_freq_hz_.store(tsc_freq_hz, std::memory_order_release);
    ring_chunked_.store(chunked, std::memory_order_release);
  }

  void close() noexcept {
    const NativeHandle h = handle_.exchange(kInvalidHandle, std::memory_order_acq_rel);
    if (h != kInvalidHandle) {
#if defined(_WIN32)
      CloseHandle(h);
#else
      ::close(h);
#endif
    }
  }

  [[nodiscard]] bool is_open() const noexcept {
    return load_handle() != kInvalidHandle;
  }
  [[nodiscard]] bool already_dumped() const noexcept {
    return dumped_.load(std::memory_order_acquire);
  }

  // Signal-safe: dumps up to max_bytes from the tail of the bound buffer.
  // Performs ZERO heap allocations and uses only WriteFile / POSIX write.
  [[nodiscard]] std::size_t
  dump_last_bytes(std::size_t max_bytes, uint64_t tsc_freq_hz = 0) noexcept {
    const NativeHandle fd = load_handle();
    const std::byte *buf = buffer_ptr_.load(std::memory_order_acquire);
    const std::size_t buf_bytes = buffer_bytes_.load(std::memory_order_acquire);
    if (fd == kInvalidHandle || !buf || buf_bytes == 0 || max_bytes == 0) {
      return 0;
    }
    bool expected = false;
    if (!dumped_.compare_exchange_strong(expected, true,
                                         std::memory_order_acq_rel)) {
      return 0;
    }
    const std::size_t to_write =
        (max_bytes < buf_bytes) ? max_bytes : buf_bytes;
    const std::byte *start = buf + (buf_bytes - to_write);

    FlightDumpHeader hdr{};
    hdr.sample_size = kDefaultTelemetrySampleSize;
    hdr.sample_count = to_write / kDefaultTelemetrySampleSize;
    hdr.payload_bytes = to_write;
    hdr.checksum_fnv1a64 = compute_fnv1a64(start, to_write);
    hdr.tsc_freq_hz = tsc_freq_hz;
    hdr.dump_flags = kFlightDumpFlagFsynced;

    const std::size_t hwritten = write_all_signal_safe(
        fd, reinterpret_cast<const std::byte *>(&hdr), sizeof(hdr));
    const std::size_t pwritten = write_all_signal_safe(fd, start, to_write);
    flush_handle(fd);
    return hwritten + pwritten;
  }

  // Direct signal-safe dump for an arbitrary contiguous span (e.g. a
  // FrozenView).
  [[nodiscard]] std::size_t dump_span(std::span<const std::byte> data,
                                      uint64_t tsc_freq_hz = 0) noexcept {
    const NativeHandle fd = load_handle();
    if (fd == kInvalidHandle || !data.data() || data.size() == 0) {
      return 0;
    }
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
    hdr.tsc_freq_hz = tsc_freq_hz;
    hdr.dump_flags = kFlightDumpFlagFsynced;

    const std::size_t hwritten = write_all_signal_safe(
        fd, reinterpret_cast<const std::byte *>(&hdr), sizeof(hdr));
    const std::size_t pwritten =
        write_all_signal_safe(fd, data.data(), data.size());
    flush_handle(fd);
    return hwritten + pwritten;
  }

  // Signal-safe zero-copy chronological dump of a power-of-two overwrite ring.
  // Reserves 1 tear-free guard slot when wrapped so the active producer slot is
  // never read mid-write. Writes 1 or 2 contiguous slices with exact FNV-1a64.
  [[nodiscard]] std::size_t
  dump_ring_buffer(const std::byte *ring_base, std::size_t slot_count,
                   std::size_t slot_bytes, uint64_t total_written,
                   uint64_t tsc_freq_hz = 0) noexcept {
    const NativeHandle fd = load_handle();
    if (fd == kInvalidHandle || !ring_base || slot_count < 2 ||
        !std::has_single_bit(slot_count) || slot_bytes == 0 ||
        total_written == 0) {
      return 0;
    }
    bool expected = false;
    if (!dumped_.compare_exchange_strong(expected, true,
                                         std::memory_order_acq_rel)) {
      return 0;
    }

    const std::size_t mask = slot_count - 1ULL;
    const bool wrapped = (total_written >= slot_count);
    const std::size_t sample_count =
        wrapped ? (slot_count - 1ULL) : static_cast<std::size_t>(total_written);
    const std::size_t start_idx =
        wrapped ? static_cast<std::size_t>((total_written + 1ULL) & mask)
                : 0ULL;

    const std::size_t first_count =
        (sample_count < (slot_count - start_idx)) ? sample_count
                                                  : (slot_count - start_idx);
    const std::size_t second_count = sample_count - first_count;

    const std::byte *first_ptr = ring_base + (start_idx * slot_bytes);
    const std::size_t first_bytes = first_count * slot_bytes;
    const std::byte *second_ptr = ring_base;
    const std::size_t second_bytes = second_count * slot_bytes;

    uint64_t hash = compute_fnv1a64(first_ptr, first_bytes);
    if (second_bytes > 0) {
      hash = compute_fnv1a64_update(hash, second_ptr, second_bytes);
    }

    FlightDumpHeader hdr{};
    hdr.sample_size = static_cast<uint32_t>(slot_bytes);
    hdr.sample_count = static_cast<uint64_t>(sample_count);
    hdr.payload_bytes = static_cast<uint64_t>(first_bytes + second_bytes);
    hdr.checksum_fnv1a64 = hash;
    hdr.tsc_freq_hz = tsc_freq_hz;
    hdr.dump_flags = kFlightDumpFlagRingUnwrapped | kFlightDumpFlagFsynced |
                     kFlightDumpFlagGuardSlot;

    std::size_t written = write_all_signal_safe(
        fd, reinterpret_cast<const std::byte *>(&hdr), sizeof(hdr));
    written += write_all_signal_safe(fd, first_ptr, first_bytes);
    if (second_bytes > 0) {
      written += write_all_signal_safe(fd, second_ptr, second_bytes);
    }
    flush_handle(fd);
    return written;
  }

  // Signal-safe zero-alloc chunked v2 writer for 1 or 2 contiguous slices.
  [[nodiscard]] std::size_t
  write_chunked_slices(NativeHandle fd, const std::byte *first_ptr,
                       std::size_t first_count, const std::byte *second_ptr,
                       std::size_t second_count, std::size_t slot_bytes,
                       uint64_t tsc_freq_hz, uint32_t base_flags,
                       std::size_t chunk_samples) noexcept {
    if (chunk_samples == 0) {
      chunk_samples = kDefaultChunkSamples;
    }
    const std::size_t total_samples = first_count + second_count;
    const std::size_t first_chunks =
        (first_count == 0) ? 0
                           : ((first_count + chunk_samples - 1ULL) /
                              chunk_samples);
    const std::size_t second_chunks =
        (second_count == 0) ? 0
                            : ((second_count + chunk_samples - 1ULL) /
                               chunk_samples);
    const std::size_t total_chunks = first_chunks + second_chunks;
    const std::size_t total_stream_bytes =
        total_chunks * sizeof(FlightChunkHeader) + total_samples * slot_bytes;

    uint64_t total_hash = 14695981039346656037ULL;
    if (first_count > 0) {
      total_hash =
          compute_fnv1a64_update(total_hash, first_ptr, first_count * slot_bytes);
    }
    if (second_count > 0) {
      total_hash = compute_fnv1a64_update(total_hash, second_ptr,
                                          second_count * slot_bytes);
    }

    FlightDumpHeader hdr{};
    hdr.version = kFlightDumpVersionChunked;
    hdr.sample_size = static_cast<uint32_t>(slot_bytes);
    hdr.sample_count = static_cast<uint64_t>(total_samples);
    hdr.payload_bytes = static_cast<uint64_t>(total_stream_bytes);
    hdr.checksum_fnv1a64 = total_hash;
    hdr.tsc_freq_hz = tsc_freq_hz;
    hdr.dump_flags = base_flags | kFlightDumpFlagChunked | kFlightDumpFlagFsynced;

    std::size_t written = write_all_signal_safe(
        fd, reinterpret_cast<const std::byte *>(&hdr), sizeof(hdr));

    uint32_t chunk_index = 0;
    auto emit_slice = [&](const std::byte *base, std::size_t count) noexcept {
      std::size_t off = 0;
      while (off < count) {
        const std::size_t take =
            ((count - off) < chunk_samples) ? (count - off) : chunk_samples;
        const std::byte *ptr = base + (off * slot_bytes);
        const std::size_t cbytes = take * slot_bytes;
        FlightChunkHeader chdr{};
        chdr.magic = kFlightChunkMagic;
        chdr.chunk_index = chunk_index++;
        chdr.sample_count = static_cast<uint32_t>(take);
        chdr.payload_bytes = static_cast<uint32_t>(cbytes);
        chdr.checksum_fnv1a64 = compute_fnv1a64(ptr, cbytes);
        written += write_all_signal_safe(
            fd, reinterpret_cast<const std::byte *>(&chdr), sizeof(chdr));
        written += write_all_signal_safe(fd, ptr, cbytes);
        off += take;
      }
    };

    if (first_count > 0) {
      emit_slice(first_ptr, first_count);
    }
    if (second_count > 0) {
      emit_slice(second_ptr, second_count);
    }
    flush_handle(fd);
    return written;
  }

  // Signal-safe zero-copy chunked v2 dump of a contiguous span.
  [[nodiscard]] std::size_t
  dump_span_chunked(std::span<const std::byte> data, uint64_t tsc_freq_hz = 0,
                    std::size_t chunk_samples = kDefaultChunkSamples) noexcept {
    const NativeHandle fd = load_handle();
    const std::size_t slot_bytes = kDefaultTelemetrySampleSize;
    if (fd == kInvalidHandle || !data.data() || data.size() < slot_bytes) {
      return 0;
    }
    bool expected = false;
    if (!dumped_.compare_exchange_strong(expected, true,
                                         std::memory_order_acq_rel)) {
      return 0;
    }
    const std::size_t sample_count = data.size() / slot_bytes;
    return write_chunked_slices(fd, data.data(), sample_count, nullptr, 0,
                                slot_bytes, tsc_freq_hz, 0u, chunk_samples);
  }

  // Signal-safe zero-copy chunked v2 dump of a power-of-two overwrite ring.
  // Uses the same tear-free guard slot as dump_ring_buffer().
  [[nodiscard]] std::size_t
  dump_ring_buffer_chunked(const std::byte *ring_base, std::size_t slot_count,
                           std::size_t slot_bytes, uint64_t total_written,
                           uint64_t tsc_freq_hz = 0,
                           std::size_t chunk_samples =
                               kDefaultChunkSamples) noexcept {
    const NativeHandle fd = load_handle();
    if (fd == kInvalidHandle || !ring_base || slot_count < 2 ||
        !std::has_single_bit(slot_count) || slot_bytes == 0 ||
        total_written == 0) {
      return 0;
    }
    bool expected = false;
    if (!dumped_.compare_exchange_strong(expected, true,
                                         std::memory_order_acq_rel)) {
      return 0;
    }

    const std::size_t mask = slot_count - 1ULL;
    const bool wrapped = (total_written >= slot_count);
    const std::size_t sample_count =
        wrapped ? (slot_count - 1ULL) : static_cast<std::size_t>(total_written);
    const std::size_t start_idx =
        wrapped ? static_cast<std::size_t>((total_written + 1ULL) & mask)
                : 0ULL;

    const std::size_t first_count =
        (sample_count < (slot_count - start_idx)) ? sample_count
                                                  : (slot_count - start_idx);
    const std::size_t second_count = sample_count - first_count;
    const std::byte *first_ptr = ring_base + (start_idx * slot_bytes);
    const std::byte *second_ptr = ring_base;

    return write_chunked_slices(
        fd, first_ptr, first_count, second_ptr, second_count, slot_bytes,
        tsc_freq_hz, kFlightDumpFlagRingUnwrapped | kFlightDumpFlagGuardSlot,
        chunk_samples);
  }

  // Signal-safe dump of the previously bound overwrite ring buffer.
  [[nodiscard]] std::size_t dump_bound_ring() noexcept {
    const std::byte *base = ring_ptr_.load(std::memory_order_acquire);
    const std::size_t slot_count =
        ring_slot_count_.load(std::memory_order_acquire);
    const std::size_t slot_bytes =
        ring_slot_bytes_.load(std::memory_order_acquire);
    const auto *seq_ptr = ring_write_seq_ptr_.load(std::memory_order_acquire);
    const uint64_t tsc_freq_hz =
        ring_tsc_freq_hz_.load(std::memory_order_acquire);
    const bool chunked = ring_chunked_.load(std::memory_order_acquire);
    if (!base || !seq_ptr) {
      return 0;
    }
    const uint64_t total = seq_ptr->load(std::memory_order_acquire);
    if (chunked) {
      return dump_ring_buffer_chunked(base, slot_count, slot_bytes, total,
                                      tsc_freq_hz, kDefaultChunkSamples);
    }
    return dump_ring_buffer(base, slot_count, slot_bytes, total, tsc_freq_hz);
  }

  // Signal-safe chunked v2 dump of the previously bound overwrite ring buffer.
  [[nodiscard]] std::size_t dump_bound_ring_chunked(
      std::size_t chunk_samples = kDefaultChunkSamples) noexcept {
    const std::byte *base = ring_ptr_.load(std::memory_order_acquire);
    const std::size_t slot_count =
        ring_slot_count_.load(std::memory_order_acquire);
    const std::size_t slot_bytes =
        ring_slot_bytes_.load(std::memory_order_acquire);
    const auto *seq_ptr = ring_write_seq_ptr_.load(std::memory_order_acquire);
    const uint64_t tsc_freq_hz =
        ring_tsc_freq_hz_.load(std::memory_order_acquire);
    if (!base || !seq_ptr) {
      return 0;
    }
    const uint64_t total = seq_ptr->load(std::memory_order_acquire);
    return dump_ring_buffer_chunked(base, slot_count, slot_bytes, total,
                                    tsc_freq_hz, chunk_samples);
  }
};

inline std::atomic<CrashDumper *> g_active_crash_dumper{nullptr};

#if defined(_WIN32)
inline LONG WINAPI octulip_flight_unhandled_exception_filter(
    EXCEPTION_POINTERS * /*info*/) noexcept {
  CrashDumper *dumper = g_active_crash_dumper.load(std::memory_order_acquire);
  if (dumper) {
    if (dumper->dump_bound_ring() == 0) {
      (void)dumper->dump_last_bytes(static_cast<std::size_t>(-1));
    }
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

inline void install_crash_signal_handlers(CrashDumper *dumper) noexcept {
  g_active_crash_dumper.store(dumper, std::memory_order_release);
  if (dumper) {
    (void)SetUnhandledExceptionFilter(
        octulip_flight_unhandled_exception_filter);
  }
}
#else
inline void octulip_flight_crash_signal_handler(int sig) noexcept {
  CrashDumper *dumper = g_active_crash_dumper.load(std::memory_order_acquire);
  if (dumper) {
    if (dumper->dump_bound_ring() == 0) {
      (void)dumper->dump_last_bytes(static_cast<std::size_t>(-1));
    }
  }
  struct sigaction dfl{};
  dfl.sa_handler = SIG_DFL;
  sigemptyset(&dfl.sa_mask);
  ::sigaction(sig, &dfl, nullptr);
  ::raise(sig);
}

inline void install_crash_signal_handlers(CrashDumper *dumper) noexcept {
  g_active_crash_dumper.store(dumper, std::memory_order_release);
  if (!dumper) {
    return;
  }
  struct sigaction sa{};
  sa.sa_handler = octulip_flight_crash_signal_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_NODEFER;
  const int sigs[] = {SIGSEGV, SIGABRT, SIGFPE, SIGBUS};
  for (int sig : sigs) {
    (void)::sigaction(sig, &sa, nullptr);
  }
}
#endif

} // namespace octulip::ext::flight
