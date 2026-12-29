// ============================================================================
// include/net/ws_minimal.hpp — Octulip Minimal Hardened HTTP/WebSocket Helper
//
// Zero-dependency header-only RFC 6455 primitives shared by:
//   - tools/ws_telemetry_bridge/ws_telemetry_bridge.cpp
//   - benchmarks/sector_branch/octulip_mujoco_race_server.cpp
//   - examples/rwkv7_ide_server.cpp
//
// Hardening guarantees:
//   - Process-wide SIGPIPE suppression on POSIX (MSG_NOSIGNAL on Linux)
//   - Strict localhost-only Origin and Host validation across ALL headers
//   - Bare CR / bare LF header-splitting rejection
//   - Non-blocking / hard steady_clock deadline handshake & binary frame send
//   - Clean EAGAIN / WSAEWOULDBLOCK handling at frame boundaries
// ============================================================================
#pragma once

#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace octulip::net {

#if defined(_WIN32)
using SocketFd = SOCKET;
inline constexpr SocketFd kInvalidSocket = INVALID_SOCKET;
inline constexpr int kSendNoSignalFlags = 0;

inline void close_socket(SocketFd fd) noexcept {
    if (fd != kInvalidSocket) {
        ::closesocket(fd);
    }
}

inline bool set_nonblocking(SocketFd fd) noexcept {
    u_long mode = 1;
    return ::ioctlsocket(fd, FIONBIO, &mode) == 0;
}

inline bool last_err_is_interrupted() noexcept {
    return ::WSAGetLastError() == WSAEINTR;
}

inline bool last_err_is_would_block() noexcept {
    return ::WSAGetLastError() == WSAEWOULDBLOCK;
}

inline void ignore_sigpipe_once() noexcept {}
#else
using SocketFd = int;
inline constexpr SocketFd kInvalidSocket = -1;
#if defined(MSG_NOSIGNAL)
inline constexpr int kSendNoSignalFlags = MSG_NOSIGNAL;
#else
inline constexpr int kSendNoSignalFlags = 0;
#endif

inline void close_socket(SocketFd fd) noexcept {
    if (fd != kInvalidSocket) {
        ::close(fd);
    }
}

inline bool set_nonblocking(SocketFd fd) noexcept {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

inline bool last_err_is_interrupted() noexcept {
    return errno == EINTR;
}

inline bool last_err_is_would_block() noexcept {
    return errno == EAGAIN || errno == EWOULDBLOCK;
}

inline void ignore_sigpipe_once() noexcept {
    static std::once_flag flag;
    std::call_once(flag, []() {
        std::signal(SIGPIPE, SIG_IGN);
    });
}
#endif

// ---------------------------------------------------------------------------
// ASCII / Header Parsing & Validation Helpers
// ---------------------------------------------------------------------------
inline bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

inline std::string_view trim_ows(std::string_view v) noexcept {
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.remove_prefix(1);
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.remove_suffix(1);
    return v;
}

inline bool has_bare_cr_or_lf(std::string_view s) noexcept {
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '\r') {
            if (i + 1 >= s.size() || s[i + 1] != '\n') return true;
        } else if (c == '\n') {
            if (i == 0 || s[i - 1] != '\r') return true;
        }
    }
    return false;
}

inline bool parse_valid_port(std::string_view text, uint16_t& port_out) noexcept {
    if (text.empty() || text.size() > 5) return false;
    if (text.front() == '0') return false;
    uint32_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10u + static_cast<uint32_t>(c - '0');
        if (value > 65535u) return false;
    }
    if (value == 0u) return false;
    port_out = static_cast<uint16_t>(value);
    return true;
}

// Validates a host[:port] authority (no scheme, no path/userinfo/query/fragment/CTLs).
inline bool is_allowed_host_value(std::string_view authority) noexcept {
    if (authority.empty()) return false;
    for (const char ch : authority) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (ch == '/' || ch == '@' || ch == '?' || ch == '#' ||
            ch == '\r' || ch == '\n' || ch == '\\' ||
            c <= 0x20u || c == 0x7fu) {
            return false;
        }
    }

    std::string_view host = authority;
    std::string_view port_str;
    if (authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos) return false;
        host = authority.substr(0, close + 1);
        const std::string_view suffix = authority.substr(close + 1);
        if (!suffix.empty()) {
            if (suffix.size() < 2 || suffix.front() != ':') return false;
            port_str = suffix.substr(1);
        }
    } else if (const std::size_t colon = authority.find(':'); colon != std::string_view::npos) {
        if (authority.find(':', colon + 1) != std::string_view::npos) return false;
        host = authority.substr(0, colon);
        port_str = authority.substr(colon + 1);
        if (port_str.empty()) return false;
    }

    if (!port_str.empty()) {
        uint16_t port = 0;
        if (!parse_valid_port(port_str, port)) return false;
    }

    return host == "127.0.0.1" || host == "localhost" || host == "[::1]";
}

