// ============================================================================
// examples/flight_console/flight_console_server.cpp
// Octulip v2.6 — Flight-Test Console HIL Server, Chaos Switchboard &
// Isolated SIGSEGV Crash Worker.
//
// Zero external dependencies beyond Octulip::FlightTelemetry,
// SpscTulipSupervisor, include/net/ws_minimal.hpp, and platform sockets.
// ============================================================================

#include "net/ws_minimal.hpp"
#include "octulip/ext/crash_dumper.hpp"
#include "octulip/ext/flight_recorder.hpp"
#include "octulip/ext/telemetry_sample.hpp"
#include "supervisor/spsc_tulip_supervisor.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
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
#include <pthread.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using octulip::ext::flight::CrashDumper;
using octulip::ext::flight::FlightPosePayload;
using octulip::ext::flight::FlightRecorder;
using octulip::ext::flight::SampleFlags;
using octulip::ext::flight::TelemetrySample;
using octulip::ext::flight::kPayloadSchemaFlightPose;
using octulip::net::SocketFd;
using octulip::net::ascii_iequals;
using octulip::net::base64_encode;
using octulip::net::close_socket;
using octulip::net::has_bare_cr_or_lf;
using octulip::net::ignore_sigpipe_once;
using octulip::net::kInvalidSocket;
using octulip::net::kSendNoSignalFlags;
using octulip::net::last_err_is_interrupted;
using octulip::net::last_err_is_would_block;
using octulip::net::send_all_deadline;
using octulip::net::set_nonblocking;
using octulip::net::sha1_bytes;
using octulip::net::trim_ows;
using octulip::net::ws_extract_handshake_key;
using octulip::net::ws_host_allowed;
using octulip::net::ws_origin_allowed;

constexpr std::size_t kMaxHeaderBytes = 64u * 1024u;
constexpr std::size_t kMaxBodyBytes = 1024u * 1024u;
constexpr double kDeadlineNs = 1000000.0; // 1.0 ms (1 kHz control loop)
constexpr uint64_t kCalibratedFreqHz = 1000000000ULL;

// Pin thread to a non-zero CPU core (when more than one core is available) to
// avoid Core 0 OS interrupt/DPC noise.
unsigned pick_nonzero_core(unsigned requested) noexcept {
  const unsigned hc = std::max(1u, std::thread::hardware_concurrency());
  if (hc <= 1u)
    return 0u;
  if (requested == 0u || requested >= hc) {
    return 1u + ((requested > 0u ? (requested - 1u) : 1u) % (hc - 1u));
  }
  return requested;
}

unsigned pick_distinct_cold_core(unsigned hil_core) noexcept {
  const unsigned hc = std::max(1u, std::thread::hardware_concurrency());
  if (hc <= 2u)
    return hil_core;
  unsigned candidate = (hc >= 5u) ? ((hil_core + 2u) % hc) : ((hil_core + 1u) % hc);
  if (candidate == 0u || candidate == hil_core) {
    for (unsigned c = 1u; c < hc; ++c) {
      if (c != hil_core) {
        candidate = c;
        break;
      }
    }
  }
  return candidate;
}

unsigned pin_current_thread(unsigned requested_core, bool high_priority) noexcept {
  const unsigned target = pick_nonzero_core(requested_core);
#if defined(_WIN32)
  const DWORD_PTR mask = static_cast<DWORD_PTR>(1ULL) << (target % 64u);
  (void)SetThreadAffinityMask(GetCurrentThread(), mask);
  (void)SetThreadPriority(GetCurrentThread(), high_priority
                                                  ? THREAD_PRIORITY_ABOVE_NORMAL
                                                  : THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__linux__)
  (void)high_priority;
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(target % CPU_SETSIZE, &set);
  (void)pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
#else
  (void)high_priority;
#endif
  return target;
}

// ---------------------------------------------------------------------------
// Global stop flag for clean SIGINT/SIGTERM shutdown
// ---------------------------------------------------------------------------
std::atomic<bool> g_stop_requested{false};

void handle_shutdown_signal(int /*sig*/) noexcept {
  g_stop_requested.store(true, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// Isolated --crash-worker globals (static lifetime for signal/VEH safety)
// ---------------------------------------------------------------------------
FlightRecorder<1024, 4096, 16, 50, 16> g_crash_recorder;
CrashDumper g_crash_dumper;

#if defined(_WIN32)
LONG WINAPI windows_veh_crash_handler(EXCEPTION_POINTERS *info) noexcept {
  if (!info || !info->ExceptionRecord) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  const DWORD code = info->ExceptionRecord->ExceptionCode;
  if (code == EXCEPTION_ACCESS_VIOLATION ||
      code == EXCEPTION_ILLEGAL_INSTRUCTION ||
      code == EXCEPTION_STACK_OVERFLOW ||
      code == EXCEPTION_INT_DIVIDE_BY_ZERO) {
    CrashDumper *dumper =
        octulip::ext::flight::g_active_crash_dumper.load(std::memory_order_acquire);
    if (dumper) {
      if (dumper->dump_bound_ring() == 0) {
        (void)dumper->dump_last_bytes(static_cast<std::size_t>(-1));
      }
    }
    TerminateProcess(GetCurrentProcess(), 139u);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}
#endif

[[noreturn]] void trigger_fatal_null_write() noexcept {
  std::atomic<int *> null_ptr{nullptr};
  volatile int *target = null_ptr.load(std::memory_order_relaxed);
  *const_cast<volatile int *>(target) = 0xDEAD;
  std::abort();
}

int run_crash_worker(const std::string &dump_path) {
  if (dump_path.empty()) {
    std::cerr << "Error: --crash-worker requires a dump file path\n";
    return 1;
  }
  const std::filesystem::path parent =
      std::filesystem::path(dump_path).parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
  }

  if (!g_crash_dumper.open_file(dump_path.c_str())) {
    std::cerr << "Error: failed to open crash dump file: " << dump_path << "\n";
    return 2;
  }

  g_crash_recorder.bind_blackbox(g_crash_dumper, kCalibratedFreqHz,
                                 /*chunked=*/true);

#if defined(_WIN32)
  SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
  octulip::ext::flight::g_active_crash_dumper.store(&g_crash_dumper,
                                                    std::memory_order_release);
  (void)AddVectoredExceptionHandler(1, windows_veh_crash_handler);
#else
  octulip::ext::flight::install_crash_signal_handlers(&g_crash_dumper);
#endif

  const auto base_tp = std::chrono::steady_clock::now();
  constexpr uint32_t kPreCrashSamples = 128;
  for (uint32_t i = 0; i < kPreCrashSamples; ++i) {
    TelemetrySample s{};
    const uint64_t elapsed_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - base_tp)
            .count());
    s.rdtscp = elapsed_ns + static_cast<uint64_t>(i) * 1000000ULL;
    s.sequence_id = i + 1ULL;
    s.epoch_id = 1u;
    s.mission_id = 42u;
    s.channel_id = 0u;
    s.reserved = kPayloadSchemaFlightPose;
    if (i == 0) {
      s.flags = static_cast<uint16_t>(SampleFlags::EpochStart);
    } else if (i + 1 == kPreCrashSamples) {
      s.flags = static_cast<uint16_t>(SampleFlags::CrashMarker) |
                static_cast<uint16_t>(SampleFlags::ShieldActive);
    }

    const float t = static_cast<float>(i) * 0.05f;
    FlightPosePayload pose{};
    pose.pos_x = 2.0f * std::sin(t);
    pose.pos_y = 1.0f * std::sin(2.0f * t);
    pose.pos_z = 1.5f + 0.15f * std::cos(t);
    pose.latency_ns = 1800.0f + static_cast<float>(i % 17) * 50.0f;
    pose.cross_track_cm = 0.8f + static_cast<float>(i % 5) * 0.2f;
    pose.q3_edge_mask = (i % 8u);
    pose.speed_mps = 1.4f;
    pose.missed_deadlines = 0u;
    std::memcpy(s.payload, &pose, sizeof(pose));
    (void)g_crash_recorder.record(s);
  }

  // Real fatal fault: VEH (Windows) / SIGSEGV handler (POSIX) flushes ring.
  trigger_fatal_null_write();
}

