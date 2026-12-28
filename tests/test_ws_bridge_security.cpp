// Regression tests for WebSocket bridge handshake hardening:
// localhost-only Origin check and RFC 6455 Sec-WebSocket-Key validation.

#include <gtest/gtest.h>

#include <string>
#include <string_view>

#define OCTULIP_WS_TELEMETRY_BRIDGE_TEST 1
#include "../tools/ws_telemetry_bridge/ws_telemetry_bridge.cpp"

namespace {

constexpr const char* kValidKey = "dGhlIHNhbXBsZSBub25jZQ==";

std::string ws_request(const std::string& headers) {
    return "GET / HTTP/1.1\r\n"
           "Host: 127.0.0.1:9001\r\n"
           "Upgrade: websocket\r\n"
           "Connection: Upgrade\r\n" +
           headers + "\r\n";
}

} // namespace

TEST(LocalWsBridgeSecurity, OriginOnlyAllowsLocalhost) {
    const std::string valid_key_line =
        std::string("Sec-WebSocket-Key: ") + kValidKey + "\r\n";

    std::string key;
    EXPECT_TRUE(ws_extract_handshake_key(ws_request(valid_key_line), key));
    EXPECT_EQ(key, kValidKey);

    for (const char* origin : {"http://localhost:8080", "https://127.0.0.1:5173",
                               "http://[::1]:3000"}) {
        const std::string req = ws_request(std::string("Origin: ") + origin + "\r\n" +
                                           valid_key_line);
        EXPECT_TRUE(ws_extract_handshake_key(req, key)) << origin;
        EXPECT_EQ(key, kValidKey);
    }

    // Header name matching is case-insensitive.
    EXPECT_TRUE(ws_extract_handshake_key(
        ws_request("origin: http://localhost:8080\r\n" + valid_key_line), key));

    for (const char* origin : {"http://evil.example", "https://localhost.evil.com",
                               "http://127.0.0.1.evil.com", "null", "file://"}) {
        const std::string req = ws_request(std::string("Origin: ") + origin + "\r\n" +
                                           valid_key_line);
        EXPECT_FALSE(ws_extract_handshake_key(req, key)) << origin;
    }

    // Hostile Origin is rejected even when the key is valid.
    const std::string hostile =
        ws_request(std::string("Origin: http://evil.example\r\n") + valid_key_line);
    EXPECT_FALSE(ws_extract_handshake_key(hostile, key));
}

TEST(LocalWsBridgeSecurity, WebSocketKeyFormatValidation) {
    const std::string good_line = std::string("Sec-WebSocket-Key: ") + kValidKey + "\r\n";
    const std::string short_line =
        std::string("Sec-WebSocket-Key: ") + std::string(kValidKey).substr(0, 23) + "\r\n";
    std::string bad_padding = std::string(24, 'A');
    bad_padding[22] = 'A';
    bad_padding[23] = 'B';
    const std::string bad_padding_line = "Sec-WebSocket-Key: " + bad_padding + "\r\n";
    const std::string long_line =
        std::string("Sec-WebSocket-Key: ") + kValidKey + "extra\r\n";

    std::string key;
    EXPECT_FALSE(ws_extract_handshake_key(ws_request(""), key));
    EXPECT_FALSE(ws_extract_handshake_key(ws_request(short_line), key));
    EXPECT_FALSE(ws_extract_handshake_key(ws_request(bad_padding_line), key));
    EXPECT_FALSE(ws_extract_handshake_key(ws_request(long_line), key));
    EXPECT_FALSE(ws_extract_handshake_key(
        std::string("GET / HTTP/1.1\r\nSec-WebSocket-Key: ") + kValidKey, key)); // no CRLF
    EXPECT_TRUE(ws_extract_handshake_key(ws_request(good_line), key));
    EXPECT_EQ(key, kValidKey);
}