// Validates an Origin header value strictly:
//   - Requires http:// or https://
//   - Rejects any '/', '@', '?', '#', '\r', '\n', '\\', CTLs, or whitespace in the authority
//   - Validates numeric port digits (1..65535) if present
//   - Allows ONLY host 127.0.0.1, localhost, or [::1]
inline bool is_allowed_origin_value(std::string_view origin) noexcept {
    if (origin.empty()) return false;
    for (const char ch : origin) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (ch == '\r' || ch == '\n' || c <= 0x20u || c == 0x7fu) {
            return false;
        }
    }
    std::string_view rest;
    if (origin.rfind("http://", 0) == 0) {
        rest = origin.substr(7);
    } else if (origin.rfind("https://", 0) == 0) {
        rest = origin.substr(8);
    } else {
        return false;
    }
    return is_allowed_host_value(rest);
}

// Inspects ALL Origin headers in req (rejects bare CR/LF and duplicate Origin headers).
inline bool ws_origin_allowed(std::string_view req) noexcept {
    if (has_bare_cr_or_lf(req)) return false;
    bool seen_origin = false;
    std::size_t pos = 0;
    while (pos < req.size()) {
        std::size_t eol = req.find("\r\n", pos);
        if (eol == std::string_view::npos) eol = req.size();
        const std::string_view line = req.substr(pos, eol - pos);
        if (line.empty()) break; // end of header block
        const std::size_t colon = line.find(':');
        if (colon != std::string_view::npos && ascii_iequals(line.substr(0, colon), "origin")) {
            if (seen_origin) return false; // reject duplicate Origin headers
            seen_origin = true;
            const std::string_view val = trim_ows(line.substr(colon + 1));
            if (!is_allowed_origin_value(val)) return false;
        }
        if (eol == req.size()) break;
        pos = eol + 2;
    }
    return true; // No Origin header: non-browser local client
}

// Inspects ALL Host headers in req (rejects bare CR/LF and duplicate Host headers).
inline bool ws_host_allowed(std::string_view req) noexcept {
    if (has_bare_cr_or_lf(req)) return false;
    bool seen_host = false;
    std::size_t pos = 0;
    while (pos < req.size()) {
        std::size_t eol = req.find("\r\n", pos);
        if (eol == std::string_view::npos) eol = req.size();
        const std::string_view line = req.substr(pos, eol - pos);
        if (line.empty()) break;
        const std::size_t colon = line.find(':');
        if (colon != std::string_view::npos && ascii_iequals(line.substr(0, colon), "host")) {
            if (seen_host) return false; // reject duplicate Host headers
            seen_host = true;
            const std::string_view val = trim_ows(line.substr(colon + 1));
            if (!is_allowed_host_value(val)) return false;
        }
        if (eol == req.size()) break;
        pos = eol + 2;
    }
    return true;
}

inline bool is_base64_data_char(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '+' || c == '/';
}

// Validates Origin, Host, bare CR/LF, and extracts case-insensitive Sec-WebSocket-Key.
// RFC 6455: 16 random bytes base64-encoded = 24 chars ending with "==".
inline bool ws_extract_handshake_key(std::string_view req, std::string& key_out) {
    if (has_bare_cr_or_lf(req)) return false;
    if (!ws_origin_allowed(req)) return false;
    if (!ws_host_allowed(req)) return false;

    bool found_key = false;
    std::string_view found_val;
    std::size_t pos = 0;
    while (pos < req.size()) {
        const std::size_t eol = req.find("\r\n", pos);
        if (eol == std::string_view::npos) break; // header line must end with CRLF
        const std::string_view line = req.substr(pos, eol - pos);
        if (line.empty()) break;
        const std::size_t colon = line.find(':');
        if (colon != std::string_view::npos &&
            ascii_iequals(line.substr(0, colon), "sec-websocket-key")) {
            if (found_key) return false; // reject duplicate Sec-WebSocket-Key
            found_key = true;
            found_val = trim_ows(line.substr(colon + 1));
        }
        pos = eol + 2;
    }
    if (!found_key) return false;
    if (found_val.size() != 24 || found_val[22] != '=' || found_val[23] != '=') {
        return false;
    }
    for (std::size_t i = 0; i < 22; ++i) {
        if (!is_base64_data_char(found_val[i])) return false;
    }
    key_out.assign(found_val);
    return true;
}