// ---------------------------------------------------------------------------
// Safe Process Launcher (no shell, zero command injection)
// ---------------------------------------------------------------------------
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

int spawn_and_wait(const std::string &exe, const std::vector<std::string> &args,
                   uint32_t timeout_ms = 15000) {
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
  const DWORD wait_rc = WaitForSingleObject(pi.hProcess, timeout_ms);
  DWORD code = 1;
  if (wait_rc == WAIT_OBJECT_0) {
    GetExitCodeProcess(pi.hProcess, &code);
  } else {
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 3000);
    code = 254;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return static_cast<int>(code);
}
#else
int spawn_and_wait(const std::string &exe, const std::vector<std::string> &args,
                   uint32_t timeout_ms = 15000) {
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
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  int status = 0;
  for (;;) {
    pid_t res = ::waitpid(pid, &status, WNOHANG);
    if (res == pid) {
      break;
    }
    if (res < 0) {
      if (errno == EINTR)
        continue;
      return -1;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      ::kill(pid, SIGKILL);
      (void)::waitpid(pid, &status, 0);
      return -1;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  if (WIFSIGNALED(status)) {
    return 128 + WTERMSIG(status);
  }
  if (WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  return -1;
}
#endif

// ---------------------------------------------------------------------------
// Minimal JSON Helpers (strict, bounded, zero external deps)
// ---------------------------------------------------------------------------
bool json_find_string(std::string_view json, std::string_view key,
                      std::string &out) {
  const std::string needle = "\"" + std::string(key) + "\"";
  std::size_t pos = json.find(needle);
  if (pos == std::string_view::npos)
    return false;
  pos = json.find(':', pos + needle.size());
  if (pos == std::string_view::npos)
    return false;
  ++pos;
  while (pos < json.size() &&
         (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' ||
          json[pos] == '\n')) {
    ++pos;
  }
  if (pos >= json.size() || json[pos] != '"')
    return false;
  ++pos;
  std::size_t end = json.find('"', pos);
  if (end == std::string_view::npos)
    return false;
  out.assign(json.substr(pos, end - pos));
  return true;
}

bool json_find_bool(std::string_view json, std::string_view key, bool &out) {
  const std::string needle = "\"" + std::string(key) + "\"";
  std::size_t pos = json.find(needle);
  if (pos == std::string_view::npos)
    return false;
  pos = json.find(':', pos + needle.size());
  if (pos == std::string_view::npos)
    return false;
  ++pos;
  while (pos < json.size() &&
         (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' ||
          json[pos] == '\n')) {
    ++pos;
  }
  if (json.substr(pos, 4) == "true") {
    out = true;
    return true;
  }
  if (json.substr(pos, 5) == "false") {
    out = false;
    return true;
  }
  return false;
}

std::string read_file_bytes(const std::filesystem::path &path, bool &ok) {
  ok = false;
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return {};
  std::string data((std::istreambuf_iterator<char>(in)),
                   std::istreambuf_iterator<char>());
  ok = true;
  return data;
}

// ---------------------------------------------------------------------------
// Telemetry Snapshot & Server State
// ---------------------------------------------------------------------------
struct TelemetrySnapshot {
  uint64_t tick{0};
  double t_ms{0.0};
  double oct_x{0.0}, oct_y{0.0}, oct_z{1.5};
  double oct_roll{0.0}, oct_pitch{0.0}, oct_yaw{0.0};
  double oct_latency_ns{0.0};
  double oct_p50_ns{0.0}, oct_p99_ns{0.0}, oct_p999_ns{0.0};
  double oct_max_ns{0.0}, oct_jitter_ns{0.0};
  uint64_t oct_missed{0};
  bool shield_active{false};

  double ghost_x{0.0}, ghost_y{0.0}, ghost_z{1.5};
  double ghost_roll{0.0}, ghost_pitch{0.0}, ghost_yaw{0.0};
  double ghost_latency_ns{0.0};
  uint64_t ghost_missed{0};

  double deviation_cm{0.0};
  bool heap_churn{false};
  bool io_saturation{false};
  bool wind_impulse{false};
  bool crash_in_flight{false};
  bool postmortem_ready{false};
};

std::string format_telemetry_json(const TelemetrySnapshot &s) {
  std::ostringstream o;
  o << std::fixed << std::setprecision(4);
  o << "{\"tick\":" << s.tick << ",\"t_ms\":" << s.t_ms << ",\"octulip\":{"
    << "\"x\":" << s.oct_x << ",\"y\":" << s.oct_y << ",\"z\":" << s.oct_z
    << ",\"roll\":" << s.oct_roll << ",\"pitch\":" << s.oct_pitch
    << ",\"yaw\":" << s.oct_yaw << ",\"latency_ns\":" << s.oct_latency_ns
    << ",\"p50_ns\":" << s.oct_p50_ns << ",\"p99_ns\":" << s.oct_p99_ns
    << ",\"p999_ns\":" << s.oct_p999_ns << ",\"max_ns\":" << s.oct_max_ns
    << ",\"jitter_ns\":" << s.oct_jitter_ns
    << ",\"missed_deadlines\":" << s.oct_missed
    << ",\"shield_active\":" << (s.shield_active ? "true" : "false") << "}"
    << ",\"ghost\":{"
    << "\"x\":" << s.ghost_x << ",\"y\":" << s.ghost_y << ",\"z\":" << s.ghost_z
    << ",\"roll\":" << s.ghost_roll << ",\"pitch\":" << s.ghost_pitch
    << ",\"yaw\":" << s.ghost_yaw << ",\"latency_ns\":" << s.ghost_latency_ns
    << ",\"missed_deadlines\":" << s.ghost_missed << "}"
    << ",\"deviation_cm\":" << s.deviation_cm << ",\"chaos\":{"
    << "\"heap_churn\":" << (s.heap_churn ? "true" : "false")
    << ",\"io_saturation\":" << (s.io_saturation ? "true" : "false")
    << ",\"wind_impulse\":" << (s.wind_impulse ? "true" : "false")
    << ",\"crash_in_flight\":" << (s.crash_in_flight ? "true" : "false") << "}"
    << ",\"postmortem_ready\":" << (s.postmortem_ready ? "true" : "false")
    << "}";
  return o.str();
}

struct ServerConfig {
  std::string self_exe;
  uint16_t port{8787};
  std::filesystem::path web_dir{"examples/flight_console"};
  std::filesystem::path scratch_dir{"scratch_flight_console"};
  std::string reader_bin{"octulip_flight_dump_reader"};
  uint64_t headless_ticks{0};
  unsigned hil_core{2u};
};

class FlightConsoleServer {
public:
  explicit FlightConsoleServer(ServerConfig cfg) : cfg_(std::move(cfg)) {
    std::error_code ec;
    std::filesystem::create_directories(cfg_.scratch_dir, ec);
    (void)supervisor_.initialize();
  }

  void run_headless(uint64_t ticks) {
    const unsigned pinned = pin_current_thread(cfg_.hil_core, /*high_priority=*/true);
    std::cerr << "HIL_CORE=" << pinned << "\n";
    for (uint64_t i = 0; i < ticks; ++i) {
      step_hil_tick(i + 1);
    }
  }

  int run_server() {
    ignore_sigpipe_once();

#if defined(_WIN32)
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
      std::cerr << "Error: WSAStartup failed\n";
      return 1;
    }
#endif

    SocketFd listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd == kInvalidSocket) {
      std::cerr << "Error: failed to create socket\n";
#if defined(_WIN32)
      WSACleanup();
#endif
      return 1;
    }

    int opt = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR,
                 reinterpret_cast<const char *>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // strictly 127.0.0.1
    addr.sin_port = htons(cfg_.port);

    if (::bind(listen_fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) !=
        0) {
      std::cerr << "Error: bind(127.0.0.1:" << cfg_.port << ") failed\n";
      close_socket(listen_fd);
#if defined(_WIN32)
      WSACleanup();
#endif
      return 1;
    }

    socklen_t alen = sizeof(addr);
    if (::getsockname(listen_fd, reinterpret_cast<sockaddr *>(&addr), &alen) ==
        0) {
      cfg_.port = ntohs(addr.sin_port);
    }

    if (::listen(listen_fd, 32) != 0) {
      std::cerr << "Error: listen() failed\n";
      close_socket(listen_fd);
#if defined(_WIN32)
      WSACleanup();
#endif
      return 1;
    }

    (void)set_nonblocking(listen_fd);
    std::cout << "LISTENING http://127.0.0.1:" << cfg_.port << "\n"
              << std::flush;

    std::thread hil_thread([this]() { hil_loop(); });
    std::thread churn_thread([this]() { chaos_churn_loop(); });
    std::thread io_thread([this]() { chaos_io_loop(); });

    struct ClientEntry {
      std::atomic<bool> done{false};
      std::thread thread;
    };
    std::vector<std::unique_ptr<ClientEntry>> clients;
    auto reap_finished = [&clients]() {
      for (auto it = clients.begin(); it != clients.end();) {
        if ((*it)->done.load(std::memory_order_acquire)) {
          if ((*it)->thread.joinable())
            (*it)->thread.join();
          it = clients.erase(it);
        } else {
          ++it;
        }
      }
    };
    while (!g_stop_requested.load(std::memory_order_acquire)) {
      reap_finished();
      sockaddr_in caddr{};
      socklen_t clen = sizeof(caddr);
      SocketFd client =
          ::accept(listen_fd, reinterpret_cast<sockaddr *>(&caddr), &clen);
      if (client == kInvalidSocket) {
        if (last_err_is_would_block() || last_err_is_interrupted()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
          continue;
        }
        continue;
      }
      if (clients.size() >= 64) {
        send_http_response(client, 503, "Service Unavailable",
                           "application/json",
                           R"({"error":"server_saturated"})");
        close_socket(client);
        continue;
      }
      auto entry = std::make_unique<ClientEntry>();
      ClientEntry *raw = entry.get();
      entry->thread = std::thread([this, client, raw]() {
        handle_client(client);
        raw->done.store(true, std::memory_order_release);
      });
      clients.push_back(std::move(entry));
    }

    close_socket(listen_fd);
    for (auto &c : clients) {
      if (c->thread.joinable())
        c->thread.join();
    }
    if (hil_thread.joinable())
      hil_thread.join();
    if (churn_thread.joinable())
      churn_thread.join();
    if (io_thread.joinable())
      io_thread.join();

#if defined(_WIN32)
    WSACleanup();
#endif
    return 0;
  }

private:
  // -------------------------------------------------------------------------
  // 1 kHz HIL Control Loop (Octulip Zero-Alloc vs Honest Ghost Baseline)
  // -------------------------------------------------------------------------
  void hil_loop() {
    const unsigned pinned = pin_current_thread(cfg_.hil_core, /*high_priority=*/true);
    std::cerr << "HIL_CORE=" << pinned << "\n";
    uint64_t tick = 0;
    auto next_tick = std::chrono::steady_clock::now();
    while (!g_stop_requested.load(std::memory_order_acquire)) {
      next_tick += std::chrono::milliseconds(1);
      ++tick;
      step_hil_tick(tick);
      if ((tick & 31ULL) == 0ULL) {
        (void)recorder_.drain_to_cold(32);
      }
      const auto now = std::chrono::steady_clock::now();
      if (next_tick > now) {
        std::this_thread::sleep_until(next_tick);
      } else if (now - next_tick > std::chrono::milliseconds(10)) {
        next_tick = now;
      }
    }
  }

  void step_hil_tick(uint64_t tick) {
    const double t = static_cast<double>(tick) * 0.001;
    const bool wind = wind_impulse_.load(std::memory_order_relaxed);
    const bool churn = heap_churn_.load(std::memory_order_relaxed);
    const bool io_sat = io_saturation_.load(std::memory_order_relaxed);

    const double wind_fx = wind ? 0.35 * std::sin(t * 7.3) : 0.0;
    const double wind_fy = wind ? 0.28 * std::cos(t * 5.1) : 0.0;
    const double ref_x = 2.0 * std::sin(t * 0.8);
    const double ref_y = 1.0 * std::sin(t * 1.6);
    const double ref_z = 1.5 + 0.2 * std::cos(t * 0.6);
    const double pose_x = ref_x + wind_fx * 0.08;
    const double pose_y = ref_y + wind_fy * 0.08;
    const double pose_z = ref_z;
    const float speed_mps = static_cast<float>(
        std::hypot(1.6 * std::cos(t * 0.8), 1.6 * std::cos(t * 1.6)));
    const uint32_t q3_mask = static_cast<uint32_t>(tick & 7ULL);

    double oct_x = pose_x;
    double oct_y = pose_y;
    double oct_z = pose_z;
    double oct_lat_ns = 0.0;

    double gh_x = pose_x;
    double gh_y = pose_y;
    double gh_z = pose_z;
    double gh_lat_ns = 0.0;

    // --- Octulip Stack: SpscTulipSupervisor (0-CAS) + FlightRecorder ---
    // Single steady_clock pair (no inner clock call); identical functional work
    // to Ghost Baseline.
    auto run_octulip = [&]() {
      const auto oct_t0 = std::chrono::steady_clock::now();
      octulip::core::BankPayload *feed = supervisor_.grant_feed_slot(0);
      if (feed) {
        FlightPosePayload pose{};
        pose.pos_x = static_cast<float>(pose_x);
        pose.pos_y = static_cast<float>(pose_y);
        pose.pos_z = static_cast<float>(pose_z);
        pose.q3_edge_mask = q3_mask;
        pose.speed_mps = speed_mps;
        pose.latency_ns = static_cast<float>(prev_oct_lat_ns_);
        std::memcpy(feed->data, &pose, sizeof(pose));
        (void)supervisor_.commit_feed(0, sizeof(pose));
      }
      octulip::core::BankPayload *grain = supervisor_.grant_grain_slot(0);
      if (grain) {
        FlightPosePayload pose{};
        std::memcpy(&pose, grain->data, sizeof(pose));
        oct_x = static_cast<double>(pose.pos_x);
        oct_y = static_cast<double>(pose.pos_y);
        oct_z = static_cast<double>(pose.pos_z);
        TelemetrySample sample{};
        sample.rdtscp = tick * 1000000ULL;
        sample.sequence_id = tick;
        sample.epoch_id = 1u;
        sample.mission_id = 1u;
        sample.channel_id = 0u;
        sample.reserved = kPayloadSchemaFlightPose;
        if (recorder_.shield_active()) {
          sample.flags = static_cast<uint16_t>(SampleFlags::ShieldActive);
        }
        std::memcpy(sample.payload, &pose, sizeof(pose));
        (void)recorder_.record(sample);
        (void)supervisor_.commit_grain(0);
      }
      if (octulip::core::BankPayload *hv = supervisor_.grant_harvest_slot(0)) {
        (void)hv;
        (void)supervisor_.release_harvest_slot(0);
      }
      const auto oct_t1 = std::chrono::steady_clock::now();
      oct_lat_ns = static_cast<double>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(oct_t1 - oct_t0)
              .count());
    };

    // --- Honest Ghost Baseline: std::mutex + standard heap message buffer ---
    // ZERO artificial sleeps, throttles, churn-inflated allocations, or
    // mismatched wind multipliers; identical FlightPosePayload + 64B
    // TelemetrySample work as Octulip.
    auto run_ghost = [&]() {
      const auto gh_t0 = std::chrono::steady_clock::now();
      {
        std::lock_guard<std::mutex> lock(ghost_mutex_);
        std::vector<std::byte> msg(sizeof(FlightPosePayload));
        FlightPosePayload tx_pose{};
        tx_pose.pos_x = static_cast<float>(pose_x);
        tx_pose.pos_y = static_cast<float>(pose_y);
        tx_pose.pos_z = static_cast<float>(pose_z);
        tx_pose.q3_edge_mask = q3_mask;
        tx_pose.speed_mps = speed_mps;
        tx_pose.latency_ns = static_cast<float>(prev_ghost_lat_ns_);
        std::memcpy(msg.data(), &tx_pose, sizeof(tx_pose));

        FlightPosePayload rx_pose{};
        std::memcpy(&rx_pose, msg.data(), sizeof(rx_pose));
        gh_x = static_cast<double>(rx_pose.pos_x);
        gh_y = static_cast<double>(rx_pose.pos_y);
        gh_z = static_cast<double>(rx_pose.pos_z);

        TelemetrySample sample{};
        sample.rdtscp = tick * 1000000ULL;
        sample.sequence_id = tick;
        sample.epoch_id = 1u;
        sample.mission_id = 1u;
        sample.channel_id = 0u;
        sample.reserved = kPayloadSchemaFlightPose;
        std::memcpy(sample.payload, &rx_pose, sizeof(rx_pose));
        ghost_ring_[ghost_ring_head_] = sample;
        ghost_ring_head_ = (ghost_ring_head_ + 1u) & (kGhostRingSize - 1u);
        if (ghost_ring_count_ < kGhostRingSize) {
          ++ghost_ring_count_;
        }
      }
      const auto gh_t1 = std::chrono::steady_clock::now();
      gh_lat_ns = static_cast<double>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(gh_t1 - gh_t0)
              .count());
    };

    // Alternate execution order every tick to eliminate sleep_until()
    // first-wake P-state and cache-warming bias.
    if ((tick & 1ULL) == 0ULL) {
      run_octulip();
      run_ghost();
    } else {
      run_ghost();
      run_octulip();
    }

    if (oct_lat_ns > kDeadlineNs) {
      ++oct_missed_;
    }
    if (gh_lat_ns > kDeadlineNs) {
      ++ghost_missed_;
    }

    oct_lat_ring_[(tick - 1ULL) & (kLatRingSize - 1)] = oct_lat_ns;
    const double dev_cm =
        std::hypot((gh_x - oct_x), (gh_y - oct_y)) * 100.0;

    // Update published snapshot at ~50 Hz or on early ticks
    if (tick <= 5 || (tick % 20 == 0)) {
      std::array<double, kLatRingSize> sorted = oct_lat_ring_;
      const std::size_t n =
          static_cast<std::size_t>(std::min<uint64_t>(tick, kLatRingSize));
      std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(n));
      const double p50 = sorted[(n * 50) / 100];
      const double p99 = sorted[std::min(n - 1, (n * 99) / 100)];
      const double p999 = sorted[std::min(n - 1, (n * 999) / 1000)];
      const double max_ns = sorted[n - 1];
      const double jitter = std::abs(oct_lat_ns - prev_oct_lat_ns_);

      TelemetrySnapshot snap{};
      snap.tick = tick;
      snap.t_ms = static_cast<double>(tick);
      snap.oct_x = oct_x;
      snap.oct_y = oct_y;
      snap.oct_z = oct_z;
      snap.oct_roll = wind_fy * 0.25;
      snap.oct_pitch = -wind_fx * 0.25;
      snap.oct_yaw = t * 0.35;
      snap.oct_latency_ns = oct_lat_ns;
      snap.oct_p50_ns = p50;
      snap.oct_p99_ns = p99;
      snap.oct_p999_ns = p999;
      snap.oct_max_ns = max_ns;
      snap.oct_jitter_ns = jitter;
      snap.oct_missed = oct_missed_;
      snap.shield_active = recorder_.shield_active();

      snap.ghost_x = gh_x;
      snap.ghost_y = gh_y;
      snap.ghost_z = gh_z;
      snap.ghost_roll = wind_fy * 0.25;
      snap.ghost_pitch = -wind_fx * 0.25;
      snap.ghost_yaw = t * 0.35;
      snap.ghost_latency_ns = gh_lat_ns;
      snap.ghost_missed = ghost_missed_;

      snap.deviation_cm = dev_cm;
      snap.heap_churn = churn;
      snap.io_saturation = io_sat;
      snap.wind_impulse = wind;
      snap.crash_in_flight = crash_in_flight_.load(std::memory_order_acquire);
      snap.postmortem_ready = postmortem_ready_.load(std::memory_order_acquire);

      std::lock_guard<std::mutex> lock(state_mutex_);
      latest_snap_ = snap;
    }
    prev_oct_lat_ns_ = oct_lat_ns;
    prev_ghost_lat_ns_ = gh_lat_ns;
  }

  void chaos_churn_loop() {
    const unsigned hil_core = pick_nonzero_core(cfg_.hil_core);
    (void)pin_current_thread(pick_distinct_cold_core(hil_core), /*high_priority=*/false);
    while (!g_stop_requested.load(std::memory_order_acquire)) {
      if (!heap_churn_.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        continue;
      }
      // Realistic background allocator contention + cold-plane drain mirroring
      // Octulip's lock-free recorder_.drain_to_cold(32).
      std::vector<uint8_t> block(4096, 0xA5u);
      (void)block[0];
      {
        std::lock_guard<std::mutex> lock(ghost_mutex_);
        if (ghost_ring_count_ > 0) {
          std::vector<TelemetrySample> drained;
          drained.reserve(ghost_ring_count_);
          const std::size_t start =
              (ghost_ring_head_ + kGhostRingSize - ghost_ring_count_) &
              (kGhostRingSize - 1u);
          for (std::size_t i = 0; i < ghost_ring_count_; ++i) {
            drained.push_back(ghost_ring_[(start + i) & (kGhostRingSize - 1u)]);
          }
          ghost_ring_count_ = 0;
        }
      }
      std::this_thread::yield();
    }
  }

  void chaos_io_loop() {
    const unsigned hil_core = pick_nonzero_core(cfg_.hil_core);
    (void)pin_current_thread(pick_distinct_cold_core(hil_core), /*high_priority=*/false);
    const auto io_file = cfg_.scratch_dir / "chaos_io_sink.bin";
    std::array<char, 8192> buf{};
    buf.fill('O');
    while (!g_stop_requested.load(std::memory_order_acquire)) {
      if (!io_saturation_.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        continue;
      }
      std::ofstream out(io_file, std::ios::binary | std::ios::trunc);
      if (out) {
        out.write(buf.data(), static_cast<std::streamsize>(buf.size()));
        out.flush();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }

  // -------------------------------------------------------------------------
  // Chaos Command Dispatcher (Serialized Isolated Crash Worker)
  // -------------------------------------------------------------------------
  std::pair<int, std::string> handle_chaos_json(std::string_view json) {
    std::string target;
    if (!json_find_string(json, "target", target)) {
      return {400, R"({"ok":false,"error":"missing_target"})"};
    }
    bool enabled = true;
    (void)json_find_bool(json, "enabled", enabled);

    if (target == "heap_churn") {
      heap_churn_.store(enabled, std::memory_order_release);
      return {200, std::string(R"({"ok":true,"target":"heap_churn","enabled":)") +
                       (enabled ? "true}" : "false}")};
    }
    if (target == "io_saturation") {
      io_saturation_.store(enabled, std::memory_order_release);
      return {200,
              std::string(R"({"ok":true,"target":"io_saturation","enabled":)") +
                  (enabled ? "true}" : "false}")};
    }
    if (target == "wind_impulse") {
      wind_impulse_.store(enabled, std::memory_order_release);
      return {200,
              std::string(R"({"ok":true,"target":"wind_impulse","enabled":)") +
                  (enabled ? "true}" : "false}")};
    }
    if (target == "inject_sigsegv") {
      bool expected = false;
      if (!crash_in_flight_.compare_exchange_strong(
              expected, true, std::memory_order_acq_rel)) {
        return {409, R"({"ok":false,"status":"busy"})"};
      }
      const auto res = execute_isolated_crash_worker();
      crash_in_flight_.store(false, std::memory_order_release);
      return res;
    }
    return {400, R"({"ok":false,"error":"unknown_target"})"};
  }

  std::pair<int, std::string> execute_isolated_crash_worker() {
    const auto bin_path = cfg_.scratch_dir / "flight_dump.bin";
    const auto json_path = cfg_.scratch_dir / "postmortem.json";
    const auto mcap_path = cfg_.scratch_dir / "trace.mcap";
    const auto pftrace_path = cfg_.scratch_dir / "trace.pftrace";

    // Spawn isolated child process: exits via real SIGSEGV / VEH fault.
    const int worker_rc =
        spawn_and_wait(cfg_.self_exe, {"--crash-worker", bin_path.string()});
    if (worker_rc == 0) {
      return {500, R"({"ok":false,"status":"worker_did_not_fault"})"};
    }
    std::error_code bin_ec;
    if (!std::filesystem::exists(bin_path, bin_ec) || bin_ec) {
      return {500, R"({"ok":false,"status":"missing_dump_file"})"};
    }

    // Run offline reader (positional <flight_dump.bin>!).
    const int reader_rc = spawn_and_wait(
        cfg_.reader_bin,
        {bin_path.string(), "--out-json", json_path.string(), "--out-mcap",
         mcap_path.string(), "--out-pftrace", pftrace_path.string()});
    if (reader_rc != 0) {
      return {500, R"({"ok":false,"status":"reader_failed"})"};
    }

    bool ok = false;
    std::string summary = read_file_bytes(json_path, ok);
    if (!ok || summary.empty()) {
      return {500, R"({"ok":false,"status":"postmortem_read_failed"})"};
    }

    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      postmortem_json_ = std::move(summary);
      postmortem_ready_.store(true, std::memory_order_release);
    }
    return {200, R"({"ok":true,"status":"completed"})"};
  }

  // -------------------------------------------------------------------------
  // HTTP/1.1 & WebSocket Handler
  // -------------------------------------------------------------------------
  static void send_http_response(SocketFd fd, int status,
                                 std::string_view reason,
                                 std::string_view content_type,
                                 std::string_view body) {
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << status << " " << reason << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "X-Content-Type-Options: nosniff\r\n"
        << "Connection: close\r\n\r\n";
    const std::string h = hdr.str();
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    (void)send_all_deadline(fd, h.data(), h.size(), deadline);
    if (!body.empty()) {
      (void)send_all_deadline(fd, body.data(), body.size(), deadline);
    }
  }

  static bool header_contains_token(std::string_view req,
                                    std::string_view name,
                                    std::string_view expected_token) noexcept {
    std::size_t pos = 0;
    while (pos < req.size()) {
      const std::size_t eol = req.find("\r\n", pos);
      if (eol == std::string_view::npos)
        break;
      const std::string_view line = req.substr(pos, eol - pos);
      if (line.empty())
        break;
      const std::size_t colon = line.find(':');
      if (colon != std::string_view::npos &&
          ascii_iequals(line.substr(0, colon), name)) {
        const std::string_view val = trim_ows(line.substr(colon + 1));
        if (ascii_iequals(val, expected_token))
          return true;
      }
      pos = eol + 2;
    }
    return false;
  }

  static bool parse_content_length(std::string_view req,
                                   std::size_t &out_len) noexcept {
    out_len = 0;
    std::size_t pos = 0;
    while (pos < req.size()) {
      const std::size_t eol = req.find("\r\n", pos);
      if (eol == std::string_view::npos)
        break;
      const std::string_view line = req.substr(pos, eol - pos);
      if (line.empty())
        break;
      const std::size_t colon = line.find(':');
      if (colon != std::string_view::npos &&
          ascii_iequals(line.substr(0, colon), "content-length")) {
        const std::string_view val = trim_ows(line.substr(colon + 1));
        std::size_t parsed = 0;
        const auto [ptr, ec] =
            std::from_chars(val.data(), val.data() + val.size(), parsed);
        if (ec != std::errc{} || ptr != val.data() + val.size())
          return false;
        out_len = parsed;
        return true;
      }
      pos = eol + 2;
    }
    return true;
  }

  static bool has_traversal_chars(std::string_view path) noexcept {
    return path.find("..") != std::string_view::npos ||
           path.find('\\') != std::string_view::npos ||
           path.find('%') != std::string_view::npos;
  }

  void handle_client(SocketFd fd) {
    (void)set_nonblocking(fd);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::string req;
    req.reserve(4096);
    std::size_t hdr_end = std::string::npos;

    char buf[4096];
    while (req.size() < kMaxHeaderBytes) {
      const auto n = ::recv(fd, buf, sizeof(buf), 0);
      if (n > 0) {
        req.append(buf, static_cast<std::size_t>(n));
        hdr_end = req.find("\r\n\r\n");
        if (hdr_end != std::string::npos)
          break;
        continue;
      }
      if (n == 0) {
        close_socket(fd);
        return;
      }
      if (last_err_is_interrupted() || last_err_is_would_block()) {
        if (std::chrono::steady_clock::now() >= deadline) {
          close_socket(fd);
          return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
      close_socket(fd);
      return;
    }

    if (hdr_end == std::string::npos) {
      if (req.size() >= kMaxHeaderBytes) {
        send_http_response(fd, 413, "Payload Too Large", "application/json",
                           R"({"error":"header_too_large"})");
      } else {
        send_http_response(fd, 408, "Request Timeout", "application/json",
                           R"({"error":"header_timeout"})");
      }
      close_socket(fd);
      return;
    }

    const std::string_view headers(req.data(), hdr_end + 4);
    if (has_bare_cr_or_lf(headers)) {
      send_http_response(fd, 400, "Bad Request", "application/json",
                         R"({"error":"invalid_headers"})");
      close_socket(fd);
      return;
    }

    // Strict localhost Origin and Host validation.
    if (!ws_origin_allowed(headers) || !ws_host_allowed(headers)) {
      send_http_response(fd, 403, "Forbidden", "application/json",
                         R"({"error":"forbidden_origin_or_host"})");
      close_socket(fd);
      return;
    }

    // Parse request line.
    const std::size_t line_end = headers.find("\r\n");
    if (line_end == std::string_view::npos) {
      send_http_response(fd, 400, "Bad Request", "application/json",
                         R"({"error":"bad_request_line"})");
      close_socket(fd);
      return;
    }
    const std::string_view req_line = headers.substr(0, line_end);
    const std::size_t sp1 = req_line.find(' ');
    const std::size_t sp2 =
        (sp1 == std::string_view::npos) ? sp1 : req_line.find(' ', sp1 + 1);
    if (sp1 == std::string_view::npos || sp2 == std::string_view::npos) {
      send_http_response(fd, 400, "Bad Request", "application/json",
                         R"({"error":"bad_request_line"})");
      close_socket(fd);
      return;
    }
    const std::string_view method = req_line.substr(0, sp1);
    std::string_view target = req_line.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::size_t qpos = target.find('?');
    if (qpos != std::string_view::npos) {
      target = target.substr(0, qpos);
    }

    // WebSocket upgrade path (reuses octulip::net::ws_minimal).
    if (header_contains_token(headers, "upgrade", "websocket")) {
      std::string key;
      if (!ws_extract_handshake_key(headers, key)) {
        send_http_response(fd, 400, "Bad Request", "application/json",
                           R"({"error":"invalid_websocket_key"})");
        close_socket(fd);
        return;
      }
      key += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
      const auto hash = sha1_bytes(key);
      const std::string accept = base64_encode(hash.data(), hash.size());
      const std::string resp =
          "HTTP/1.1 101 Switching Protocols\r\n"
          "Upgrade: websocket\r\n"
          "Connection: Upgrade\r\n"
          "Sec-WebSocket-Accept: " +
          accept + "\r\n\r\n";
      if (send_all_deadline(fd, resp.data(), resp.size(), deadline)) {
        run_ws_session(fd);
      }
      close_socket(fd);
      return;
    }

    if (has_traversal_chars(target)) {
      send_http_response(fd, 400, "Bad Request", "application/json",
                         R"({"error":"invalid_path"})");
      close_socket(fd);
      return;
    }

    // Read request body when Content-Length is present.
    std::size_t content_len = 0;
    if (!parse_content_length(headers, content_len)) {
      send_http_response(fd, 400, "Bad Request", "application/json",
                         R"({"error":"invalid_content_length"})");
      close_socket(fd);
      return;
    }
    if (content_len > kMaxBodyBytes) {
      send_http_response(fd, 413, "Payload Too Large", "application/json",
                         R"({"error":"body_too_large"})");
      close_socket(fd);
      return;
    }

    std::string body = req.substr(hdr_end + 4);
    while (body.size() < content_len) {
      const auto n = ::recv(fd, buf, sizeof(buf), 0);
      if (n > 0) {
        body.append(buf, static_cast<std::size_t>(n));
        continue;
      }
      if (n == 0)
        break;
      if (last_err_is_interrupted() || last_err_is_would_block()) {
        if (std::chrono::steady_clock::now() >= deadline)
          break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
      break;
    }
    if (body.size() > content_len) {
      body.resize(content_len);
    }

    // Route endpoints.
    if (method == "POST" && target == "/api/chaos") {
      const auto [code, resp_body] = handle_chaos_json(body);
      const char *reason = (code == 200)   ? "OK"
                           : (code == 409) ? "Conflict"
                           : (code == 400) ? "Bad Request"
                                           : "Internal Server Error";
      send_http_response(fd, code, reason, "application/json", resp_body);
      close_socket(fd);
      return;
    }

    if (method == "GET" && target == "/api/postmortem") {
      std::string pm;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        pm = postmortem_json_;
      }
      send_http_response(fd, 200, "OK", "application/json", pm);
      close_socket(fd);
      return;
    }

    if (method == "GET" && target.rfind("/api/artifact/", 0) == 0) {
      serve_artifact(fd, target);
      close_socket(fd);
      return;
    }

    if (method == "GET") {
      serve_static_asset(fd, target);
      close_socket(fd);
      return;
    }

    send_http_response(fd, 404, "Not Found", "application/json",
                       R"({"error":"not_found"})");
    close_socket(fd);
  }

  void serve_static_asset(SocketFd fd, std::string_view target) {
    std::string_view filename;
    std::string_view mime;
    if (target == "/" || target == "/index.html") {
      filename = "index.html";
      mime = "text/html; charset=utf-8";
    } else if (target == "/styles.css") {
      filename = "styles.css";
      mime = "text/css; charset=utf-8";
    } else if (target == "/app.js") {
      filename = "app.js";
      mime = "application/javascript; charset=utf-8";
    } else if (target == "/oscilloscope.js") {
      filename = "oscilloscope.js";
      mime = "application/javascript; charset=utf-8";
    } else if (target == "/quadrotor_view.js") {
      filename = "quadrotor_view.js";
      mime = "application/javascript; charset=utf-8";
    } else {
      send_http_response(fd, 404, "Not Found", "application/json",
                         R"({"error":"not_found"})");
      return;
    }

    bool ok = false;
    const std::string data = read_file_bytes(cfg_.web_dir / filename, ok);
    if (!ok) {
      send_http_response(fd, 404, "Not Found", "application/json",
                         R"({"error":"asset_missing"})");
      return;
    }
    send_http_response(fd, 200, "OK", mime, data);
  }

  void serve_artifact(SocketFd fd, std::string_view target) {
    std::filesystem::path file;
    std::string_view mime = "application/octet-stream";
    if (target == "/api/artifact/mcap") {
      file = cfg_.scratch_dir / "trace.mcap";
    } else if (target == "/api/artifact/pftrace") {
      file = cfg_.scratch_dir / "trace.pftrace";
    } else if (target == "/api/artifact/bin") {
      file = cfg_.scratch_dir / "flight_dump.bin";
    } else if (target == "/api/artifact/layout") {
      file = cfg_.web_dir / "foxglove-layout.json";
      std::error_code layout_ec;
      if (!std::filesystem::exists(file, layout_ec)) {
        file = cfg_.web_dir.parent_path() / "foxglove-layout.json";
      }
      mime = "application/json";
    } else {
      send_http_response(fd, 404, "Not Found", "application/json",
                         R"({"error":"unknown_artifact"})");
      return;
    }

    bool ok = false;
    const std::string data = read_file_bytes(file, ok);
    if (!ok) {
      send_http_response(fd, 404, "Not Found", "application/json",
                         R"({"error":"artifact_not_ready"})");
      return;
    }
    send_http_response(fd, 200, "OK", mime, data);
  }

  static bool send_ws_text_frame(SocketFd fd, std::string_view text) {
    uint8_t hdr[10]{};
    std::size_t hlen = 0;
    hdr[0] = 0x81u; // FIN=1, Opcode=1 (text)
    if (text.size() < 126u) {
      hdr[1] = static_cast<uint8_t>(text.size());
      hlen = 2;
    } else if (text.size() <= 65535u) {
      hdr[1] = 126u;
      hdr[2] = static_cast<uint8_t>((text.size() >> 8) & 0xFFu);
      hdr[3] = static_cast<uint8_t>(text.size() & 0xFFu);
      hlen = 4;
    } else {
      hdr[1] = 127u;
      const uint64_t len64 = static_cast<uint64_t>(text.size());
      for (int i = 0; i < 8; ++i) {
        hdr[2 + i] = static_cast<uint8_t>((len64 >> ((7 - i) * 8)) & 0xFFu);
      }
      hlen = 10;
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    if (!send_all_deadline(fd, hdr, hlen, deadline))
      return false;
    return send_all_deadline(fd, text.data(), text.size(), deadline);
  }

  void run_ws_session(SocketFd fd) {
    auto last_send = std::chrono::steady_clock::now();
    std::vector<uint8_t> rx;
    rx.reserve(2048);

    while (!g_stop_requested.load(std::memory_order_acquire)) {
      // Drain any incoming masked client frames (chaos commands, ping, close).
      uint8_t tmp[1024];
      const auto n = ::recv(fd, reinterpret_cast<char *>(tmp), sizeof(tmp), 0);
      if (n > 0) {
        rx.insert(rx.end(), tmp, tmp + n);
        if (rx.size() > kMaxBodyBytes) {
          return;
        }
        if (!process_ws_frames(fd, rx)) {
          return;
        }
      } else if (n == 0) {
        return;
      } else if (!last_err_is_would_block() && !last_err_is_interrupted()) {
        return;
      }

      const auto now = std::chrono::steady_clock::now();
      if (now - last_send >= std::chrono::milliseconds(40)) {
        last_send = now;
        TelemetrySnapshot snap{};
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          snap = latest_snap_;
        }
        const std::string frame = format_telemetry_json(snap);
        if (!send_ws_text_frame(fd, frame)) {
          return;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }

  bool process_ws_frames(SocketFd fd, std::vector<uint8_t> &rx) {
    std::size_t off = 0;
    while (rx.size() - off >= 2) {
      const uint8_t b0 = rx[off];
      const uint8_t b1 = rx[off + 1];
      const uint8_t opcode = b0 & 0x0Fu;
      const bool masked = (b1 & 0x80u) != 0;
      uint64_t plen = b1 & 0x7Fu;
      std::size_t hdr_len = 2;
      if (plen == 126u) {
        if (rx.size() - off < 4)
          break;
        plen = (static_cast<uint64_t>(rx[off + 2]) << 8) | rx[off + 3];
        hdr_len = 4;
      } else if (plen == 127u) {
        if (rx.size() - off < 10)
          break;
        plen = 0;
        for (int i = 0; i < 8; ++i) {
          plen = (plen << 8) | rx[off + 2 + i];
        }
        hdr_len = 10;
      }
      if (plen > kMaxBodyBytes)
        return false;
      const std::size_t mask_len = masked ? 4 : 0;
      if (rx.size() - off < hdr_len + mask_len + plen)
        break;
      std::string payload;
      payload.resize(static_cast<std::size_t>(plen));
      for (std::size_t i = 0; i < payload.size(); ++i) {
        const uint8_t byte = rx[off + hdr_len + mask_len + i];
        payload[i] = static_cast<char>(
            masked ? (byte ^ rx[off + hdr_len + (i & 3u)]) : byte);
      }
      off += hdr_len + mask_len + static_cast<std::size_t>(plen);

      if (opcode == 0x8u) {
        return false; // close
      }
      if (opcode == 0x9u) {
        uint8_t pong[2] = {0x8Au, 0x00u};
        (void)send_all_deadline(fd, pong, 2, std::chrono::milliseconds(100));
        continue;
      }
      if (opcode == 0x1u) {
        const auto [code, reply] = handle_chaos_json(payload);
        (void)code;
        if (!send_ws_text_frame(fd, reply))
          return false;
      }
    }
    if (off > 0) {
      rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(off));
    }
    return true;
  }

  static constexpr std::size_t kLatRingSize = 512;
  static constexpr std::size_t kGhostRingSize = 4096;
  ServerConfig cfg_;
  octulip::supervisor::SpscTulipSupervisor supervisor_;
  FlightRecorder<4096, 4096, 16, 50, 16> recorder_;

  std::mutex ghost_mutex_;
  std::array<TelemetrySample, kGhostRingSize> ghost_ring_{};
  std::size_t ghost_ring_head_{0};
  std::size_t ghost_ring_count_{0};
  std::mutex state_mutex_;
  TelemetrySnapshot latest_snap_{};
  std::string postmortem_json_{R"({"status":"NONE"})"};

  std::array<double, kLatRingSize> oct_lat_ring_{};
  double prev_oct_lat_ns_{0.0};
  double prev_ghost_lat_ns_{0.0};
  uint64_t oct_missed_{0};
  uint64_t ghost_missed_{0};

  std::atomic<bool> heap_churn_{false};
  std::atomic<bool> io_saturation_{false};
  std::atomic<bool> wind_impulse_{false};
  std::atomic<bool> crash_in_flight_{false};
  std::atomic<bool> postmortem_ready_{false};
};

void print_usage(const char *prog) {
  std::cout << "Usage: " << prog << " [options]\n"
            << "  --port <N>               TCP port on 127.0.0.1 (default 8787)\n"
            << "  --web-dir <path>         Directory serving console assets\n"
            << "  --scratch-dir <path>     Directory for crash dumps/artifacts\n"
            << "  --reader-bin <path>      Path to octulip_flight_dump_reader\n"
            << "  --headless-ticks <N>     Run N HIL ticks and exit 0\n"
            << "  --hil-core <N>           Non-zero CPU core for HIL loop (default 2)\n"
            << "  --crash-worker <path>    Internal isolated SIGSEGV worker\n";
}

} // namespace

int main(int argc, char **argv) {
  ServerConfig cfg;
  cfg.self_exe = (argc > 0 && argv[0]) ? argv[0] : "octulip_flight_console";
  std::string crash_worker_dump;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    auto require_value = [&](std::string &out) -> bool {
      if (i + 1 >= argc)
        return false;
      out = argv[++i];
      return true;
    };
    if (arg == "-h" || arg == "--help") {
      print_usage(cfg.self_exe.c_str());
      return 0;
    } else if (arg == "--crash-worker") {
      if (!require_value(crash_worker_dump)) {
        std::cerr << "Error: missing value for --crash-worker\n";
        return 1;
      }
      return run_crash_worker(crash_worker_dump);
    } else if (arg == "--port") {
      std::string val;
      if (!require_value(val)) {
        std::cerr << "Error: missing value for --port\n";
        return 1;
      }
      uint32_t port = 0;
      const auto [ptr, ec] =
          std::from_chars(val.data(), val.data() + val.size(), port);
      if (ec != std::errc{} || ptr != val.data() + val.size() || port > 65535u) {
        std::cerr << "Error: invalid --port value\n";
        return 1;
      }
      cfg.port = static_cast<uint16_t>(port);
    } else if (arg == "--web-dir") {
      std::string val;
      if (!require_value(val)) {
        std::cerr << "Error: missing value for --web-dir\n";
        return 1;
      }
      cfg.web_dir = val;
    } else if (arg == "--scratch-dir") {
      std::string val;
      if (!require_value(val)) {
        std::cerr << "Error: missing value for --scratch-dir\n";
        return 1;
      }
      cfg.scratch_dir = val;
    } else if (arg == "--reader-bin") {
      if (!require_value(cfg.reader_bin)) {
        std::cerr << "Error: missing value for --reader-bin\n";
        return 1;
      }
    } else if (arg == "--headless-ticks") {
      std::string val;
      if (!require_value(val)) {
        std::cerr << "Error: missing value for --headless-ticks\n";
        return 1;
      }
      uint64_t ticks = 0;
      const auto [ptr, ec] =
          std::from_chars(val.data(), val.data() + val.size(), ticks);
      if (ec != std::errc{} || ptr != val.data() + val.size()) {
        std::cerr << "Error: invalid --headless-ticks value\n";
        return 1;
      }
      cfg.headless_ticks = ticks;
    } else if (arg == "--hil-core") {
      std::string val;
      if (!require_value(val)) {
        std::cerr << "Error: missing value for --hil-core\n";
        return 1;
      }
      unsigned core = 0;
      const auto [ptr, ec] =
          std::from_chars(val.data(), val.data() + val.size(), core);
      if (ec != std::errc{} || ptr != val.data() + val.size()) {
        std::cerr << "Error: invalid --hil-core value\n";
        return 1;
      }
      cfg.hil_core = core;
    } else {
      std::cerr << "Error: unknown argument: " << arg << "\n";
      return 1;
    }
  }

  std::signal(SIGINT, handle_shutdown_signal);
  std::signal(SIGTERM, handle_shutdown_signal);

  const uint64_t headless_ticks = cfg.headless_ticks;
  FlightConsoleServer server(std::move(cfg));
  if (headless_ticks > 0) {
    server.run_headless(headless_ticks);
    return 0;
  }
  return server.run_server();
}
