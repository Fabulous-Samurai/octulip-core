// Regression tests for the local RWKV-7 IDE HTTP server hardening:
// Origin allowlist and request/header size limits.

#include <gtest/gtest.h>

#include <string>
#include <string_view>

#define OCTULIP_RWKV7_IDE_SERVER_TEST 1
#include "../examples/rwkv7_ide_server.cpp"

namespace {

constexpr size_t kMaxReq = 1024 * 1024;
constexpr size_t kMaxHdr = 64 * 1024;

HttpReadState eval_request(const std::string& req) {
    size_t hdr_end = std::string::npos;
    size_t content_len = 0;
    return http_request_read_state(req, hdr_end, content_len);
}

} // namespace

TEST(LocalHttpServerSecurity, OriginOnlyAllowsLocalhost) {
    EXPECT_TRUE(is_allowed_origin(""));
    EXPECT_TRUE(is_allowed_origin("http://localhost"));
    EXPECT_TRUE(is_allowed_origin("http://localhost:3000"));
    EXPECT_TRUE(is_allowed_origin("https://127.0.0.1:8765"));
    EXPECT_TRUE(is_allowed_origin("http://127.0.0.1"));
    EXPECT_TRUE(is_allowed_origin("http://[::1]:8080"));
    EXPECT_FALSE(is_allowed_origin("https://localhost/path"));

    EXPECT_FALSE(is_allowed_origin("http://evil.example"));
    EXPECT_FALSE(is_allowed_origin("https://localhost.evil.com"));
    EXPECT_FALSE(is_allowed_origin("http://127.0.0.1.evil.com"));
    EXPECT_FALSE(is_allowed_origin("http://localhost@evil.example"));
    EXPECT_FALSE(is_allowed_origin("http://[::1].evil.example"));
    EXPECT_FALSE(is_allowed_origin("http://localhost?foo=1"));
    EXPECT_FALSE(is_allowed_origin("http://localhost#frag"));
    EXPECT_FALSE(is_allowed_origin("http://localhost:8080\r\nX-Injected: 1"));
    EXPECT_FALSE(is_allowed_origin("http://localhost:8080\nX-Injected: 1"));
    EXPECT_FALSE(is_allowed_origin("http://localhost:8080\r"));
    EXPECT_FALSE(is_allowed_origin("http://127.0.0.1:0"));
    EXPECT_FALSE(is_allowed_origin("http://127.0.0.1:65536"));
    EXPECT_FALSE(is_allowed_origin("null"));
    EXPECT_FALSE(is_allowed_origin("file://"));
    EXPECT_FALSE(is_allowed_origin("ws://localhost:8765"));
    EXPECT_FALSE(is_allowed_origin("http://[::1"));
}

TEST(LocalHttpServerSecurity, RouteParsingMatchesExactMethodAndPath) {
    std::string_view method;
    std::string_view path;
    EXPECT_TRUE(parse_request_target("GET /v1/models HTTP/1.1", method, path));
    EXPECT_EQ(method, "GET");
    EXPECT_EQ(path, "/v1/models");

    EXPECT_TRUE(parse_request_target("POST /v1/completions?stream=false HTTP/1.1", method, path));
    EXPECT_EQ(method, "POST");
    EXPECT_EQ(path, "/v1/completions");

    EXPECT_FALSE(parse_request_target("MALFORMED", method, path));
    EXPECT_FALSE(parse_request_target("GET /v1/models", method, path));
}

TEST(LocalHttpServerSecurity, HostOnlyAllowsLocalhost) {
    EXPECT_TRUE(is_allowed_host(""));
    EXPECT_TRUE(is_allowed_host("127.0.0.1"));
    EXPECT_TRUE(is_allowed_host("127.0.0.1:8765"));
    EXPECT_TRUE(is_allowed_host("localhost"));
    EXPECT_TRUE(is_allowed_host("localhost:8765"));
    EXPECT_TRUE(is_allowed_host("[::1]:8765"));

    EXPECT_FALSE(is_allowed_host("evil.example"));
    EXPECT_FALSE(is_allowed_host("localhost.evil.com"));
    EXPECT_FALSE(is_allowed_host("127.0.0.1.evil.com"));
    EXPECT_FALSE(is_allowed_host("evil.example:8765"));
    EXPECT_FALSE(is_allowed_host("127.0.0.1:abc"));
    EXPECT_FALSE(is_allowed_host("127.0.0.1:"));
    EXPECT_FALSE(is_allowed_host("user@127.0.0.1"));
    EXPECT_FALSE(is_allowed_host("127.0.0.1/path"));
    EXPECT_FALSE(is_allowed_host("[::1"));
}

TEST(LocalHttpServerSecurity, BearerTokenAuthorization) {
    constexpr std::string_view kToken = "s3cret-token";
    const std::string hdr_ok = "GET /v1/models HTTP/1.1\r\nAuthorization: Bearer s3cret-token\r\n\r\n";
    const std::string hdr_lower = "GET /v1/models HTTP/1.1\r\nauthorization: bearer s3cret-token\r\n\r\n";
    const std::string hdr_bad = "GET /v1/models HTTP/1.1\r\nAuthorization: Bearer wrong-token\r\n\r\n";
    const std::string hdr_none = "GET /v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    const std::string hdr_empty = "GET /v1/models HTTP/1.1\r\nAuthorization: Bearer \r\n\r\n";

    // Token verilmediyse dogrulama kapalidir.
    EXPECT_TRUE(is_authorized(hdr_none, ""));

    EXPECT_TRUE(is_authorized(hdr_ok, kToken));
    EXPECT_TRUE(is_authorized(hdr_lower, kToken));
    EXPECT_FALSE(is_authorized(hdr_bad, kToken));
    EXPECT_FALSE(is_authorized(hdr_none, kToken));
    EXPECT_FALSE(is_authorized(hdr_empty, kToken));
    EXPECT_FALSE(is_authorized(hdr_ok, "other-token"));
}

