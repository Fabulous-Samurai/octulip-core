#include <gtest/gtest.h>

#include "include/net/ws_minimal.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;
using octulip::net::SocketFd;
using octulip::net::WsSendResult;
using octulip::net::kInvalidSocket;

struct SocketEnv {
    SocketEnv() {
#if defined(_WIN32)
        WSADATA wsa{};
        EXPECT_EQ(::WSAStartup(MAKEWORD(2, 2), &wsa), 0);
#endif
    }
    ~SocketEnv() {
#if defined(_WIN32)
        ::WSACleanup();
#endif
    }
};

struct UniqueSocket {
    SocketFd fd{kInvalidSocket};
    UniqueSocket() noexcept = default;
    explicit UniqueSocket(SocketFd f) noexcept : fd{f} {}
    ~UniqueSocket() noexcept { reset(); }
    UniqueSocket(const UniqueSocket&) = delete;
    UniqueSocket& operator=(const UniqueSocket&) = delete;
    UniqueSocket(UniqueSocket&& o) noexcept : fd{o.fd} { o.fd = kInvalidSocket; }
    UniqueSocket& operator=(UniqueSocket&& o) noexcept {
        if (this != &o) {
            reset();
            fd = o.fd;
            o.fd = kInvalidSocket;
        }
        return *this;
    }
    void reset(SocketFd next = kInvalidSocket) noexcept {
        if (fd != kInvalidSocket) {
            octulip::net::close_socket(fd);
        }
        fd = next;
    }
    [[nodiscard]] bool valid() const noexcept { return fd != kInvalidSocket; }
};

struct LoopbackPair {
    UniqueSocket server;
    UniqueSocket client;
    LoopbackPair() noexcept = default;
    LoopbackPair(const LoopbackPair&) = delete;
    LoopbackPair& operator=(const LoopbackPair&) = delete;
    LoopbackPair(LoopbackPair&&) noexcept = default;
    LoopbackPair& operator=(LoopbackPair&&) noexcept = default;
};