// ---------------------------------------------------------------------------
// Minimal RFC 6455 SHA-1 + Base64
// ---------------------------------------------------------------------------
inline std::array<uint8_t, 20> sha1_bytes(std::string_view msg) {
    uint32_t h0 = 0x67452301u;
    uint32_t h1 = 0xEFCDAB89u;
    uint32_t h2 = 0x98BADCFEu;
    uint32_t h3 = 0x10325476u;
    uint32_t h4 = 0xC3D2E1F0u;

    std::vector<uint8_t> d(msg.begin(), msg.end());
    const uint64_t bit_len = static_cast<uint64_t>(d.size()) * 8ULL;
    d.push_back(0x80u);
    while ((d.size() % 64u) != 56u) {
        d.push_back(0x00u);
    }
    for (int i = 7; i >= 0; --i) {
        d.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu));
    }

    auto rol = [](uint32_t v, unsigned n) noexcept -> uint32_t {
        return (v << n) | (v >> (32u - n));
    };

    for (std::size_t off = 0; off < d.size(); off += 64u) {
        uint32_t w[80]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<uint32_t>(d[off + i * 4]) << 24) |
                   (static_cast<uint32_t>(d[off + i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(d[off + i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(d[off + i * 4 + 3]);
        }
        for (int i = 16; i < 80; ++i) {
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }

        uint32_t a = h0, b = h1, c = h2, dd = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            uint32_t f = 0, k = 0;
            if (i < 20) {
                f = (b & c) | ((~b) & dd);
                k = 0x5A827999u;
            } else if (i < 40) {
                f = b ^ c ^ dd;
                k = 0x6ED9EBA1u;
            } else if (i < 60) {
                f = (b & c) | (b & dd) | (c & dd);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ dd;
                k = 0xCA62C1D6u;
            }
            const uint32_t tmp = rol(a, 5) + f + e + k + w[i];
            e = dd;
            dd = c;
            c = rol(b, 30);
            b = a;
            a = tmp;
        }
        h0 += a;
        h1 += b;
        h2 += c;
        h3 += dd;
        h4 += e;
    }

    std::array<uint8_t, 20> out{};
    const uint32_t hs[5] = {h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; ++i) {
        out[i * 4 + 0] = static_cast<uint8_t>((hs[i] >> 24) & 0xFFu);
        out[i * 4 + 1] = static_cast<uint8_t>((hs[i] >> 16) & 0xFFu);
        out[i * 4 + 2] = static_cast<uint8_t>((hs[i] >> 8) & 0xFFu);
        out[i * 4 + 3] = static_cast<uint8_t>(hs[i] & 0xFFu);
    }
    return out;
}

inline std::string base64_encode(const uint8_t* data, std::size_t len) {
    static constexpr char kTab[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        const uint32_t a = data[i];
        const uint32_t b = (i + 1 < len) ? data[i + 1] : 0u;
        const uint32_t c = (i + 2 < len) ? data[i + 2] : 0u;
        const uint32_t n = (a << 16) | (b << 8) | c;
        out.push_back(kTab[(n >> 18) & 0x3Fu]);
        out.push_back(kTab[(n >> 12) & 0x3Fu]);
        out.push_back((i + 1 < len) ? kTab[(n >> 6) & 0x3Fu] : '=');
        out.push_back((i + 2 < len) ? kTab[n & 0x3Fu] : '=');
    }
    return out;
}

// ---------------------------------------------------------------------------
// Deadline-Bounded Non-Blocking Send & RFC 6455 Handshake
// ---------------------------------------------------------------------------
enum class WsSendResult {
    Sent,
    WouldBlockAtBoundary,
    Failed
};

inline bool send_all_deadline(SocketFd fd, const void* data, std::size_t len,
                              std::chrono::steady_clock::time_point deadline) noexcept {
    const auto* p = static_cast<const char*>(data);
    std::size_t sent = 0;
    while (sent < len) {
        const std::size_t rem = len - sent;
        const int chunk = static_cast<int>(rem > 65536u ? 65536u : rem);
        const auto n = ::send(fd, p + sent, chunk, kSendNoSignalFlags);
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
            continue;
        }
        if (n == 0) return false;
        if (last_err_is_interrupted()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            continue;
        }
        if (last_err_is_would_block()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        return false;
    }
    return true;
}

inline bool send_all_deadline(SocketFd fd, const void* data, std::size_t len,
                              std::chrono::milliseconds timeout = std::chrono::milliseconds(500)) noexcept {
    return send_all_deadline(fd, data, len, std::chrono::steady_clock::now() + timeout);
}

inline bool complete_ws_handshake(SocketFd client,
                                  std::chrono::milliseconds timeout = std::chrono::milliseconds(500)) {
    ignore_sigpipe_once();
    if (!set_nonblocking(client)) return false;

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    char buf[2048]{};
    std::size_t used = 0;
    std::size_t hdr_end = std::string_view::npos;

    while (used < sizeof(buf) - 1) {
        const auto n = ::recv(client, buf + used,
                              static_cast<int>(sizeof(buf) - 1 - used), 0);
        if (n > 0) {
            used += static_cast<std::size_t>(n);
            hdr_end = std::string_view(buf, used).find("\r\n\r\n");
            if (hdr_end != std::string_view::npos) break;
            continue;
        }
        if (n == 0) return false;
        if (last_err_is_interrupted()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            continue;
        }
        if (last_err_is_would_block()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        return false;
    }
    if (hdr_end == std::string_view::npos) return false;

    std::string key;
    if (!ws_extract_handshake_key(std::string_view(buf, hdr_end + 4), key)) {
        return false;
    }
    key += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

    const auto hash = sha1_bytes(key);
    const std::string accept = base64_encode(hash.data(), hash.size());

    const std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";

    return send_all_deadline(client, resp.data(), resp.size(), deadline);
}

inline WsSendResult send_ws_binary_ex(
    SocketFd fd, const void* payload, std::size_t len,
    std::chrono::milliseconds timeout = std::chrono::milliseconds(50)) noexcept {
    uint8_t hdr[10]{};
    std::size_t hlen = 0;
    hdr[0] = 0x82u; // FIN=1, Opcode=2 (binary)
    if (len < 126u) {
        hdr[1] = static_cast<uint8_t>(len);
        hlen = 2;
    } else if (len <= 65535u) {
        hdr[1] = 126u;
        hdr[2] = static_cast<uint8_t>((len >> 8) & 0xFFu);
        hdr[3] = static_cast<uint8_t>(len & 0xFFu);
        hlen = 4;
    } else {
        hdr[1] = 127u;
        const uint64_t len64 = static_cast<uint64_t>(len);
        for (int i = 0; i < 8; ++i) {
            hdr[2 + i] = static_cast<uint8_t>((len64 >> ((7 - i) * 8)) & 0xFFu);
        }
        hlen = 10;
    }

    const auto deadline = std::chrono::steady_clock::now() + timeout;

    auto send_buf = [&](const uint8_t* ptr, std::size_t total,
                        bool& any_sent) noexcept -> WsSendResult {
        std::size_t sent = 0;
        while (sent < total) {
            const std::size_t rem = total - sent;
            const int chunk = static_cast<int>(rem > 65536u ? 65536u : rem);
            const auto n = ::send(fd, reinterpret_cast<const char*>(ptr + sent),
                                  chunk, kSendNoSignalFlags);
            if (n > 0) {
                any_sent = true;
                sent += static_cast<std::size_t>(n);
                continue;
            }
            if (n == 0) return WsSendResult::Failed;
            if (last_err_is_interrupted()) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    return any_sent ? WsSendResult::Failed : WsSendResult::WouldBlockAtBoundary;
                }
                continue;
            }
            if (last_err_is_would_block()) {
                // At frame boundary (0 bytes written), skip this frame cleanly instead of disconnecting.
                if (!any_sent) return WsSendResult::WouldBlockAtBoundary;
                if (std::chrono::steady_clock::now() >= deadline) return WsSendResult::Failed;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            return WsSendResult::Failed;
        }
        return WsSendResult::Sent;
    };

    bool any_sent = false;
    if (hlen + len <= 2048u) {
        std::array<uint8_t, 2048> pkt{};
        std::memcpy(pkt.data(), hdr, hlen);
        if (len > 0) std::memcpy(pkt.data() + hlen, payload, len);
        return send_buf(pkt.data(), hlen + len, any_sent);
    }

    const WsSendResult hres = send_buf(hdr, hlen, any_sent);
    if (hres != WsSendResult::Sent) return hres;
    if (len == 0) return WsSendResult::Sent;
    return send_buf(static_cast<const uint8_t*>(payload), len, any_sent);
}

// Returns false only on real disconnect/error or mid-frame deadline expiry.
// Returns true on clean frame send OR clean EAGAIN/WSAEWOULDBLOCK at frame boundary.
inline bool send_ws_binary(
    SocketFd fd, const void* payload, std::size_t len,
    std::chrono::milliseconds timeout = std::chrono::milliseconds(50)) noexcept {
    return send_ws_binary_ex(fd, payload, len, timeout) != WsSendResult::Failed;
}

} // namespace octulip::net
