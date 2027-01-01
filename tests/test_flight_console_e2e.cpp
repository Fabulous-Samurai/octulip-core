// ============================================================================
// tests/test_flight_console_e2e.cpp
// End-to-end TDD suite for octulip_flight_console:
//   1. CrashWorkerProducesValidFnv1a64Dump
//   2. RejectsNonLocalhostOriginAndPathTraversal
//   3. SerializesOverlappingCrashRequestsAndReapsChild
// ============================================================================

#include "octulip/ext/crash_dumper.hpp"
#include "octulip/ext/telemetry_sample.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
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
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <csignal>
#endif

namespace {

#if !defined(OCTULIP_FLIGHT_CONSOLE_BIN)
#error "OCTULIP_FLIGHT_CONSOLE_BIN must be defined by CMake"
#endif
#if !defined(OCTULIP_FLIGHT_READER_BIN)
#error "OCTULIP_FLIGHT_READER_BIN must be defined by CMake"
#endif
#if !defined(OCTULIP_FLIGHT_WEB_DIR)
#error "OCTULIP_FLIGHT_WEB_DIR must be defined by CMake"
#endif

class ScopedWsa {
public:
  ScopedWsa() {
#if defined(_WIN32)
    WSADATA data{};
    ok_ = (WSAStartup(MAKEWORD(2, 2), &data) == 0);
#endif
  }
  ~ScopedWsa() {
#if defined(_WIN32)
    if (ok_) {
      WSACleanup();
    }
#endif
  }

private:
#if defined(_WIN32)
  bool ok_{false};
#endif
};

class TempDir {
public:
  explicit TempDir(const char *tag)
      : path_(std::filesystem::temp_directory_path() /
              (std::string(tag) + "_" +
               std::to_string(std::chrono::steady_clock::now()
                                  .time_since_epoch()
                                  .count()))) {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
    std::filesystem::create_directories(path_, ec);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  [[nodiscard]] const std::filesystem::path &path() const noexcept {
    return path_;
  }

private:
  std::filesystem::path path_;
};

std::string read_text_file(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

#if defined(_WIN32)
std::string quote_win_arg(const std::string &arg) {
  if (arg.empty())
    return "\"\"";
  if (arg.find_first_of(" \t\n\v\"") == std::string::npos)
    return arg;
  std::string out = "\"";
  std::size_t backslashes = 0;
  for (char c : arg) {
    if (c == '\\') {
      ++backslashes;
    } else if (c == '"') {
      out.append(backslashes * 2 + 1, '\\');
      out.push_back('"');
      backslashes = 0;
    } else {
      out.append(backslashes, '\\');
      backslashes = 0;
      out.push_back(c);
    }
  }
  out.append(backslashes * 2, '\\');
  out.push_back('"');
  return out;
}

int run_process_sync(const std::string &exe,
                     const std::vector<std::string> &args,
                     bool *terminated_by_fault = nullptr) {
  if (terminated_by_fault)
    *terminated_by_fault = false;
  std::string cmd = quote_win_arg(exe);
  for (const auto &a : args) {
    cmd.push_back(' ');
    cmd += quote_win_arg(a);
  }
  STARTUPINFOA si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::vector<char> mutable_cmd(cmd.begin(), cmd.end());
  mutable_cmd.push_back('\0');
  if (!CreateProcessA(nullptr, mutable_cmd.data(), nullptr, nullptr, FALSE, 0,
                      nullptr, nullptr, &si, &pi)) {
    return -1;
  }
  const DWORD wait_rc = WaitForSingleObject(pi.hProcess, 15000);
  DWORD code = 1;
  if (wait_rc == WAIT_OBJECT_0) {
    GetExitCodeProcess(pi.hProcess, &code);
    if (terminated_by_fault && (code == 139u || code >= 0xC0000000u)) {
      *terminated_by_fault = true;
    }
  } else {
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 3000);
    code = 254;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return static_cast<int>(code);
}

class ChildServer {
public:
  bool start(const std::string &exe, const std::vector<std::string> &args) {
    std::string cmd = quote_win_arg(exe);
    for (const auto &a : args) {
      cmd.push_back(' ');
      cmd += quote_win_arg(a);
    }
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    std::vector<char> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back('\0');
    if (!CreateProcessA(nullptr, mutable_cmd.data(), nullptr, nullptr, FALSE, 0,
                        nullptr, nullptr, &si, &pi_)) {
      return false;
    }
    running_ = true;
    return true;
  }
  void stop() {
    if (!running_)
      return;
    TerminateProcess(pi_.hProcess, 0);
    WaitForSingleObject(pi_.hProcess, 5000);
    CloseHandle(pi_.hThread);
    CloseHandle(pi_.hProcess);
    pi_ = {};
    running_ = false;
  }
  ~ChildServer() { stop(); }

private:
  PROCESS_INFORMATION pi_{};
  bool running_{false};
};

using SocketFd = SOCKET;
constexpr SocketFd kInvalidFd = INVALID_SOCKET;
void close_fd(SocketFd fd) {
  if (fd != kInvalidFd)
    closesocket(fd);
}
#else
int run_process_sync(const std::string &exe,
                     const std::vector<std::string> &args,
                     bool *terminated_by_fault = nullptr) {
  if (terminated_by_fault)
    *terminated_by_fault = false;
  pid_t pid = ::fork();
  if (pid < 0)
    return -1;
  if (pid == 0) {
    std::vector<char *> argv;
    argv.reserve(args.size() + 2);
    argv.push_back(const_cast<char *>(exe.c_str()));
    for (const auto &a : args) {
      argv.push_back(const_cast<char *>(a.c_str()));
    }
    argv.push_back(nullptr);
    ::execvp(exe.c_str(), argv.data());
    ::_exit(127);
  }
  int status = 0;
  if (::waitpid(pid, &status, 0) < 0) {
    return -1;
  }
  if (WIFSIGNALED(status)) {
    if (terminated_by_fault)
      *terminated_by_fault = true;
    return 128 + WTERMSIG(status);
  }
  if (WIFEXITED(status)) {
    const int rc = WEXITSTATUS(status);
    if (terminated_by_fault && rc >= 128)
      *terminated_by_fault = true;
    return rc;
  }
  return -1;
}

class ChildServer {
public:
  bool start(const std::string &exe, const std::vector<std::string> &args) {
    pid_ = ::fork();
    if (pid_ < 0)
      return false;
    if (pid_ == 0) {
      std::vector<char *> argv;
      argv.reserve(args.size() + 2);
      argv.push_back(const_cast<char *>(exe.c_str()));
      for (const auto &a : args) {
        argv.push_back(const_cast<char *>(a.c_str()));
      }
      argv.push_back(nullptr);
      ::execvp(exe.c_str(), argv.data());
      ::_exit(127);
    }
    running_ = true;
    return true;
  }
  void stop() {
    if (!running_)
      return;
    ::kill(pid_, SIGTERM);
    int status = 0;
    for (int i = 0; i < 40; ++i) {
      if (::waitpid(pid_, &status, WNOHANG) == pid_) {
        running_ = false;
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ::kill(pid_, SIGKILL);
    ::waitpid(pid_, &status, 0);
    running_ = false;
  }
  ~ChildServer() { stop(); }

private:
  pid_t pid_{-1};
  bool running_{false};
};

using SocketFd = int;
constexpr SocketFd kInvalidFd = -1;
void close_fd(SocketFd fd) {
  if (fd != kInvalidFd)
    ::close(fd);
}
#endif

uint16_t pick_free_port() {
  SocketFd fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd == kInvalidFd)
    return 0;
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
    close_fd(fd);
    return 0;
  }
  socklen_t len = sizeof(addr);
  uint16_t port = 0;
  if (::getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &len) == 0) {
    port = ntohs(addr.sin_port);
  }
  close_fd(fd);
  return port;
}

struct HttpReply {
  int status{0};
  std::string raw;
  std::string body;
};

HttpReply send_raw_http(uint16_t port, const std::string &request,
                        int timeout_ms = 15000) {
  HttpReply reply;
  SocketFd fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd == kInvalidFd)
    return reply;
#if defined(_WIN32)
  DWORD tv = static_cast<DWORD>(timeout_ms);
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&tv),
             sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&tv),
             sizeof(tv));
