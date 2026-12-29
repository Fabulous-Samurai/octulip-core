#pragma once

// ============================================================================
// include/ipc/shm_arena.hpp — Octulip v2.4.0 Cross-Process Shared-Memory Arena
//
// Zero-dependency, ASLR-safe shared memory backing for inter-process Seqlock
// and SPSC channels on Windows (CreateFileMappingA / MapViewOfFile) and
// POSIX/Linux (shm_open / ftruncate / mmap / mlock).
//
// Security & ABI contract:
//   - Subscribers using ShmMode::AttachReadOnly receive OS-enforced read-only
//     mappings (PROT_READ / FILE_MAP_READ) so consumers cannot corrupt producer state.
//   - Every channel validates magic, version, ready_flag, payload_bytes, and a
//     compile-time FNV-1a64 layout_hash before exposing mapped memory.
//   - Zero raw pointers may be placed inside shared memory; use offsets or indices.
// ============================================================================

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace octulip::ipc {

inline constexpr uint64_t kShmMagic   = 0x4F435453484D3031ULL; // "OCTSHM01"
inline constexpr uint32_t kShmVersion = 1u;

enum class ShmMode : uint8_t {
    OwnerCreate,
    AttachReadWrite,
    AttachReadOnly
};

[[nodiscard]] constexpr uint64_t fnv1a64_mix(uint64_t h, uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) {
        h ^= (v >> (i * 8)) & 0xFFULL;
        h *= 0x100000001b3ULL;
    }
    return h;
}

[[nodiscard]] constexpr uint64_t fnv1a64_str(std::string_view sv,
                                             uint64_t seed = 0xcbf29ce484222325ULL) noexcept {
    uint64_t h = seed;
    for (char c : sv) {
        h ^= static_cast<uint64_t>(static_cast<unsigned char>(c));
        h *= 0x100000001b3ULL;
    }
    return h;
}

struct alignas(64) ShmHeader {
    uint64_t              magic{0};
    uint32_t              version{0};
    uint32_t              header_bytes{0};
    uint64_t              payload_bytes{0};
    uint64_t              layout_hash{0};
    uint64_t              owner_pid{0};
    std::atomic<uint64_t> heartbeat_ns{0};
    std::atomic<uint32_t> ready_flag{0};
    uint32_t              reserved{0};
};

static_assert(sizeof(ShmHeader) == 64, "ShmHeader must fit exactly one 64B cache line");
static_assert(alignof(ShmHeader) == 64);

namespace detail {

inline uint64_t current_pid() noexcept {
#if defined(_WIN32)
    return static_cast<uint64_t>(GetCurrentProcessId());
#else
    return static_cast<uint64_t>(getpid());
#endif
}

inline std::string sanitize_shm_name(std::string_view raw) {
    std::string clean;
    clean.reserve(raw.size() + 8);
    for (char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            clean.push_back(c);
        } else {
            clean.push_back('_');
        }
    }
    if (clean.empty()) {
        clean = "octulip_shm";
    }
#if defined(_WIN32)
    return "Local\\" + clean;
#else
    return "/" + clean;
#endif
}

} // namespace detail

class ShmArena {
public:
    ShmArena() noexcept = default;

    ~ShmArena() noexcept {
        close();
    }

    ShmArena(const ShmArena&) = delete;
    ShmArena& operator=(const ShmArena&) = delete;

    ShmArena(ShmArena&& other) noexcept {
        move_from(other);
    }

    ShmArena& operator=(ShmArena&& other) noexcept {
        if (this != &other) {
            close();
            move_from(other);
        }
        return *this;
    }