LoopbackPair make_loopback_pair() {
    LoopbackPair pair{};
    UniqueSocket listener{::socket(AF_INET, SOCK_STREAM, 0)};
    if (!listener.valid()) {
        return pair;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(listener.fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        return pair;
    }
    if (::listen(listener.fd, 1) != 0) {
        return pair;
    }
#if defined(_WIN32)
    int alen{static_cast<int>(sizeof(addr))};
#else
    socklen_t alen{sizeof(addr)};
#endif
    if (::getsockname(listener.fd, reinterpret_cast<sockaddr*>(&addr), &alen) != 0) {
        return pair;
    }
    UniqueSocket cli{::socket(AF_INET, SOCK_STREAM, 0)};
    if (!cli.valid()) {
        return pair;
    }
    if (::connect(cli.fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        return pair;
    }
    UniqueSocket srv{::accept(listener.fd, nullptr, nullptr)};
    if (!srv.valid()) {
        return pair;
    }
    pair.server = std::move(srv);
    pair.client = std::move(cli);
    return pair;
}

std::string recv_exact_or_timeout(SocketFd fd, std::size_t expected, std::chrono::milliseconds timeout) {
    std::string out;
    out.reserve(expected);
    const auto deadline{std::chrono::steady_clock::now() + timeout};
    std::array<char, 4096> buf{};
    while (out.size() < expected && std::chrono::steady_clock::now() < deadline) {
        const auto want{std::min(buf.size(), expected - out.size())};
        const auto n{::recv(fd, buf.data(), static_cast<int>(want), 0)};
        if (n > 0) {
            out.append(buf.data(), static_cast<std::size_t>(n));
            continue;
        }
        if (n == 0) {
            break;
        }
        if (octulip::net::last_err_is_interrupted() || octulip::net::last_err_is_would_block()) {
            std::this_thread::sleep_for(1ms);
            continue;
        }
        break;
    }
    return out;
}

void set_recv_timeout(SocketFd fd, int millis) noexcept {
#if defined(_WIN32)
    DWORD tv{static_cast<DWORD>(millis)};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    timeval tv{};
    tv.tv_sec = millis / 1000;
    tv.tv_usec = (millis % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
}

} // namespace

TEST(WsMinimalHardening, AsciiAndTrimHelpers) {
    EXPECT_TRUE(octulip::net::ascii_iequals("Origin", "oRiGiN"));
    EXPECT_FALSE(octulip::net::ascii_iequals("Origin", "Origins"));
    EXPECT_FALSE(octulip::net::ascii_iequals("Origin", "Or1gin"));

    EXPECT_EQ(octulip::net::trim_ows(" \t  localhost \t "), "localhost");
    EXPECT_EQ(octulip::net::trim_ows("   \t\t "), "");
    EXPECT_EQ(octulip::net::trim_ows("abc"), "abc");
}

TEST(WsMinimalHardening, BareCrLfAndPortValidation) {
    EXPECT_FALSE(octulip::net::has_bare_cr_or_lf(""));
    EXPECT_FALSE(octulip::net::has_bare_cr_or_lf("A: B\r\nC: D\r\n\r\n"));
    EXPECT_TRUE(octulip::net::has_bare_cr_or_lf("\r"));
    EXPECT_TRUE(octulip::net::has_bare_cr_or_lf("A\rB"));
    EXPECT_TRUE(octulip::net::has_bare_cr_or_lf("\n"));
    EXPECT_TRUE(octulip::net::has_bare_cr_or_lf("A\nB"));
    EXPECT_TRUE(octulip::net::has_bare_cr_or_lf("A\r\nB\r"));

    uint16_t port{0};
    EXPECT_FALSE(octulip::net::parse_valid_port("", port));
    EXPECT_FALSE(octulip::net::parse_valid_port("123456", port));
    EXPECT_FALSE(octulip::net::parse_valid_port("0", port));
    EXPECT_FALSE(octulip::net::parse_valid_port("080", port));
    EXPECT_FALSE(octulip::net::parse_valid_port("80a", port));
    EXPECT_FALSE(octulip::net::parse_valid_port("65536", port));
    EXPECT_FALSE(octulip::net::parse_valid_port("99999", port));
    EXPECT_TRUE(octulip::net::parse_valid_port("1", port));
    EXPECT_EQ(port, 1u);
    EXPECT_TRUE(octulip::net::parse_valid_port("8080", port));
    EXPECT_EQ(port, 8080u);
    EXPECT_TRUE(octulip::net::parse_valid_port("65535", port));
    EXPECT_EQ(port, 65535u);
}

TEST(WsMinimalHardening, HostOriginAndHandshakeKeyValidation) {
    EXPECT_TRUE(octulip::net::is_allowed_host_value("127.0.0.1"));
    EXPECT_TRUE(octulip::net::is_allowed_host_value("127.0.0.1:9001"));
    EXPECT_TRUE(octulip::net::is_allowed_host_value("localhost"));
    EXPECT_TRUE(octulip::net::is_allowed_host_value("localhost:443"));
    EXPECT_TRUE(octulip::net::is_allowed_host_value("[::1]"));
    EXPECT_TRUE(octulip::net::is_allowed_host_value("[::1]:8080"));

    EXPECT_FALSE(octulip::net::is_allowed_host_value(""));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("evil.com"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("localhost/path"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("user@localhost"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("localhost?q=1"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("localhost#frag"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("localhost\\x"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("localhost\r"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("localhost\x01"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("localhost\x7f"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("localhost "));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("[::1"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("[::1]extra"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("[::1]:"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("[::1]:0"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("127.0.0.1:1:2"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("127.0.0.1:"));
    EXPECT_FALSE(octulip::net::is_allowed_host_value("127.0.0.1:70000"));

    EXPECT_TRUE(octulip::net::is_allowed_origin_value("http://localhost:8080"));
    EXPECT_TRUE(octulip::net::is_allowed_origin_value("https://127.0.0.1:8443"));
    EXPECT_TRUE(octulip::net::is_allowed_origin_value("https://[::1]:443"));
    EXPECT_FALSE(octulip::net::is_allowed_origin_value(""));
    EXPECT_FALSE(octulip::net::is_allowed_origin_value("ftp://localhost"));
    EXPECT_FALSE(octulip::net::is_allowed_origin_value("http://localhost\x02"));
    EXPECT_FALSE(octulip::net::is_allowed_origin_value("http://localhost\x7f"));
    EXPECT_FALSE(octulip::net::is_allowed_origin_value("http://localhost\r"));
    EXPECT_FALSE(octulip::net::is_allowed_origin_value("http://localhost\n"));
    EXPECT_FALSE(octulip::net::is_allowed_origin_value("http://attacker.invalid"));

    EXPECT_TRUE(octulip::net::ws_origin_allowed("GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"));
    EXPECT_TRUE(octulip::net::ws_origin_allowed("GET / HTTP/1.1\r\nOrigin: http://localhost:8080"));
    EXPECT_FALSE(octulip::net::ws_origin_allowed("Origin: http://localhost\nX: 1\r\n\r\n"));
    EXPECT_FALSE(octulip::net::ws_origin_allowed(
        "GET / HTTP/1.1\r\nOrigin: http://localhost\r\nOrigin: http://localhost\r\n\r\n"));
    EXPECT_FALSE(octulip::net::ws_origin_allowed(
        "GET / HTTP/1.1\r\nOrigin: http://evil.example\r\n\r\n"));

    EXPECT_TRUE(octulip::net::ws_host_allowed("GET / HTTP/1.1\r\nHost: [::1]:9001"));
    EXPECT_FALSE(octulip::net::ws_host_allowed("Host: localhost\rX: 1\r\n\r\n"));
    EXPECT_FALSE(octulip::net::ws_host_allowed(
        "GET / HTTP/1.1\r\nHost: localhost\r\nHost: 127.0.0.1\r\n\r\n"));
    EXPECT_FALSE(octulip::net::ws_host_allowed(
        "GET / HTTP/1.1\r\nHost: evil.example\r\n\r\n"));

    std::string key;
    const std::string valid_req{
        "GET / HTTP/1.1\r\n"
        "Host: 127.0.0.1:9001\r\n"
        "Origin: http://localhost:8080\r\n"
        "Sec-WebSocket-Key: \t dGhlIHNhbXBsZSBub25jZQ==  \r\n\r\n"};
    EXPECT_TRUE(octulip::net::ws_extract_handshake_key(valid_req, key));
    EXPECT_EQ(key, "dGhlIHNhbXBsZSBub25jZQ==");

    EXPECT_FALSE(octulip::net::ws_extract_handshake_key("Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==", key));
    EXPECT_FALSE(octulip::net::ws_extract_handshake_key("Host: localhost\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n", key));
    EXPECT_FALSE(octulip::net::ws_extract_handshake_key("Origin: https://bad.test\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n", key));
    EXPECT_FALSE(octulip::net::ws_extract_handshake_key("Host: bad.test\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n", key));
    EXPECT_FALSE(octulip::net::ws_extract_handshake_key("Host: localhost\r\n\r\n", key));
    EXPECT_FALSE(octulip::net::ws_extract_handshake_key(
        "Host: localhost\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n", key));
    EXPECT_FALSE(octulip::net::ws_extract_handshake_key("Host: localhost\r\nSec-WebSocket-Key: short==\r\n\r\n", key));
    EXPECT_FALSE(octulip::net::ws_extract_handshake_key("Host: localhost\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ=X\r\n\r\n", key));
    EXPECT_FALSE(octulip::net::ws_extract_handshake_key("Host: localhost\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25j$Q==\r\n\r\n", key));
}

TEST(WsMinimalHardening, Sha1AndBase64Rfc6455Vectors) {
    // RFC 6455 Section 1.3 official handshake accept digest
    const auto digest{octulip::net::sha1_bytes("dGhlIHNhbXBsZSBub25jZQ==258EAFA5-E914-47DA-95CA-C5AB0DC85B11")};
    const auto accept{octulip::net::base64_encode(digest.data(), digest.size())};
    EXPECT_EQ(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    // SHA-1 padding boundary lengths (0, 1, 55, 56, 64, 128)
    for (const std::size_t n : {std::size_t{0}, std::size_t{1}, std::size_t{55},
                                std::size_t{56}, std::size_t{64}, std::size_t{128}}) {
        std::string payload(n, 'a');
        const auto h{octulip::net::sha1_bytes(payload)};
        const auto b64{octulip::net::base64_encode(h.data(), h.size())};
        EXPECT_EQ(b64.size(), 28u);
    }

    // Base64 remainder paths: len % 3 == 0, 1, 2
    const uint8_t sample[3]{'f', 'o', 'o'};
    EXPECT_EQ(octulip::net::base64_encode(sample, 0), "");
    EXPECT_EQ(octulip::net::base64_encode(sample, 1), "Zg==");
    EXPECT_EQ(octulip::net::base64_encode(sample, 2), "Zm8=");
    EXPECT_EQ(octulip::net::base64_encode(sample, 3), "Zm9v");
}

TEST(WsMinimalHardening, HandshakeAndBinaryFramingLoopback) {
    SocketEnv env;

    // Invalid socket descriptor must fail cleanly.
    EXPECT_FALSE(octulip::net::complete_ws_handshake(kInvalidSocket, 20ms));
    EXPECT_EQ(octulip::net::send_ws_binary_ex(kInvalidSocket, "hi", 2, 20ms), WsSendResult::Failed);

    // 1. Valid handshake with delayed chunk (triggers EAGAIN/WSAEWOULDBLOCK retry loop)
    {
        auto pair{make_loopback_pair()};
        ASSERT_TRUE(pair.server.valid());
        ASSERT_TRUE(pair.client.valid());
        set_recv_timeout(pair.client.fd, 1000);

        std::thread client_t([&]() {
            const std::string part1{"GET / HTTP/1.1\r\nHost: 127.0.0.1:9001\r\n"};
            const std::string part2{"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n"};
            (void)::send(pair.client.fd, part1.data(), static_cast<int>(part1.size()), 0);
            std::this_thread::sleep_for(15ms);
            (void)::send(pair.client.fd, part2.data(), static_cast<int>(part2.size()), 0);
        });
        ASSERT_TRUE(octulip::net::complete_ws_handshake(pair.server.fd, 1000ms));
        client_t.join();

        const auto resp{recv_exact_or_timeout(pair.client.fd, 129, 1000ms)};
        EXPECT_NE(resp.find("101 Switching Protocols"), std::string::npos);
        EXPECT_NE(resp.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo="), std::string::npos);

        // 0-byte frame
        EXPECT_EQ(octulip::net::send_ws_binary_ex(pair.server.fd, nullptr, 0, 500ms), WsSendResult::Sent);
        const auto f0{recv_exact_or_timeout(pair.client.fd, 2, 500ms)};
        ASSERT_EQ(f0.size(), 2u);
        EXPECT_EQ(static_cast<uint8_t>(f0[0]), 0x82u);
        EXPECT_EQ(static_cast<uint8_t>(f0[1]), 0u);

        // 56-byte frame (<126)
        std::vector<uint8_t> p56(56, 0xABu);
        EXPECT_TRUE(octulip::net::send_ws_binary(pair.server.fd, p56.data(), p56.size(), 500ms));
        const auto f56{recv_exact_or_timeout(pair.client.fd, 2 + 56, 500ms)};
        ASSERT_EQ(f56.size(), 58u);
        EXPECT_EQ(static_cast<uint8_t>(f56[1]), 56u);

        // 4096-byte frame (126..65535 -> 2B ext len, >2048B split header+body path)
        std::vector<uint8_t> p4k(4096);
        for (std::size_t i{0}; i < p4k.size(); ++i) p4k[i] = static_cast<uint8_t>(i & 0xFFu);
        EXPECT_EQ(octulip::net::send_ws_binary_ex(pair.server.fd, p4k.data(), p4k.size(), 1000ms), WsSendResult::Sent);
        const auto f4k{recv_exact_or_timeout(pair.client.fd, 4 + 4096, 1000ms)};
        ASSERT_EQ(f4k.size(), 4100u);
        EXPECT_EQ(static_cast<uint8_t>(f4k[1]), 126u);
        EXPECT_EQ(std::memcmp(f4k.data() + 4, p4k.data(), p4k.size()), 0);

        // 70000-byte frame (>65535 -> 8B ext len, >65536 send chunking path)
        std::vector<uint8_t> p70k(70000);
        for (std::size_t i{0}; i < p70k.size(); ++i) p70k[i] = static_cast<uint8_t>((i * 7u) & 0xFFu);
        std::string recvd;
        std::thread reader_t([&]() {
            recvd = recv_exact_or_timeout(pair.client.fd, 10 + p70k.size(), 3000ms);
        });
        EXPECT_EQ(octulip::net::send_ws_binary_ex(pair.server.fd, p70k.data(), p70k.size(), 3000ms), WsSendResult::Sent);
        reader_t.join();
        ASSERT_EQ(recvd.size(), 10 + p70k.size());
        EXPECT_EQ(static_cast<uint8_t>(recvd[1]), 127u);
        EXPECT_EQ(std::memcmp(recvd.data() + 10, p70k.data(), p70k.size()), 0);
    }

    // 2. Peer closes before completing headers
    octulip::net::close_socket(octulip::net::kInvalidSocket);
    {
        auto pair{make_loopback_pair()};
        ASSERT_TRUE(pair.server.valid());
        pair.client.reset();
        EXPECT_FALSE(octulip::net::complete_ws_handshake(pair.server.fd, 100ms));
    }

    // 3. Handshake timeout (no bytes sent)
    {
        auto pair{make_loopback_pair()};
        ASSERT_TRUE(pair.server.valid());
        EXPECT_FALSE(octulip::net::complete_ws_handshake(pair.server.fd, 20ms));
    }

    // 4. Oversized header without CRLFCRLF
    {
        auto pair{make_loopback_pair()};
        ASSERT_TRUE(pair.server.valid());
        std::string big(2100, 'X');
        (void)::send(pair.client.fd, big.data(), static_cast<int>(big.size()), 0);
        EXPECT_FALSE(octulip::net::complete_ws_handshake(pair.server.fd, 200ms));
    }

    // 5. Invalid origin handshake rejected
    {
        auto pair{make_loopback_pair()};
        ASSERT_TRUE(pair.server.valid());
        const std::string bad{
            "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nOrigin: https://evil.test\r\n"
            "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n"};
        (void)::send(pair.client.fd, bad.data(), static_cast<int>(bad.size()), 0);
        EXPECT_FALSE(octulip::net::complete_ws_handshake(pair.server.fd, 200ms));
    }

    // 6. Send on closed peer fails cleanly without crashing (SIGPIPE safe)
    {
        auto pair{make_loopback_pair()};
        ASSERT_TRUE(pair.server.valid());
        ASSERT_TRUE(octulip::net::set_nonblocking(pair.server.fd));
        pair.client.reset();
        std::this_thread::sleep_for(10ms);
        std::vector<uint8_t> buf(4096, 0x55u);
        bool saw_fail{false};
        for (int i{0}; i < 32 && !saw_fail; ++i) {
            if (!octulip::net::send_all_deadline(pair.server.fd, buf.data(), buf.size(), 20ms)) {
                saw_fail = true;
            }
        }
        EXPECT_TRUE(saw_fail);
        const auto res{octulip::net::send_ws_binary_ex(pair.server.fd, buf.data(), 32, 20ms)};
        EXPECT_NE(res, WsSendResult::Sent);
    }

    // 7. Backpressure saturation -> WouldBlockAtBoundary or deadline expiry
    {
        auto pair{make_loopback_pair()};
        ASSERT_TRUE(pair.server.valid());
        ASSERT_TRUE(octulip::net::set_nonblocking(pair.server.fd));
        const int tiny_buf{4096};
        ::setsockopt(pair.server.fd, SOL_SOCKET, SO_SNDBUF,
                     reinterpret_cast<const char*>(&tiny_buf), sizeof(tiny_buf));
        std::vector<uint8_t> chunk(16384, 0xCCu);
        bool saw_would_block{false};
        bool send_all_timed_out{false};
        for (int i{0}; i < 512; ++i) {
            const auto r{octulip::net::send_ws_binary_ex(pair.server.fd, chunk.data(), chunk.size(), 5ms)};
            if (r == WsSendResult::WouldBlockAtBoundary) {
                saw_would_block = true;
                break;
            }
            if (r == WsSendResult::Failed) {
                break;
            }
        }
        for (int i{0}; i < 16 && !send_all_timed_out; ++i) {
            if (!octulip::net::send_all_deadline(pair.server.fd, chunk.data(), chunk.size(), 5ms)) {
                send_all_timed_out = true;
            }
        }
        EXPECT_TRUE(saw_would_block || send_all_timed_out);
    }
}