#else
  struct timeval tv{};
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(port);
  if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
    close_fd(fd);
    return reply;
  }
  std::size_t sent = 0;
  while (sent < request.size()) {
    const auto n = ::send(fd, request.data() + sent,
                          static_cast<int>(request.size() - sent), 0);
    if (n <= 0) {
      close_fd(fd);
      return reply;
    }
    sent += static_cast<std::size_t>(n);
  }
  char buf[4096];
  while (true) {
    const auto n = ::recv(fd, buf, sizeof(buf), 0);
    if (n <= 0)
      break;
    reply.raw.append(buf, static_cast<std::size_t>(n));
  }
  close_fd(fd);
  const auto sp = reply.raw.find(' ');
  if (sp != std::string::npos && sp + 4 <= reply.raw.size()) {
    reply.status = std::atoi(reply.raw.c_str() + sp + 1);
  }
  const auto sep = reply.raw.find("\r\n\r\n");
  if (sep != std::string::npos) {
    reply.body = reply.raw.substr(sep + 4);
  }
  return reply;
}

bool wait_for_server(uint16_t port) {
  const std::string req = "GET /api/postmortem HTTP/1.1\r\n"
                          "Host: 127.0.0.1:" +
                          std::to_string(port) +
                          "\r\n"
                          "Connection: close\r\n\r\n";
  for (int i = 0; i < 60; ++i) {
    const auto reply = send_raw_http(port, req, 500);
    if (reply.status == 200) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return false;
}

} // namespace