    [[nodiscard]] bool open(std::string_view name,
                            std::size_t payload_bytes,
                            uint64_t layout_hash,
                            ShmMode mode,
                            bool unlink_on_close = true) noexcept {
        close();
        if (payload_bytes == 0 || payload_bytes > (SIZE_MAX - sizeof(ShmHeader))) {
            return false;
        }
        const std::size_t total_bytes = sizeof(ShmHeader) + payload_bytes;
        const std::string os_name = detail::sanitize_shm_name(name);

#if defined(_WIN32)
        HANDLE hmap = nullptr;
        if (mode == ShmMode::OwnerCreate) {
            const DWORD high = static_cast<DWORD>((static_cast<uint64_t>(total_bytes) >> 32) & 0xFFFFFFFFULL);
            const DWORD low  = static_cast<DWORD>(static_cast<uint64_t>(total_bytes) & 0xFFFFFFFFULL);
            hmap = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                      high, low, os_name.c_str());
            if (hmap && GetLastError() == ERROR_ALREADY_EXISTS) {
                CloseHandle(hmap);
                hmap = nullptr;
            }
        } else {
            const DWORD access = (mode == ShmMode::AttachReadOnly) ? FILE_MAP_READ : FILE_MAP_ALL_ACCESS;
            hmap = OpenFileMappingA(access, FALSE, os_name.c_str());
        }
        if (!hmap) {
            return false;
        }
        const DWORD map_access = (mode == ShmMode::AttachReadOnly) ? FILE_MAP_READ : FILE_MAP_ALL_ACCESS;
        void* view = MapViewOfFile(hmap, map_access, 0, 0, total_bytes);
        if (!view) {
            CloseHandle(hmap);
            return false;
        }
        mapping_handle_ = hmap;
#else
        int fd = -1;
        if (mode == ShmMode::OwnerCreate) {
            fd = shm_open(os_name.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
            if (fd < 0) return false;
            if (ftruncate(fd, static_cast<off_t>(total_bytes)) != 0) {
                ::close(fd);
                shm_unlink(os_name.c_str());
                return false;
            }
        } else {
            const int oflags = (mode == ShmMode::AttachReadOnly) ? O_RDONLY : O_RDWR;
            fd = shm_open(os_name.c_str(), oflags, 0600);
            if (fd < 0) return false;
            struct stat st{};
            if (fstat(fd, &st) != 0 || static_cast<std::size_t>(st.st_size) < total_bytes) {
                ::close(fd);
                return false;
            }
        }
        const int prot = (mode == ShmMode::AttachReadOnly) ? PROT_READ : (PROT_READ | PROT_WRITE);
        void* view = mmap(nullptr, total_bytes, prot, MAP_SHARED, fd, 0);
        ::close(fd);
        if (view == MAP_FAILED) {
            if (mode == ShmMode::OwnerCreate && unlink_on_close) {
                shm_unlink(os_name.c_str());
            }
            return false;
        }
        if (mode == ShmMode::OwnerCreate) {
            (void)mlock(view, total_bytes); // Best-effort; ignore EPERM if unprivileged.
        }
#endif

        base_ = static_cast<std::byte*>(view);
        total_bytes_ = total_bytes;
        payload_bytes_ = payload_bytes;
        mode_ = mode;
        os_name_ = os_name;
        unlink_on_close_ = (mode == ShmMode::OwnerCreate) && unlink_on_close;

        auto* hdr = reinterpret_cast<ShmHeader*>(base_);
        if (mode == ShmMode::OwnerCreate) {
            std::memset(base_, 0, total_bytes);
            hdr->magic = kShmMagic;
            hdr->version = kShmVersion;
            hdr->header_bytes = static_cast<uint32_t>(sizeof(ShmHeader));
            hdr->payload_bytes = static_cast<uint64_t>(payload_bytes);
            hdr->layout_hash = layout_hash;
            hdr->owner_pid = detail::current_pid();
            hdr->heartbeat_ns.store(0, std::memory_order_relaxed);
            hdr->reserved = 0;
            // Note: caller invokes mark_ready() after placement-initializing payload.
            hdr->ready_flag.store(0, std::memory_order_release);
        } else {
            const bool valid =
                (hdr->ready_flag.load(std::memory_order_acquire) == 1u) &&
                (hdr->magic == kShmMagic) &&
                (hdr->version == kShmVersion) &&
                (hdr->header_bytes == sizeof(ShmHeader)) &&
                (hdr->payload_bytes >= payload_bytes) &&
                (hdr->layout_hash == layout_hash);
            if (!valid) {
                unlink_on_close_ = false;
                close();
                return false;
            }
        }
        return true;
    }