TEST(LocalHttpServerSecurity, RequestSizeLimits) {
    // Small valid request completes immediately.
    EXPECT_EQ(eval_request("GET /v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"),
              HttpReadState::Complete);

    // Incomplete headers ask for more data.
    EXPECT_EQ(eval_request("GET /v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\n"),
              HttpReadState::NeedMore);

    // Oversized header block without a terminator.
    std::string huge_header = "GET / HTTP/1.1\r\nX-Fill: ";
    huge_header.append(kMaxHdr, 'a');
    EXPECT_EQ(eval_request(huge_header), HttpReadState::TooLarge);

    // Oversized header block with terminator past the limit.
    huge_header += "\r\n\r\n";
    EXPECT_EQ(eval_request(huge_header), HttpReadState::TooLarge);

    // Header exactly at the limit is accepted; one byte more is rejected.
    std::string exact_header = "GET / HTTP/1.1\r\nX-Fill: ";
    exact_header.append(kMaxHdr - exact_header.size(), 'a');
    ASSERT_EQ(exact_header.size(), kMaxHdr);
    EXPECT_EQ(eval_request(exact_header), HttpReadState::NeedMore);
    exact_header += "\r\n\r\n";
    EXPECT_EQ(eval_request(exact_header), HttpReadState::Complete);

    std::string over_header = "GET / HTTP/1.1\r\nX-Fill: ";
    over_header.append(kMaxHdr + 1 - over_header.size(), 'a');
    EXPECT_EQ(eval_request(over_header), HttpReadState::TooLarge);

    // Content-Length above the total request limit is rejected.
    const std::string cl_over =
        "POST /v1/completions HTTP/1.1\r\nContent-Length: " +
        std::to_string(kMaxReq + 1) + "\r\n\r\n";
    EXPECT_EQ(eval_request(cl_over), HttpReadState::TooLarge);

    // Malformed and negative Content-Length values are rejected.
    EXPECT_EQ(eval_request("POST /v1/completions HTTP/1.1\r\nContent-Length: 12x\r\n\r\n"),
              HttpReadState::TooLarge);
    EXPECT_EQ(eval_request("POST /v1/completions HTTP/1.1\r\nContent-Length: -1\r\n\r\n"),
              HttpReadState::TooLarge);

    // Body is awaited until Content-Length bytes arrive.
    std::string body_req =
        "POST /v1/completions HTTP/1.1\r\nContent-Length: 5\r\n\r\nabc";
    EXPECT_EQ(eval_request(body_req), HttpReadState::NeedMore);
    body_req += "de";
    EXPECT_EQ(eval_request(body_req), HttpReadState::Complete);

    // Total request exactly at 1 MiB is accepted; one extra byte is rejected.
    size_t body_len = 1024;
    for (int i = 0; i < 3; ++i) {
        const std::string h =
            "POST /x HTTP/1.1\r\nContent-Length: " + std::to_string(body_len) + "\r\n\r\n";
        body_len = kMaxReq - h.size();
    }
    const std::string exact_hdr =
        "POST /x HTTP/1.1\r\nContent-Length: " + std::to_string(body_len) + "\r\n\r\n";
    ASSERT_EQ(exact_hdr.size() + body_len, kMaxReq);
    std::string exact_req = exact_hdr + std::string(body_len, 'a');
    EXPECT_EQ(eval_request(exact_req), HttpReadState::Complete);
    exact_req.push_back('b');
    EXPECT_EQ(eval_request(exact_req), HttpReadState::TooLarge);

    // Incremental state tracking preserves parsed Content-Length.
    size_t hdr_end = std::string::npos;
    size_t content_len = 0;
    std::string inc = "POST /v1/chat/completions HTTP/1.1\r\nContent-Length: 4\r\n";
    EXPECT_EQ(http_request_read_state(inc, hdr_end, content_len), HttpReadState::NeedMore);
    inc += "\r\n{\"a";
    EXPECT_EQ(http_request_read_state(inc, hdr_end, content_len), HttpReadState::NeedMore);
    EXPECT_EQ(content_len, 4u);
    inc += "}";
    EXPECT_EQ(http_request_read_state(inc, hdr_end, content_len), HttpReadState::Complete);
}

TEST(LocalHttpServerSecurity, IntegerParsingIsOverflowSafe) {
    EXPECT_EQ(json_get_int("{\"max_tokens\": 123}", "max_tokens", 7), 123);
    EXPECT_EQ(json_get_int("{\"max_tokens\": 999999999999999999999999}", "max_tokens", 7),
              1000000000);
    EXPECT_EQ(json_get_int("{\"max_tokens\": \"x\"}", "max_tokens", 7), 7);

    EXPECT_EQ(parse_int_arg("70000", -1), 70000);
    EXPECT_EQ(parse_int_arg("12x", -1), -1);
    EXPECT_EQ(parse_int_arg(nullptr, -1), -1);
}