TEST(FlightConsoleE2E, CrashWorkerProducesValidFnv1a64Dump) {
  TempDir tmp("octulip_console_crash_worker");
  const auto dump_path = tmp.path() / "flight_dump.bin";
  const auto json_path = tmp.path() / "summary.json";
  const auto mcap_path = tmp.path() / "trace.mcap";
  const auto pftrace_path = tmp.path() / "trace.pftrace";

  bool faulted = false;
  const int worker_rc = run_process_sync(
      OCTULIP_FLIGHT_CONSOLE_BIN,
      {"--crash-worker", dump_path.string()}, &faulted);
  ASSERT_NE(worker_rc, 0);
  ASSERT_TRUE(faulted) << "Expected fatal fault/signal exit, got " << worker_rc;
  ASSERT_TRUE(std::filesystem::exists(dump_path));
  ASSERT_GT(std::filesystem::file_size(dump_path),
            sizeof(octulip::ext::flight::FlightDumpHeader));

  const int reader_rc = run_process_sync(
      OCTULIP_FLIGHT_READER_BIN,
      {dump_path.string(), "--out-json", json_path.string(), "--out-mcap",
       mcap_path.string(), "--out-pftrace", pftrace_path.string()});
  ASSERT_EQ(reader_rc, 0);

  const std::string json = read_text_file(json_path);
  EXPECT_NE(json.find("\"header_ok\": true"), std::string::npos);
  EXPECT_NE(json.find("\"checksum_ok\": true"), std::string::npos);
  EXPECT_NE(json.find("\"status\": \"OK\""), std::string::npos);
  ASSERT_TRUE(std::filesystem::exists(mcap_path));
  ASSERT_TRUE(std::filesystem::exists(pftrace_path));
  EXPECT_GT(std::filesystem::file_size(mcap_path), 0u);
  EXPECT_GT(std::filesystem::file_size(pftrace_path), 0u);
}

TEST(FlightConsoleE2E, RejectsNonLocalhostOriginAndPathTraversal) {
  ScopedWsa wsa;
  TempDir tmp("octulip_console_security");
  const uint16_t port = pick_free_port();
  ASSERT_NE(port, 0u);

  ChildServer server;
  ASSERT_TRUE(server.start(
      OCTULIP_FLIGHT_CONSOLE_BIN,
      {"--port", std::to_string(port), "--web-dir", OCTULIP_FLIGHT_WEB_DIR,
       "--scratch-dir", tmp.path().string(), "--reader-bin",
       OCTULIP_FLIGHT_READER_BIN}));
  ASSERT_TRUE(wait_for_server(port));

  // 1. Non-localhost Origin rejected with 403.
  {
    const std::string req = "GET /api/postmortem HTTP/1.1\r\n"
                            "Host: 127.0.0.1:" +
                            std::to_string(port) +
                            "\r\n"
                            "Origin: https://evil.example\r\n"
                            "Connection: close\r\n\r\n";
    const auto r = send_raw_http(port, req);
    EXPECT_EQ(r.status, 403);
  }

  // 2. Malformed Sec-WebSocket-Key rejected with 400.
  {
    const std::string req = "GET /ws HTTP/1.1\r\n"
                            "Host: 127.0.0.1:" +
                            std::to_string(port) +
                            "\r\n"
                            "Origin: http://127.0.0.1:" +
                            std::to_string(port) +
                            "\r\n"
                            "Upgrade: websocket\r\n"
                            "Connection: Upgrade\r\n"
                            "Sec-WebSocket-Key: not-a-valid-key\r\n"
                            "Sec-WebSocket-Version: 13\r\n\r\n";
    const auto r = send_raw_http(port, req);
    EXPECT_EQ(r.status, 400);
  }

  // 3. Path traversal on /api/artifact/ rejected with 400 or 404.
  {
    const std::string req = "GET /api/artifact/../../etc/passwd HTTP/1.1\r\n"
                            "Host: 127.0.0.1:" +
                            std::to_string(port) +
                            "\r\n"
                            "Connection: close\r\n\r\n";
    const auto r = send_raw_http(port, req);
    EXPECT_TRUE(r.status == 400 || r.status == 404) << "status=" << r.status;
  }

  // 4. Layout endpoint serves foxglove-layout.json when present.
  {
    const std::string req = "GET /api/artifact/layout HTTP/1.1\r\n"
                            "Host: 127.0.0.1:" +
                            std::to_string(port) +
                            "\r\n"
                            "Connection: close\r\n\r\n";
    const auto r = send_raw_http(port, req);
    EXPECT_EQ(r.status, 200);
    EXPECT_NE(r.body.find("configById"), std::string::npos);
  }
}