    void mark_ready() noexcept {
        if (base_ && mode_ == ShmMode::OwnerCreate) {
            auto* hdr = reinterpret_cast<ShmHeader*>(base_);
            hdr->ready_flag.store(1u, std::memory_order_release);
        }
    }

    void touch_heartbeat(uint64_t now_ns) noexcept {
        if (base_ && mode_ == ShmMode::OwnerCreate) {
            auto* hdr = reinterpret_cast<ShmHeader*>(base_);
            hdr->heartbeat_ns.store(now_ns, std::memory_order_release);
        }
    }

    [[nodiscard]] bool is_owner_alive(uint64_t now_ns, uint64_t max_stale_ns) const noexcept {
        if (!base_) return false;
        const auto* hdr = reinterpret_cast<const ShmHeader*>(base_);
        const uint64_t hb = hdr->heartbeat_ns.load(std::memory_order_acquire);
        if (hb == 0) return false;
        return (now_ns < hb) || ((now_ns - hb) <= max_stale_ns);
    }

    void close() noexcept {
        if (!base_) return;
#if defined(_WIN32)
        UnmapViewOfFile(base_);
        if (mapping_handle_) {
            CloseHandle(static_cast<HANDLE>(mapping_handle_));
            mapping_handle_ = nullptr;
        }
#else
        if (mode_ == ShmMode::OwnerCreate) {
            (void)munlock(base_, total_bytes_);
        }
        munmap(base_, total_bytes_);
        if (unlink_on_close_ && !os_name_.empty()) {
            shm_unlink(os_name_.c_str());
        }
#endif
        base_ = nullptr;
        total_bytes_ = 0;
        payload_bytes_ = 0;
        unlink_on_close_ = false;
        os_name_.clear();
    }

    [[nodiscard]] bool is_open() const noexcept { return base_ != nullptr; }
    [[nodiscard]] bool is_readonly() const noexcept { return mode_ == ShmMode::AttachReadOnly; }
    [[nodiscard]] ShmMode mode() const noexcept { return mode_; }
    [[nodiscard]] std::size_t payload_size() const noexcept { return payload_bytes_; }
    [[nodiscard]] std::byte* payload_data() noexcept {
        return (base_ && mode_ != ShmMode::AttachReadOnly) ? (base_ + sizeof(ShmHeader)) : nullptr;
    }
    [[nodiscard]] const std::byte* payload_data_const() const noexcept {
        return base_ ? (base_ + sizeof(ShmHeader)) : nullptr;
    }
    [[nodiscard]] const ShmHeader* header() const noexcept {
        return base_ ? reinterpret_cast<const ShmHeader*>(base_) : nullptr;
    }

private:
    void move_from(ShmArena& other) noexcept {
        base_ = other.base_;
        total_bytes_ = other.total_bytes_;
        payload_bytes_ = other.payload_bytes_;
        mode_ = other.mode_;
        unlink_on_close_ = other.unlink_on_close_;
        os_name_ = std::move(other.os_name_);
#if defined(_WIN32)
        mapping_handle_ = other.mapping_handle_;
        other.mapping_handle_ = nullptr;
#endif
        other.base_ = nullptr;
        other.total_bytes_ = 0;
        other.payload_bytes_ = 0;
        other.unlink_on_close_ = false;
    }

    std::byte*  base_{nullptr};
    std::size_t total_bytes_{0};
    std::size_t payload_bytes_{0};
    ShmMode     mode_{ShmMode::AttachReadOnly};
    bool        unlink_on_close_{false};
    std::string os_name_{};
#if defined(_WIN32)
    void*       mapping_handle_{nullptr};
#endif
};

} // namespace octulip::ipc