TEST(FlightConsoleE2E, SerializesOverlappingCrashRequestsAndReapsChild) {
  ScopedWsa wsa;
  TempDir tmp("octulip_console_overlap");
  const uint16_t port = pick_free_port();
  ASSERT_NE(port, 0u);

  ChildServer server;
  ASSERT_TRUE(server.start(
      OCTULIP_FLIGHT_CONSOLE_BIN,
      {"--port", std::to_string(port), "--web-dir", OCTULIP_FLIGHT_WEB_DIR,
       "--scratch-dir", tmp.path().string(), "--reader-bin",
       OCTULIP_FLIGHT_READER_BIN}));
  ASSERT_TRUE(wait_for_server(port));

  const std::string body =
      R"({"cmd":"chaos","target":"inject_sigsegv","enabled":true})";
  const std::string req =
      "POST /api/chaos HTTP/1.1\r\n"
      "Host: 127.0.0.1:" +
      std::to_string(port) +
      "\r\n"
      "Origin: http://127.0.0.1:" +
      std::to_string(port) +
      "\r\n"
      "Content-Type: application/json\r\n"
      "Content-Length: " +
      std::to_string(body.size()) +
      "\r\n"
      "Connection: close\r\n\r\n" +
      body;

  HttpReply r1;
  HttpReply r2;
  std::thread t1([&]() { r1 = send_raw_http(port, req, 20000); });
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  std::thread t2([&]() { r2 = send_raw_http(port, req, 20000); });
  t1.join();
  t2.join();

  const bool r1_busy = (r1.body.find("\"busy\"") != std::string::npos);
  const bool r2_busy = (r2.body.find("\"busy\"") != std::string::npos);
  const bool r1_ok = (r1.body.find("\"ok\":true") != std::string::npos);
  const bool r2_ok = (r2.body.find("\"ok\":true") != std::string::npos);

  EXPECT_TRUE(r1_ok || r2_ok) << "r1=" << r1.body << " r2=" << r2.body;
  // At least one completed cleanly; if overlapping in flight, the other must
  // report busy rather than crashing or double-spawning.
  if (r1_ok && r2_ok) {
    // Non-overlapping fast completion is theoretically possible on very fast
    // hosts; accept only if postmortem is valid.
    ADD_FAILURE() << "Expected overlapping crash requests to serialize with one busy response; r1="
                  << r1.body << " r2=" << r2.body;
  } else {
    EXPECT_TRUE(r1_busy || r2_busy) << "r1=" << r1.body << " r2=" << r2.body;
  }

  // Server must remain alive and serve valid post-mortem JSON.
  const std::string pm_req = "GET /api/postmortem HTTP/1.1\r\n"
                             "Host: 127.0.0.1:" +
                             std::to_string(port) +
                             "\r\n"
                             "Connection: close\r\n\r\n";
  const auto pm = send_raw_http(port, pm_req, 5000);
  ASSERT_EQ(pm.status, 200);
  EXPECT_NE(pm.body.find("\"header_ok\": true"), std::string::npos);
  EXPECT_NE(pm.body.find("\"checksum_ok\": true"), std::string::npos);
}
