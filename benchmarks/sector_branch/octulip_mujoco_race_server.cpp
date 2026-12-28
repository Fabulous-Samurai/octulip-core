// ============================================================================
// benchmarks/sector_branch/octulip_mujoco_race_server.cpp — Octulip v2.4.0
// Pure C++26 + MuJoCo 4.1.0 (3x independent mjData) Autonomous Slalom Race Server
//
// Compares 3 real C++ memory/IPC stacks driving identical Skydio X2 quadrotors
// with the exact same SE(3) geometric controller on a 6-gate 3D figure-8 course:
//   Stack 0 (Cyan)  : Octulip Core v2.4 (PinnedMemoryArena + OctahedralMemorySupervisor
//                     16 KB zero-copy PetalSwap + lock-free 64B SpscRing)
//   Stack 1 (Amber) : Industry Standard (mimalloc v3.7.2 + 16 KB memcpy +
//                     moodycamel::ConcurrentQueue + async consumer)
//   Stack 2 (Red)   : Legacy C++ (std::malloc/free + 16 KB memcpy + std::mutex
//                     shared queue + concurrent fragmenting logger thread)
//
// Zero fake speed multipliers: real RDTSCP+LFENCE latency exceeding the tight
// inner-loop handoff budget triggers honest Zero-Order Hold (u_k = u_{k-1}).
// Streams 368-byte binary RaceTelemetryFrame (FNV-1a64 verified) at 60 Hz over
// ws://127.0.0.1:9001 and accepts single-byte WS commands: 'G', 'S', 'R'.
// ============================================================================

#include <mujoco/mujoco.h>
#include <mimalloc.h>
#include <concurrentqueue.h>

#include "backend/memory_os.hpp"
#include "supervisor/memory_supervisor.hpp"
#include "include/telemetry/seqlock.hpp"

#if __has_include("octulip/ext/flight_recorder.hpp") && __has_include("octulip/ext/crash_dumper.hpp")
#include "octulip/ext/flight_recorder.hpp"
#include "octulip/ext/crash_dumper.hpp"
#define OCTULIP_RACE_HAS_FLIGHT_RECORDER 1
#else
#define OCTULIP_RACE_HAS_FLIGHT_RECORDER 0
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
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
#include <mmsystem.h>
#include <intrin.h>
using SocketFd = SOCKET;
static constexpr SocketFd kInvalidSocket = INVALID_SOCKET;
static inline void close_socket(SocketFd fd) { closesocket(fd); }
static inline bool set_nonblocking(SocketFd fd) {
    u_long mode = 1;
    return ioctlsocket(fd, FIONBIO, &mode) == 0;
}
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__x86_64__) || defined(_M_X64)
#include <x86intrin.h>
#endif
using SocketFd = int;
static constexpr SocketFd kInvalidSocket = -1;
static inline void close_socket(SocketFd fd) { ::close(fd); }
static inline bool set_nonblocking(SocketFd fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    return (flags >= 0) && (::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0);
}
#endif

namespace {

// ============================================================================
// 1. Hardware Cycle Timer Calibration (x86-64 RDTSCP+LFENCE / ARM64 CNTVCT / fallback)
// ============================================================================
inline uint64_t rdtscp_ordered() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    unsigned int aux = 0;
    uint64_t t = __rdtscp(&aux);
    _mm_lfence();
    return t;
#elif defined(__aarch64__) || defined(_M_ARM64)
    uint64_t val = 0;
    asm volatile("isb; mrs %0, cntvct_el0" : "=r"(val) :: "memory");
    return val;
#else
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

double calibrate_ns_per_cycle() {
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    const uint64_t c0 = rdtscp_ordered();
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    const uint64_t c1 = rdtscp_ordered();
    const auto t1 = Clock::now();
    const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    const double cyc = static_cast<double>(c1 - c0);
    return (cyc > 1000.0) ? (ns / cyc) : 0.35;
}

inline uint64_t fnv1a64(const void* data, std::size_t len) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = 0xcbf29ce484222325ULL;
    for (std::size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 0x100000001b3ULL;
    }
    return h;
}

// ============================================================================
// 2. Binary Streaming Contract (368-byte alignas(8) POD + FNV-1a64)
// ============================================================================
struct alignas(8) DroneRaceState {
    float    pos[3];                 //  0..11  MuJoCo (X, Y, Z)
    float    quat[4];                // 12..27  MuJoCo (qw, qx, qy, qz)
    float    rotor_rpm[4];           // 28..43  normalized thrust 0..1
    float    p50_ns;                 // 44..47
    float    p999_ns;                // 48..51
    float    max_ns;                 // 52..55
    float    cross_track_err_cm;     // 56..59
    float    rms_err_cm;             // 60..63
    float    last_lat_ns;            // 64..67
    uint32_t missed_deadlines;       // 68..71
    uint32_t gates_passed;           // 72..75
    uint32_t dropped_telemetry;      // 76..79
    uint32_t stale_hold_active;      // 80..83  (1 when ZOH holding u_{k-1})
    uint32_t lap_count;              // 84..87
    uint64_t memcpy_bytes_per_sec;   // 88..95
    uint64_t heap_allocs_per_sec;    // 96..103
    float    speed_mps;              // 104..107
    uint32_t _pad;                   // 108..111
};
static_assert(sizeof(DroneRaceState) == 112, "DroneRaceState must be 112 bytes");

struct alignas(8) RaceTelemetryFrame {
    uint32_t       magic;                 // 0x4F435452 ('OCTR')
    uint32_t       version;               // 1
    double         sim_time;              // 8..15
    uint32_t       active_q3_edge_mask;   // 16..19 (12-bit Q3 hypercube mask)
    uint32_t       flags;                 // 20..23 (bit0=gust, bit1=burst)
    DroneRaceState drones[3];             // 24..359 (0=Octulip, 1=Industry, 2=Legacy)
    uint64_t       fnv1a64_digest;        // 360..367
};
static_assert(sizeof(RaceTelemetryFrame) == 368, "RaceTelemetryFrame must be 368 bytes");

// ============================================================================
// 3. Octulip 64B Lock-Free SPSC Ring (Hot -> Cold telemetry handoff)
// ============================================================================
struct alignas(64) TelemetryPacket64 {
    uint64_t seq;
    uint64_t ts_cyc;
    float    pos[3];
    float    err_cm;
    double   lat_ns;
    uint64_t hash;
    uint64_t pad[2];
};
static_assert(sizeof(TelemetryPacket64) == 64);

template <std::size_t Cap = 1024>
class SpscRing64 {
    static_assert((Cap & (Cap - 1)) == 0);
    alignas(64) std::array<TelemetryPacket64, Cap> buf_{};
    alignas(64) std::atomic<uint64_t> head_{0};
    alignas(64) std::atomic<uint64_t> tail_{0};
public:
    bool try_push(const TelemetryPacket64& p) noexcept {
        const uint64_t h = head_.load(std::memory_order_relaxed);
        const uint64_t t = tail_.load(std::memory_order_acquire);
        if (h - t >= Cap) return false;
        buf_[h & (Cap - 1)] = p;
        head_.store(h + 1, std::memory_order_release);
        return true;
    }
    bool try_pop(TelemetryPacket64& out) noexcept {
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        const uint64_t h = head_.load(std::memory_order_acquire);
        if (t == h) return false;
        out = buf_[t & (Cap - 1)];
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }
};

// ============================================================================
// 4. Rolling Latency Percentile Tracker (Zero-alloc fixed ring)
// ============================================================================
struct LatencyWindow {
    static constexpr std::size_t kCap = 512;
    std::array<float, kCap> ring{};
    std::array<float, kCap> scratch{};
    std::size_t head{0};
    std::size_t count{0};
    float max_val{0.0f};
    float p50{0.0f};
    float p999{0.0f};

    void reset() noexcept {
        head = 0; count = 0; max_val = 0.0f; p50 = 0.0f; p999 = 0.0f;
    }
    void push(float ns) noexcept {
        ring[head] = ns;
        head = (head + 1) & (kCap - 1);
        if (count < kCap) ++count;
        if (ns > max_val) max_val = ns;
    }
    void compute() noexcept {
        if (count == 0) return;
        std::memcpy(scratch.data(), ring.data(), count * sizeof(float));
        std::sort(scratch.begin(), scratch.begin() + static_cast<std::ptrdiff_t>(count));
        p50  = scratch[count / 2];
        p999 = scratch[(count * 999) / 1000];
    }
};

// ============================================================================
// 5. 6-Gate 3D Figure-8 Slalom Reference Trajectory & Identical SE(3) Controller
// ============================================================================
static constexpr double kPi = 3.14159265358979323846;
static constexpr double kCourseA = 6.2;   // X half-span (m)
static constexpr double kCourseB = 3.2;   // Y half-span (m)
static constexpr double kCourseZ0 = 1.45; // Mean altitude (m)
static constexpr double kCourseAz = 0.45; // Altitude modulation (m)
static constexpr double kCourseOmega = 0.72; // rad/s (~8.7 s per full 6-gate racing lap, ~5.5 m/s)
static constexpr int    kGateCount = 6;

struct RefState {
    double pos[3];
    double vel[3];
    double acc[3];
    double yaw;
};

inline RefState eval_slalom_ref(double theta) noexcept {
    const double w = kCourseOmega;
    const double w2 = w * w;
    const double s1 = std::sin(theta);
    const double c1 = std::cos(theta);
    const double s2 = std::sin(2.0 * theta);
    const double c2 = std::cos(2.0 * theta);
    const double sz = std::sin(theta + 0.65);
    const double cz = std::cos(theta + 0.65);

    RefState r{};
    r.pos[0] = kCourseA * s1;
    r.pos[1] = kCourseB * s2;
    r.pos[2] = kCourseZ0 + kCourseAz * sz;

    r.vel[0] = kCourseA * w * c1;
    r.vel[1] = 2.0 * kCourseB * w * c2;
    r.vel[2] = kCourseAz * w * cz;

    r.acc[0] = -kCourseA * w2 * s1;
    r.acc[1] = -4.0 * kCourseB * w2 * s2;
    r.acc[2] = -kCourseAz * w2 * sz;

    r.yaw = std::atan2(r.vel[1], r.vel[0]);
    return r;
}

// Unified 4-Scenario Trajectory Generator (0=SLALOM, 1=DELIVERY, 2=STORM, 3=SPIRAL)
inline RefState eval_scenario_ref(int scenario, double t, bool& carrying_payload) noexcept {
    carrying_payload = false;
    if (scenario == 0) {
        return eval_slalom_ref(t * kCourseOmega);
    }

    // Scenario 1: Autonomous Package Delivery (Depot A (-5.6,-2.2,0.55) <-> Drop Pad B (+5.6,+2.2,0.55))
    // 12.0s cycle: 0..4.5s Loaded Transit A->B, 4.5..6.0s Precision Hover & Drop at B,
    //              6.0..10.5s Unloaded Return B->A, 10.5..12.0s Reload Hover at A
    if (scenario == 1) {
        constexpr double T_CYCLE = 12.0;
        const double tc = std::fmod(t, T_CYCLE);
        constexpr double ax = -5.6, ay = -2.2, bx = 5.6, by = 2.2;
        constexpr double z_pad = 0.58, z_arc = 1.95;

        auto smooth_leg = [&](double u, double dur, double x0, double y0, double x1, double y1) -> RefState {
            // Minimum-jerk quintic polynomial s(u) = 10u^3 - 15u^4 + 6u^5
            const double u2 = u * u, u3 = u2 * u, u4 = u3 * u, u5 = u4 * u;
            const double s  = 10.0*u3 - 15.0*u4 + 6.0*u5;
            const double ds = (30.0*u2 - 60.0*u3 + 30.0*u4) / dur;
            const double dds = (60.0*u - 180.0*u2 + 120.0*u3) / (dur * dur);
            const double sz = std::sin(kPi * s);
            const double cz = std::cos(kPi * s);

            RefState r{};
            r.pos[0] = x0 + (x1 - x0) * s;
            r.pos[1] = y0 + (y1 - y0) * s;
            r.pos[2] = z_pad + z_arc * sz;
            r.vel[0] = (x1 - x0) * ds;
            r.vel[1] = (y1 - y0) * ds;
            r.vel[2] = z_arc * kPi * cz * ds;
            r.acc[0] = (x1 - x0) * dds;
            r.acc[1] = (y1 - y0) * dds;
            r.acc[2] = z_arc * (kPi * cz * dds - kPi * kPi * sz * ds * ds);
            r.yaw = std::atan2(y1 - y0, x1 - x0);
            return r;
        };

        if (tc < 4.5) {
            carrying_payload = true;
            return smooth_leg(tc / 4.5, 4.5, ax, ay, bx, by);
        } else if (tc < 6.0) {
            carrying_payload = (tc < 5.15); // Step payload release mid-hover at Pad B!
            RefState r{};
            r.pos[0] = bx; r.pos[1] = by; r.pos[2] = z_pad;
            r.yaw = std::atan2(by - ay, bx - ax);
            return r;
        } else if (tc < 10.5) {
            return smooth_leg((tc - 6.0) / 4.5, 4.5, bx, by, ax, ay);
        } else {
            RefState r{};
            r.pos[0] = ax; r.pos[1] = ay; r.pos[2] = z_pad;
            r.yaw = std::atan2(ay - by, ax - bx);
            return r;
        }
    }

    // Scenario 2: Severe Weather / Turbulent Shear Patrol (Elevated Oval under Continuous Storm Gusts)
    if (scenario == 2) {
        constexpr double w = 0.62;
        const double th = t * w;
        const double s = std::sin(th), c = std::cos(th);
        RefState r{};
        r.pos[0] = 5.4 * c;
        r.pos[1] = 3.0 * s;
        r.pos[2] = 1.95 + 0.35 * std::sin(2.0 * th);
        r.vel[0] = -5.4 * w * s;
        r.vel[1] =  3.0 * w * c;
        r.vel[2] =  0.70 * w * std::cos(2.0 * th);
        r.acc[0] = -5.4 * w * w * c;
        r.acc[1] = -3.0 * w * w * s;
        r.acc[2] = -1.40 * w * w * std::sin(2.0 * th);
        r.yaw = std::atan2(r.vel[1], r.vel[0]);
        return r;
    }

    // Scenario 3: Vertical Tower Helical Inspection (r = 3.6m, z = 0.75m .. 3.45m)
    constexpr double w = 0.78;
    constexpr double wz = 0.26;
    const double th = t * w;
    const double s = std::sin(th), c = std::cos(th);
    const double sz = std::sin(t * wz), cz = std::cos(t * wz);
    RefState r{};
    r.pos[0] = 3.6 * c;
    r.pos[1] = 3.6 * s;
    r.pos[2] = 2.10 + 1.35 * sz;
    r.vel[0] = -3.6 * w * s;
    r.vel[1] =  3.6 * w * c;
    r.vel[2] =  1.35 * wz * cz;
    r.acc[0] = -3.6 * w * w * c;
    r.acc[1] = -3.6 * w * w * s;
    r.acc[2] = -1.35 * wz * wz * sz;
    r.yaw = std::atan2(-r.pos[1], -r.pos[0]); // Nose points inward inspecting the central tower!
    return r;
}

inline void cross3(const double a[3], const double b[3], double out[3]) noexcept {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

inline double norm3(const double v[3]) noexcept {
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

inline void normalize3(double v[3]) noexcept {
    const double n = norm3(v);
    if (n > 1e-9) { v[0] /= n; v[1] /= n; v[2] /= n; }
}

// Identical SE(3) geometric cascaded position + attitude controller for ALL 3 stacks
// Uses exact Skydio X2 inertia/mass (1.325 kg) & x2.xml rotor mixer geometry.
void compute_se3_control(const mjData* d, const RefState& ref, double out_ctrl[4]) noexcept {
    constexpr double mass = 1.325;
    constexpr double g = 9.81;

    // Position & velocity errors
    const double ep[3] = {
        ref.pos[0] - d->qpos[0],
        ref.pos[1] - d->qpos[1],
        ref.pos[2] - d->qpos[2]
    };
    const double ev[3] = {
        ref.vel[0] - d->qvel[0],
        ref.vel[1] - d->qvel[1],
        ref.vel[2] - d->qvel[2]
    };

    // Outer-loop PD + feedforward acceleration + gravity compensation
    constexpr double kp_xy = 8.4, kd_xy = 4.8;
    constexpr double kp_z  = 9.6, kd_z  = 5.2;
    double ax = std::clamp(kp_xy * ep[0] + kd_xy * ev[0] + ref.acc[0], -12.5, 12.5);
    double ay = std::clamp(kp_xy * ep[1] + kd_xy * ev[1] + ref.acc[1], -12.5, 12.5);
    double az = std::clamp(kp_z  * ep[2] + kd_z  * ev[2] + ref.acc[2], -6.5, 10.5);

    double f_des[3] = { mass * ax, mass * ay, mass * (g + az) };
    if (f_des[2] < 2.0) f_des[2] = 2.0;

    // Current rotation matrix R (body->world) from MuJoCo quaternion (w,x,y,z)
    const double qw = d->qpos[3], qx = d->qpos[4], qy = d->qpos[5], qz = d->qpos[6];
    const double R[3][3] = {
        { 1.0 - 2.0*(qy*qy + qz*qz), 2.0*(qx*qy - qz*qw),       2.0*(qx*qz + qy*qw)       },
        { 2.0*(qx*qy + qz*qw),       1.0 - 2.0*(qx*qx + qz*qz), 2.0*(qy*qz - qx*qw)       },
        { 2.0*(qx*qz - qy*qw),       2.0*(qy*qz + qx*qw),       1.0 - 2.0*(qx*qx + qy*qy) }
    };

    // Total thrust projected onto current body +Z axis
    const double b3[3] = { R[0][2], R[1][2], R[2][2] };
    double T = f_des[0]*b3[0] + f_des[1]*b3[1] + f_des[2]*b3[2];
    T = std::clamp(T, 2.0, 44.0);

    // Construct desired rotation matrix R_des
    double b3d[3] = { f_des[0], f_des[1], f_des[2] };
    normalize3(b3d);
    const double b1c[3] = { std::cos(ref.yaw), std::sin(ref.yaw), 0.0 };
    double b2d[3];
    cross3(b3d, b1c, b2d);
    if (norm3(b2d) < 1e-6) {
        b2d[0] = 0.0; b2d[1] = 1.0; b2d[2] = 0.0;
    } else {
        normalize3(b2d);
    }
    double b1d[3];
    cross3(b2d, b3d, b1d);
    normalize3(b1d);

    const double Rd[3][3] = {
        { b1d[0], b2d[0], b3d[0] },
        { b1d[1], b2d[1], b3d[1] },
        { b1d[2], b2d[2], b3d[2] }
    };

    // SO(3) attitude error e_R = 0.5 * vee(Rd^T R - R^T Rd)
    double M[3][3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            M[i][j] = Rd[0][i]*R[0][j] + Rd[1][i]*R[1][j] + Rd[2][i]*R[2][j];
        }
    }
    const double eR[3] = {
        0.5 * (M[2][1] - M[1][2]),
        0.5 * (M[0][2] - M[2][0]),
        0.5 * (M[1][0] - M[0][1])
    };

    // Body angular rates (MuJoCo freejoint qvel[3..5] is already in body frame!)
    const double w_body[3] = { d->qvel[3], d->qvel[4], d->qvel[5] };

    constexpr double kR_xy = 2.60, kW_xy = 0.42;
    constexpr double kR_z  = 0.36, kW_z  = 0.10;
    const double tau_x = std::clamp(-kR_xy * eR[0] - kW_xy * w_body[0], -1.6, 1.6);
    const double tau_y = std::clamp(-kR_xy * eR[1] - kW_xy * w_body[1], -1.6, 1.6);
    const double tau_z = std::clamp(-kR_z  * eR[2] - kW_z  * w_body[2], -0.22, 0.22);

    // Exact Skydio X2 inverse mixer (x2.xml: dx=0.14, dy=0.18, k_yaw=0.0201)
    const double qT  = 0.25 * T;
    const double qTx = tau_x / (4.0 * 0.18);
    const double qTy = tau_y / (4.0 * 0.14);
    const double qTz = tau_z / (4.0 * 0.0201);

    out_ctrl[0] = std::clamp(qT - qTx + qTy - qTz, 0.0, 13.0);
    out_ctrl[1] = std::clamp(qT + qTx + qTy + qTz, 0.0, 13.0);
    out_ctrl[2] = std::clamp(qT + qTx - qTy - qTz, 0.0, 13.0);
    out_ctrl[3] = std::clamp(qT - qTx - qTy + qTz, 0.0, 13.0);
}

// ============================================================================
// 6. Real C++26 Memory / IPC Stacks (Octulip vs Industry vs Legacy)
// ============================================================================
static constexpr std::size_t kSlabBytes = 16384; // 16 KB sensor/state petal payload
static volatile uint64_t g_sink = 0;

struct alignas(64) SensorPayload16K {
    uint64_t seq;
    double   qpos[7];
    double   qvel[6];
    uint8_t  raw[kSlabBytes - 120];
};
static_assert(sizeof(SensorPayload16K) == kSlabBytes);

// Stack 0: Octulip Core v2.4 (PinnedMemoryArena + OctahedralMemorySupervisor + SpscRing64)
struct OctulipStack {
    octulip::backend::PinnedMemoryArena arena;
    octulip::supervisor::OctahedralMemorySupervisor supervisor;
    SpscRing64<1024> spsc;
    std::atomic<bool> running{true};
    std::thread cold_consumer;
    uint8_t pool_cursor{0};
    uint32_t last_q3_mask{0};
    uint64_t seq{0};

    bool init() {
        constexpr std::size_t kArenaBytes = 4ULL * 1024ULL * 1024ULL;
        if (!arena.allocate(kArenaBytes)) return false;
        if (!supervisor.initialize_in_arena(arena.data(), arena.size(), 16)) return false;
        cold_consumer = std::thread([this]() {
#if defined(_WIN32)
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
            TelemetryPacket64 pkt{};
            uint8_t cold_pool = 0;
            while (running.load(std::memory_order_relaxed)) {
                int drained = 0;
                // Cold-plane harvests & recycles completed petals off the hot path!
                for (uint8_t p = 0; p < 8; ++p) {
                    const uint8_t idx = static_cast<uint8_t>((cold_pool + p) & 7);
                    if (auto* harv = supervisor.grant_harvest_slot(idx)) {
                        g_sink = harv->header.sequence_id;
                        (void)supervisor.release_harvest_slot(idx);
                        ++drained;
                    }
                }
                cold_pool = static_cast<uint8_t>((cold_pool + 1) & 7);
                while (spsc.try_pop(pkt)) {
                    g_sink = pkt.hash;
                    ++drained;
                }
                if (drained == 0) std::this_thread::sleep_for(std::chrono::microseconds(150));
            }
        });
        return true;
    }

    ~OctulipStack() {
        running.store(false, std::memory_order_release);
        if (cold_consumer.joinable()) cold_consumer.join();
    }

    // Zero-copy 16KB PetalSwap + 64B SpscRing push (0 malloc, 0 memcpy on hot thread!)
    double step_handoff(const mjData* d, double err_cm, double ns_per_cyc, uint32_t& dropped_out) noexcept {
        const uint8_t pool = pool_cursor;
        pool_cursor = static_cast<uint8_t>((pool_cursor + 1) & 7);

        TelemetryPacket64 pkt{};
        pkt.seq = ++seq;
        pkt.pos[0] = static_cast<float>(d->qpos[0]);
        pkt.pos[1] = static_cast<float>(d->qpos[1]);
        pkt.pos[2] = static_cast<float>(d->qpos[2]);
        pkt.err_cm = static_cast<float>(err_cm);
        pkt.hash = seq * 0x100000001b3ULL;

        const uint64_t c0 = rdtscp_ordered();
        auto* feed = supervisor.grant_feed_slot(pool);
        if (feed) {
            feed->header.sequence_id = seq;
            supervisor.commit_feed(pool, kSlabBytes);
        }
        auto* grain = supervisor.grant_grain_slot(pool);
        if (grain) {
            g_sink = grain->header.sequence_id;
            supervisor.commit_grain(pool);
        }
        pkt.ts_cyc = c0;
        if (!spsc.try_push(pkt)) {
            ++dropped_out;
        }
        const uint64_t c1 = rdtscp_ordered();

        // Update 12-bit Q3 hypercube edge mask (3 incident edges on active vertex)
        const uint32_t e0 = (pool * 3u) % 12u;
        const uint32_t e1 = (e0 + 4u) % 12u;
        const uint32_t e2 = (e0 + 7u) % 12u;
        last_q3_mask = (1u << e0) | (1u << e1) | (1u << e2);

        return static_cast<double>(c1 - c0) * ns_per_cyc;
    }
};

// Stack 1: Industry Standard (mimalloc v3.7.2 + 16 KB memcpy + moodycamel::ConcurrentQueue)
struct IndustryStack {
    moodycamel::ConcurrentQueue<void*> queue{1024};
    SensorPayload16K staging{};
    std::atomic<bool> running{true};
    std::atomic<bool> burst_active{false};
    std::thread bg_consumer;
    uint64_t seq{0};

    void init() {
        std::memset(&staging, 0x3C, sizeof(staging));
        bg_consumer = std::thread([this]() {
            void* ptr = nullptr;
            uint64_t rng = 0x9E3779B97F4A7C15ULL;
            std::vector<void*> churn;
            churn.reserve(64);
            while (running.load(std::memory_order_relaxed)) {
                int drained = 0;
                while (queue.try_dequeue(ptr)) {
                    auto* p = static_cast<SensorPayload16K*>(ptr);
                    g_sink = p->seq;
                    mi_free(ptr);
                    ++drained;
                }
                if (burst_active.load(std::memory_order_relaxed)) {
                    // Simulate multi-KB concurrent sensor/logger pool pressure
                    for (int i = 0; i < 16; ++i) {
                        rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
                        void* b = mi_malloc(kSlabBytes);
                        if (b) {
                            std::memset(b, static_cast<int>(rng & 0xFF), 2048);
                            churn.push_back(b);
                        }
                    }
                    if (churn.size() > 48) {
                        for (void* b : churn) mi_free(b);
                        churn.clear();
                    }
                }
                if (drained == 0) std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
            while (queue.try_dequeue(ptr)) mi_free(ptr);
            for (void* b : churn) mi_free(b);
        });
    }

    ~IndustryStack() {
        running.store(false, std::memory_order_release);
        if (bg_consumer.joinable()) bg_consumer.join();
    }

    double step_handoff(const mjData* d, double ns_per_cyc,
                        uint64_t& bytes_copied, uint64_t& allocs, uint32_t& dropped_out) noexcept {
        staging.seq = ++seq;
        std::memcpy(staging.qpos, d->qpos, sizeof(staging.qpos));
        std::memcpy(staging.qvel, d->qvel, sizeof(staging.qvel));

        const uint64_t c0 = rdtscp_ordered();
        void* buf = mi_malloc(kSlabBytes);
        if (buf) {
            std::memcpy(buf, &staging, kSlabBytes);
            if (!queue.try_enqueue(buf)) {
                mi_free(buf);
                ++dropped_out;
            }
        } else {
            ++dropped_out;
        }
        const uint64_t c1 = rdtscp_ordered();

        bytes_copied += kSlabBytes;
        allocs += 1;
        return static_cast<double>(c1 - c0) * ns_per_cyc;
    }
};

// Stack 2: Legacy C++ (std::malloc/free + 16 KB memcpy + std::mutex shared queue + real synchronous fwrite/fflush)
struct LegacyStack {
    std::mutex mtx;
    std::deque<void*> queue;
    SensorPayload16K staging{};
    std::atomic<bool> running{true};
    std::atomic<bool> burst_active{false};
    std::thread bg_logger;
    uint64_t seq{0};

    void init() {
        std::memset(&staging, 0x5A, sizeof(staging));
        bg_logger = std::thread([this]() {
            // Real blackbox log file (zero synthetic sleep_for inside mutex!)
            std::FILE* fp = std::fopen("octulip_legacy_blackbox.bin", "wb");
            uint64_t written_blocks = 0;
            while (running.load(std::memory_order_relaxed)) {
                const bool burst = burst_active.load(std::memory_order_relaxed);
                int drained = 0;
                {
                    // Legacy anti-pattern: holding shared mutex while draining & flushing file I/O
                    std::lock_guard<std::mutex> lk(mtx);
                    while (!queue.empty() && drained < (burst ? 16 : 4)) {
                        void* p = queue.front();
                        queue.pop_front();
                        g_sink = static_cast<SensorPayload16K*>(p)->seq;
                        if (fp) {
                            std::fwrite(p, 1, kSlabBytes, fp);
                            ++written_blocks;
                            // Periodic real OS fflush (more frequent under 'S' telemetry burst)
                            if ((written_blocks % (burst ? 8 : 64)) == 0) {
                                std::fflush(fp);
                                // Keep temp log file bounded (< 8 MB)
                                if (written_blocks >= 512) {
                                    std::rewind(fp);
                                    written_blocks = 0;
                                }
                            }
                        }
                        std::free(p);
                        ++drained;
                    }
                }
                if (drained == 0) {
                    std::this_thread::sleep_for(std::chrono::microseconds(250));
                }
            }
            if (fp) {
                std::fclose(fp);
                std::remove("octulip_legacy_blackbox.bin");
            }
            std::lock_guard<std::mutex> lk(mtx);
            while (!queue.empty()) { std::free(queue.front()); queue.pop_front(); }
        });
    }

    ~LegacyStack() {
        running.store(false, std::memory_order_release);
        if (bg_logger.joinable()) bg_logger.join();
    }

    double step_handoff(const mjData* d, double ns_per_cyc,
                        uint64_t& bytes_copied, uint64_t& allocs, uint32_t& dropped_out) noexcept {
        staging.seq = ++seq;
        std::memcpy(staging.qpos, d->qpos, sizeof(staging.qpos));
        std::memcpy(staging.qvel, d->qvel, sizeof(staging.qvel));

        const uint64_t c0 = rdtscp_ordered();
        void* buf = std::malloc(kSlabBytes);
        if (buf) {
            std::memcpy(buf, &staging, kSlabBytes);
            std::lock_guard<std::mutex> lk(mtx);
            if (queue.size() < 48) {
                queue.push_back(buf);
            } else {
                std::free(buf);
                ++dropped_out;
            }
        } else {
            ++dropped_out;
        }
        const uint64_t c1 = rdtscp_ordered();

        bytes_copied += kSlabBytes;
        allocs += 1;
        return static_cast<double>(c1 - c0) * ns_per_cyc;
    }
};

// ============================================================================
// 7. Minimal RFC 6455 SHA-1 + Base64 + Binary WebSocket Server (:9001)
// ============================================================================
std::array<uint8_t, 20> sha1_bytes(std::string_view msg) {
    uint32_t h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu,
             h3 = 0x10325476u, h4 = 0xC3D2E1F0u;
    std::vector<uint8_t> d(msg.begin(), msg.end());
    const uint64_t bit_len = static_cast<uint64_t>(d.size()) * 8ULL;
    d.push_back(0x80u);
    while ((d.size() % 64) != 56) d.push_back(0x00u);
    for (int i = 7; i >= 0; --i) d.push_back(static_cast<uint8_t>((bit_len >> (i * 8)) & 0xFFu));

    auto rol = [](uint32_t v, unsigned n) -> uint32_t { return (v << n) | (v >> (32 - n)); };
    for (std::size_t off = 0; off < d.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(d[off + i*4]) << 24) | (uint32_t(d[off + i*4 + 1]) << 16) |
                   (uint32_t(d[off + i*4 + 2]) << 8) | uint32_t(d[off + i*4 + 3]);
        }
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
        uint32_t a = h0, b = h1, c = h2, dd = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            uint32_t f = 0, k = 0;
            if (i < 20)      { f = (b & c) | ((~b) & dd); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ dd;            k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & dd) | (c & dd); k = 0x8F1BBCDCu; }
            else             { f = b ^ c ^ dd;            k = 0xCA62C1D6u; }
            uint32_t tmp = rol(a, 5) + f + e + k + w[i];
            e = dd; dd = c; c = rol(b, 30); b = a; a = tmp;
        }
        h0 += a; h1 += b; h2 += c; h3 += dd; h4 += e;
    }
    std::array<uint8_t, 20> out{};
    const uint32_t hs[5] = { h0, h1, h2, h3, h4 };
    for (int i = 0; i < 5; ++i) {
        out[i*4 + 0] = static_cast<uint8_t>((hs[i] >> 24) & 0xFFu);
        out[i*4 + 1] = static_cast<uint8_t>((hs[i] >> 16) & 0xFFu);
        out[i*4 + 2] = static_cast<uint8_t>((hs[i] >>  8) & 0xFFu);
        out[i*4 + 3] = static_cast<uint8_t>(hs[i] & 0xFFu);
    }
    return out;
}

std::string base64_encode(const uint8_t* data, std::size_t len) {
    static constexpr char kTab[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        const uint32_t a = data[i];
        const uint32_t b = (i + 1 < len) ? data[i + 1] : 0u;
        const uint32_t c = (i + 2 < len) ? data[i + 2] : 0u;
        const uint32_t n = (a << 16) | (b << 8) | c;
        out.push_back(kTab[(n >> 18) & 63]);
        out.push_back(kTab[(n >> 12) & 63]);
        out.push_back((i + 1 < len) ? kTab[(n >> 6) & 63] : '=');
        out.push_back((i + 2 < len) ? kTab[n & 63] : '=');
    }
    return out;
}

bool send_ws_binary(SocketFd fd, const void* payload, std::size_t len) {
    uint8_t hdr[4];
    std::size_t hlen = 0;
    hdr[0] = 0x82u; // FIN + binary opcode
    if (len < 126) {
        hdr[1] = static_cast<uint8_t>(len);
        hlen = 2;
    } else {
        hdr[1] = 126u;
        hdr[2] = static_cast<uint8_t>((len >> 8) & 0xFFu);
        hdr[3] = static_cast<uint8_t>(len & 0xFFu);
        hlen = 4;
    }
    std::array<uint8_t, 4 + sizeof(RaceTelemetryFrame)> pkt{};
    std::memcpy(pkt.data(), hdr, hlen);
    std::memcpy(pkt.data() + hlen, payload, len);
    const int total = static_cast<int>(hlen + len);
    const int sent = ::send(fd, reinterpret_cast<const char*>(pkt.data()), total, 0);
    return sent == total;
}

// Parse inbound single-byte client command ('G', 'S', 'R') from RFC 6455 masked frame
char poll_ws_command(SocketFd fd, bool& disconnected) {
    uint8_t buf[128];
    const int n = ::recv(fd, reinterpret_cast<char*>(buf), sizeof(buf), 0);
    if (n == 0) { disconnected = true; return 0; }
    if (n < 0) {
#if defined(_WIN32)
        const int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) disconnected = true;
#else
        if (errno != EWOULDBLOCK && errno != EAGAIN) disconnected = true;
#endif
        return 0;
    }
    if (n < 2) return 0;
    const uint8_t opcode = buf[0] & 0x0Fu;
    if (opcode == 0x8u) { disconnected = true; return 0; } // close frame
    const bool masked = (buf[1] & 0x80u) != 0;
    const uint8_t plen = buf[1] & 0x7Fu;
    if ((opcode == 0x1u || opcode == 0x2u) && plen >= 1 && plen < 126) {
        const int off = masked ? 6 : 2;
        if (n >= off + 1) {
            const uint8_t ch = masked ? static_cast<uint8_t>(buf[off] ^ buf[2]) : buf[off];
            return static_cast<char>(ch);
        }
    }
    return 0;
}

// Origin basligi varsa yalnizca localhost kaynaklarina izin ver. Aksi halde
// ziyaret edilen her site ws://127.0.0.1:9001 uzerinden komut (G/S/R) gonderebilir.
bool race_ws_origin_allowed(std::string_view req) {
    constexpr std::string_view kHdr = "origin:";
    size_t pos = 0;
    while (pos < req.size()) {
        size_t eol = req.find("\r\n", pos);
        if (eol == std::string_view::npos) eol = req.size();
        const std::string_view line = req.substr(pos, eol - pos);
        if (line.size() >= kHdr.size()) {
            bool match = true;
            for (size_t i = 0; i < kHdr.size(); ++i) {
                const char c = line[i];
                const char lc = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
                if (lc != kHdr[i]) { match = false; break; }
            }
            if (match) {
                std::string_view val = line.substr(kHdr.size());
                while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
                while (!val.empty() && (val.back() == ' ' || val.back() == '\t')) val.remove_suffix(1);
                std::string_view rest;
                if (val.rfind("http://", 0) == 0) rest = val.substr(7);
                else if (val.rfind("https://", 0) == 0) rest = val.substr(8);
                else return false;
                if (const auto slash = rest.find('/'); slash != std::string_view::npos) rest = rest.substr(0, slash);
                std::string_view host = rest;
                if (!host.empty() && host.front() == '[') {
                    const auto close = host.find(']');
                    if (close == std::string_view::npos) return false;
                    host = host.substr(0, close + 1);
                } else if (const auto colon = host.find(':'); colon != std::string_view::npos) {
                    host = host.substr(0, colon);
                }
                return host == "127.0.0.1" || host == "localhost" || host == "[::1]";
            }
        }
        if (eol == req.size()) break;
        pos = eol + 2;
    }
    return true; // Origin yok: tarayici disi istemci
}

bool do_ws_handshake(SocketFd fd) {
    char req[2048];
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const int n = ::recv(fd, req, sizeof(req) - 1, 0);
    if (n <= 0) return false;
    req[n] = '\0';
    std::string_view sv(req, static_cast<std::size_t>(n));
    if (!race_ws_origin_allowed(sv)) return false;
    const std::string_view key_hdr = "Sec-WebSocket-Key:";
    const auto pos = sv.find(key_hdr);
    if (pos == std::string_view::npos) return false;
    auto start = pos + key_hdr.size();
    while (start < sv.size() && (sv[start] == ' ' || sv[start] == '\t')) ++start;
    const auto end = sv.find("\r\n", start);
    if (end == std::string_view::npos) return false;
    std::string key(sv.substr(start, end - start));
    // RFC 6455: anahtar 16 baytin base64'u = 24 karakter, '==' ile biter.
    if (key.size() != 24 || key[22] != '=' || key[23] != '=') return false;
    key += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    const auto digest = sha1_bytes(key);
    const std::string accept = base64_encode(digest.data(), digest.size());

    std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
    return ::send(fd, resp.data(), static_cast<int>(resp.size()), 0) == static_cast<int>(resp.size());
}

// ============================================================================
// 8. Per-Drone Race Runtime State
// ============================================================================
struct DroneRunner {
    mjData* data{nullptr};
    double  last_ctrl[4]{3.25, 3.25, 3.25, 3.25};
    int     zoh_hold_ticks{0};
    double  err_sq_sum{0.0};
    uint64_t err_samples{0};
    uint32_t missed_deadlines{0};
    uint32_t gates_passed{0};
    uint32_t dropped_telemetry{0};
    uint32_t lap_count{0};
    int      next_gate{0};
    double   last_theta{0.0};
    double   last_err_cm{0.0};
    double   last_lat_ns{0.0};
    uint64_t bytes_copied_window{0};
    uint64_t allocs_window{0};
    uint64_t memcpy_bps{0};
    uint64_t allocs_ps{0};
    LatencyWindow lat_win;

    void reset(const mjModel* m, int body_id, int scenario = 0) {
        mj_resetData(m, data);
        bool dummy_carry = false;
        const RefState r0 = eval_scenario_ref(scenario, 0.0, dummy_carry);
        data->qpos[0] = r0.pos[0];
        data->qpos[1] = r0.pos[1];
        data->qpos[2] = r0.pos[2];
        const double hy = 0.5 * r0.yaw;
        data->qpos[3] = std::cos(hy);
        data->qpos[4] = 0.0;
        data->qpos[5] = 0.0;
        data->qpos[6] = std::sin(hy);
        data->qvel[0] = r0.vel[0];
        data->qvel[1] = r0.vel[1];
        data->qvel[2] = r0.vel[2];
        data->qvel[3] = 0.0;
        data->qvel[4] = 0.0;
        data->qvel[5] = 0.0;
        for (int i = 0; i < 4; ++i) {
            last_ctrl[i] = 3.25;
            data->ctrl[i] = 3.25;
        }
        if (body_id >= 0) {
            for (int k = 0; k < 6; ++k) data->xfrc_applied[body_id * 6 + k] = 0.0;
        }
        mj_forward(m, data);

        zoh_hold_ticks = 0;
        err_sq_sum = 0.0;
        err_samples = 0;
        missed_deadlines = 0;
        gates_passed = 0;
        dropped_telemetry = 0;
        lap_count = 0;
        next_gate = 1;
        last_theta = 0.0;
        last_err_cm = 0.0;
        last_lat_ns = 0.0;
        bytes_copied_window = 0;
        allocs_window = 0;
        memcpy_bps = 0;
        allocs_ps = 0;
        lat_win.reset();
    }
};

} // namespace

static std::string resolve_default_xml() {
    static constexpr const char* kCandidates[] = {
        "benchmarks/sector_branch/assets/x2_sim.xml",
        "assets/x2_sim.xml",
        "../assets/x2_sim.xml",
        "tools/visualizer-pro/assets/skydio_x2/x2_sim.xml",
        "../../tools/visualizer-pro/assets/skydio_x2/x2_sim.xml",
        "../tools/visualizer-pro/assets/skydio_x2/x2_sim.xml",
        "C:/octulip/benchmarks/sector_branch/assets/x2_sim.xml",
        "C:/octulip/tools/visualizer-pro/assets/skydio_x2/x2_sim.xml"
    };
    for (const char* p : kCandidates) {
        std::error_code ec;
        if (std::filesystem::exists(p, ec)) return p;
    }
    return kCandidates[0];
}

int main(int argc, char** argv) {
    std::string xml_path = resolve_default_xml();
    uint16_t ws_port = 9001;
    bool headless = false;
    uint64_t max_steps = 25000;
    int initial_scenario = 0;
    int64_t burst_at_step = 5000;
    int64_t gust_at_step = 10000;
    std::string csv_path;
    std::string dump_path;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--xml" && i + 1 < argc) xml_path = argv[++i];
        else if (arg == "--port" && i + 1 < argc) ws_port = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (arg == "--headless") headless = true;
        else if (arg.starts_with("--steps=")) max_steps = std::strtoull(std::string(arg.substr(8)).c_str(), nullptr, 10);
        else if (arg == "--steps" && i + 1 < argc) max_steps = std::strtoull(argv[++i], nullptr, 10);
        else if (arg.starts_with("--scenario=")) initial_scenario = std::clamp(std::atoi(std::string(arg.substr(11)).c_str()), 0, 3);
        else if (arg.starts_with("--burst-at=")) burst_at_step = std::strtoll(std::string(arg.substr(11)).c_str(), nullptr, 10);
        else if (arg.starts_with("--gust-at=")) gust_at_step = std::strtoll(std::string(arg.substr(10)).c_str(), nullptr, 10);
        else if (arg.starts_with("--csv=")) csv_path = std::string(arg.substr(6));
        else if (arg == "--csv" && i + 1 < argc) csv_path = argv[++i];
        else if (arg.starts_with("--dump=")) dump_path = std::string(arg.substr(7));
        else if (arg == "--dump" && i + 1 < argc) dump_path = argv[++i];
    }

#if defined(_WIN32)
    timeBeginPeriod(1);
    WSADATA wsa{};
    if (!headless) {
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            std::fprintf(stderr, "[ERROR] WSAStartup failed\n");
            return 1;
        }
    }
#endif

    // 1. Load genuine DeepMind Skydio X2 MuJoCo 4.1.0 model
    char err_buf[1024] = {};
    mjModel* model = mj_loadXML(xml_path.c_str(), nullptr, err_buf, sizeof(err_buf));
    if (!model) {
        std::fprintf(stderr, "[ERROR] mj_loadXML('%s') failed: %s\n", xml_path.c_str(), err_buf);
        return 1;
    }
    model->opt.timestep = 0.002; // 500 Hz rigid-body physics
    const int x2_body_id = mj_name2id(model, mjOBJ_BODY, "x2");
    if (x2_body_id < 0) {
        std::fprintf(stderr, "[ERROR] Body 'x2' not found in MJCF\n");
        mj_deleteModel(model);
        return 1;
    }

    const double ns_per_cyc = calibrate_ns_per_cycle();
    std::printf("[OCTULIP MUJOCO %s] Loaded '%s' | dt=%.4fs (500 Hz) | RDTSCP=%.4f ns/cyc\n",
                mj_versionString(), xml_path.c_str(), model->opt.timestep, ns_per_cyc);
    std::fflush(stdout);

    // 2. Initialize 3 independent mjData instances + 3 real C++26 memory stacks
    OctulipStack octulip_stack;
    if (!octulip_stack.init()) {
        std::fprintf(stderr, "[ERROR] OctulipStack PinnedMemoryArena/Supervisor init failed\n");
        return 1;
    }
    IndustryStack industry_stack;
    industry_stack.init();
    LegacyStack legacy_stack;
    legacy_stack.init();

    std::array<DroneRunner, 3> runners{};
    for (int i = 0; i < 3; ++i) {
        runners[i].data = mj_makeData(model);
        runners[i].reset(model, x2_body_id);
    }
    // Warm up caches & PinnedMemoryArena TLBs for 64 ticks before race start
    for (int w = 0; w < 64; ++w) {
        uint32_t dummy_drop = 0;
        uint64_t dummy_b = 0, dummy_a = 0;
        (void)octulip_stack.step_handoff(runners[0].data, 0.0, ns_per_cyc, dummy_drop);
        (void)industry_stack.step_handoff(runners[1].data, ns_per_cyc, dummy_b, dummy_a, dummy_drop);
        (void)legacy_stack.step_handoff(runners[2].data, ns_per_cyc, dummy_b, dummy_a, dummy_drop);
    }
    for (int i = 0; i < 3; ++i) runners[i].reset(model, x2_body_id, initial_scenario);

    // 3. Setup RFC 6455 Binary WebSocket listener on 127.0.0.1:9001 (skipped in --headless)
    SocketFd listen_fd = kInvalidSocket;
    if (!headless) {
        listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd == kInvalidSocket) {
            std::fprintf(stderr, "[ERROR] socket() failed\n");
            return 1;
        }
        int opt = 1;
        ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(ws_port);
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(listen_fd, 8) != 0) {
            std::fprintf(stderr, "[ERROR] bind/listen on 127.0.0.1:%u failed\n", ws_port);
            close_socket(listen_fd);
            return 1;
        }
        set_nonblocking(listen_fd);
        std::printf("[WS SERVER] Streaming 368B binary RaceTelemetryFrame (FNV-1a64) at 60 Hz on ws://127.0.0.1:%u (Seqlock)\n", ws_port);
        std::fflush(stdout);
    } else {
        std::printf("[HEADLESS] Running %llu steps (scenario=%d, burst_at=%lld, gust_at=%lld)\n",
                    (unsigned long long)max_steps, initial_scenario,
                    (long long)burst_at_step, (long long)gust_at_step);
        std::fflush(stdout);
    }

    // Lock-free 1W-NR Seqlock<RaceTelemetryFrame> replacing std::mutex frame_mtx
    static_assert(std::is_trivially_copyable_v<RaceTelemetryFrame>);
    octulip::telemetry::Seqlock<RaceTelemetryFrame> latest_frame_seqlock{};
    {
        RaceTelemetryFrame init_f{};
        init_f.magic = 0x4F435452u;
        init_f.version = 1u;
        latest_frame_seqlock.publish(init_f);
    }

    std::atomic<bool> cmd_gust{false};
    std::atomic<bool> cmd_burst{false};
    std::atomic<bool> cmd_reset{false};
    std::atomic<int>  cmd_scenario{-1};
    std::atomic<bool> running{true};

    // WebSocket broadcast + command thread (60 Hz)
    std::thread ws_thread;
    if (!headless) {
        ws_thread = std::thread([&]() {
            std::vector<SocketFd> clients;
            RaceTelemetryFrame snap{};
            while (running.load(std::memory_order_relaxed)) {
                // Accept new clients
                for (;;) {
                    SocketFd cfd = ::accept(listen_fd, nullptr, nullptr);
                    if (cfd == kInvalidSocket) break;
                    if (do_ws_handshake(cfd)) {
                        set_nonblocking(cfd);
                        clients.push_back(cfd);
                        std::printf("[WS] Client connected (%zu active)\n", clients.size());
                        std::fflush(stdout);
                    } else {
                        close_socket(cfd);
                    }
                }

                // Zero-mutex Seqlock snapshot read
                (void)latest_frame_seqlock.try_read(snap);

                // Poll inbound commands & broadcast 368B binary frame
                for (auto it = clients.begin(); it != clients.end();) {
                    bool disc = false;
                    for (int k = 0; k < 4; ++k) {
                        const char cmd = poll_ws_command(*it, disc);
                        if (!cmd) break;
                        if (cmd == 'G' || cmd == 'g') cmd_gust.store(true, std::memory_order_release);
                        else if (cmd == 'S' || cmd == 's') cmd_burst.store(true, std::memory_order_release);
                        else if (cmd == 'R' || cmd == 'r') cmd_reset.store(true, std::memory_order_release);
                        else if (cmd >= '0' && cmd <= '3') cmd_scenario.store(cmd - '0', std::memory_order_release);
                    }
                    if (disc || !send_ws_binary(*it, &snap, sizeof(snap))) {
                        close_socket(*it);
                        it = clients.erase(it);
                    } else {
                        ++it;
                    }
                }

                std::this_thread::sleep_for(std::chrono::microseconds(16600)); // ~60 Hz
            }
            for (SocketFd c : clients) close_socket(c);
            close_socket(listen_fd);
        });
    }

    // 4. Main 500 Hz Real-Time Physics & 3-Stack Memory Benchmark Loop
    // Pin hot control loop thread to a dedicated core to eliminate OS scheduler preemption noise
#if defined(_WIN32)
    SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR{1} << 2));
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#elif defined(__linux__)
    (void)mlockall(MCL_CURRENT | MCL_FUTURE);
    cpu_set_t cset;
    CPU_ZERO(&cset);
    CPU_SET(2 % std::max(1u, std::thread::hardware_concurrency()), &cset);
    (void)pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cset);
    const int pmin = sched_get_priority_min(SCHED_FIFO);
    const int pmax = sched_get_priority_max(SCHED_FIFO);
    if (pmin >= 0 && pmax >= pmin) {
        sched_param sp{};
        sp.sched_priority = std::clamp(80, pmin, (pmax > pmin) ? (pmax - 1) : pmax);
        (void)pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    }
#endif
    // Exact physical 500 Hz control period = 2.0 ms (2,000,000 ns) — ZERO artificial multiplier!
    // A control deadline is missed ONLY when real RDTSCP+LFENCE handoff latency >= 2.0 ms.
    constexpr double kControlPeriodNs = 2000000.0;
    constexpr double kDt = 0.002; // 500 Hz

    double sim_time = 0.0;
    double gust_timer = 0.0;
    double burst_timer = 0.0;
    int scenario_id = initial_scenario; // 0=SLALOM, 1=DELIVERY, 2=STORM, 3=SPIRAL
    uint64_t step_idx = 0;

    auto next_tick = std::chrono::steady_clock::now();
    auto last_rate_ts = next_tick;
    auto last_log_ts = next_tick;

#if OCTULIP_RACE_HAS_FLIGHT_RECORDER
    const bool dump_enabled = headless && !dump_path.empty();
    octulip::ext::flight::FlightRecorder<4096, 4096, 32, 50, 16> flight_recorder;
    std::vector<octulip::ext::flight::TelemetrySample> dump_samples;
    if (dump_enabled) {
        dump_samples.reserve(static_cast<std::size_t>(max_steps));
    }
#endif

    while (running.load(std::memory_order_relaxed)) {
        if (headless) {
            if (step_idx >= max_steps) break;
            if (gust_at_step >= 0 && static_cast<int64_t>(step_idx) == gust_at_step) {
                cmd_gust.store(true, std::memory_order_relaxed);
            }
            if (burst_at_step >= 0 && static_cast<int64_t>(step_idx) == burst_at_step) {
                cmd_burst.store(true, std::memory_order_relaxed);
            }
        }
        // Handle scenario switch ('0'..'3') or deterministic reset ('R')
        const int req_sc = cmd_scenario.exchange(-1, std::memory_order_acq_rel);
        if (req_sc >= 0 && req_sc <= 3) {
            scenario_id = req_sc;
            cmd_reset.store(true, std::memory_order_release);
        }
        if (cmd_reset.exchange(false, std::memory_order_acq_rel)) {
            sim_time = 0.0;
            gust_timer = 0.0;
            burst_timer = 0.0;
            industry_stack.burst_active.store(false, std::memory_order_relaxed);
            legacy_stack.burst_active.store(false, std::memory_order_relaxed);
            for (int i = 0; i < 3; ++i) runners[i].reset(model, x2_body_id, scenario_id);
            static constexpr const char* kScNames[4] = {"SLALOM", "DELIVERY", "STORM", "SPIRAL"};
            std::printf("[RACE] Scenario=%s | Deterministic reset of all 3 mjData instances.\n", kScNames[scenario_id]);
            std::fflush(stdout);
        }
        if (cmd_gust.exchange(false, std::memory_order_acq_rel)) {
            gust_timer = 0.65;
            std::printf("[RACE] Wind Gust wrench injected onto all 3 mjData bodies!\n");
            std::fflush(stdout);
        }
        if (cmd_burst.exchange(false, std::memory_order_acq_rel)) {
            burst_timer = 4.50;
            industry_stack.burst_active.store(true, std::memory_order_relaxed);
            legacy_stack.burst_active.store(true, std::memory_order_relaxed);
            std::printf("[RACE] 16 KB Telemetry Burst + Cold Flush pressure active (4.5s)!\n");
            std::fflush(stdout);
        }

        if (gust_timer > 0.0) {
            gust_timer = std::max(0.0, gust_timer - kDt);
        }
        if (burst_timer > 0.0) {
            burst_timer = std::max(0.0, burst_timer - kDt);
            if (burst_timer <= 0.0) {
                industry_stack.burst_active.store(false, std::memory_order_relaxed);
                legacy_stack.burst_active.store(false, std::memory_order_relaxed);
            }
        }

        bool carrying_payload = false;
        const RefState ref = eval_scenario_ref(scenario_id, sim_time, carrying_payload);
        const double theta = sim_time * kCourseOmega;

        // Compute identical external wrench (manual gust + scenario-specific physics:
        // Delivery = 0.35 kg slung payload gravity load; Storm = continuous gale-force turbulence!)
        double gust_fx = 0.0, gust_fy = 0.0, gust_fz = 0.0, gust_tx = 0.0, gust_ty = 0.0;
        if (scenario_id == 1 && carrying_payload) {
            gust_fz -= 3.43; // 0.35 kg cargo crate weight released cleanly at Drop Pad B!
        }
        if (scenario_id == 2) {
            // Severe weather: continuous crosswind + multi-frequency gusts + vertical downdrafts
            const double w1 = std::sin(sim_time * 1.9) + 0.65 * std::sin(sim_time * 4.7);
            const double w2 = std::cos(sim_time * 2.3) + 0.55 * std::sin(sim_time * 5.9);
            const double wd = std::sin(sim_time * 3.1) * std::cos(sim_time * 1.3);
            gust_fx += -2.8 + 2.6 * w1;
            gust_fy +=  2.2 + 2.9 * w2;
            gust_fz += -1.9 * wd;
            gust_tx +=  0.14 * w2;
            gust_ty += -0.12 * w1;
        }
        if (gust_timer > 0.0) {
            const double env = std::sin((gust_timer / 0.65) * kPi);
            gust_fx += -4.8 * env;
            gust_fy +=  6.2 * env;
            gust_tx +=  0.24 * env;
            gust_ty += -0.18 * env;
        }

        // Step all 3 stacks honestly on identical mjModel + identical controller
        for (int i = 0; i < 3; ++i) {
            DroneRunner& r = runners[i];
            mjData* d = r.data;

            // Cross-track error vs ideal 3D slalom curve
            const double dx = d->qpos[0] - ref.pos[0];
            const double dy = d->qpos[1] - ref.pos[1];
            const double dz = d->qpos[2] - ref.pos[2];
            const double err_m = std::sqrt(dx*dx + dy*dy + dz*dz);
            r.last_err_cm = err_m * 100.0;
            r.err_sq_sum += r.last_err_cm * r.last_err_cm;
            ++r.err_samples;

            // Execute REAL C++26 memory/IPC handoff and measure with RDTSCP+LFENCE
            double lat_ns = 0.0;
            if (i == 0) {
                lat_ns = octulip_stack.step_handoff(d, r.last_err_cm, ns_per_cyc, r.dropped_telemetry);
#if OCTULIP_RACE_HAS_FLIGHT_RECORDER
                if (dump_enabled) {
                    octulip::ext::flight::TelemetrySample s{};
                    s.rdtscp = rdtscp_ordered();
                    s.sequence_id = step_idx + 1ULL;
                    s.epoch_id = static_cast<uint32_t>(step_idx / 64ULL + 1ULL);
                    s.mission_id = static_cast<uint32_t>(scenario_id + 1);
                    s.channel_id = 0u;
                    s.flags = (step_idx + 1ULL == max_steps)
                                  ? static_cast<uint16_t>(octulip::ext::flight::SampleFlags::CrashMarker)
                                  : (gust_timer > 0.0
                                         ? static_cast<uint16_t>(octulip::ext::flight::SampleFlags::EpochStart)
                                         : static_cast<uint16_t>(octulip::ext::flight::SampleFlags::None));
                    const float px = static_cast<float>(d->qpos[0]);
                    const float py = static_cast<float>(d->qpos[1]);
                    const float pz = static_cast<float>(d->qpos[2]);
                    const float lat_f = static_cast<float>(lat_ns);
                    const float err_f = static_cast<float>(r.last_err_cm);
                    const uint32_t q3 = octulip_stack.last_q3_mask;
                    std::memcpy(s.payload + 0,  &px,    4);
                    std::memcpy(s.payload + 4,  &py,    4);
                    std::memcpy(s.payload + 8,  &pz,    4);
                    std::memcpy(s.payload + 12, &lat_f, 4);
                    std::memcpy(s.payload + 16, &err_f, 4);
                    std::memcpy(s.payload + 20, &q3,    4);
                    if (flight_recorder.record(s)) {
                        dump_samples.push_back(s);
                    }
                    if (((step_idx + 1ULL) & 511ULL) == 0ULL || (step_idx + 1ULL == max_steps)) {
                        (void)flight_recorder.drain_to_cold();
                    }
                }
#endif
            } else if (i == 1) {
                lat_ns = industry_stack.step_handoff(d, ns_per_cyc, r.bytes_copied_window, r.allocs_window, r.dropped_telemetry);
            } else {
                lat_ns = legacy_stack.step_handoff(d, ns_per_cyc, r.bytes_copied_window, r.allocs_window, r.dropped_telemetry);
            }
            r.last_lat_ns = lat_ns;
            r.lat_win.push(static_cast<float>(lat_ns));

            // Physically exact Zero-Order Hold (ZOH) deadline coupling (zero artificial multiplier!):
            // If real measured handoff latency exceeds the actual 2.0 ms (500 Hz) control period,
            // the controller misses floor(lat_ns / 2ms) real control ticks and holds stale u_{k-1}.
            if (lat_ns >= kControlPeriodNs) {
                const int missed_now = static_cast<int>(lat_ns / kControlPeriodNs);
                r.missed_deadlines += static_cast<uint32_t>(missed_now);
                r.zoh_hold_ticks += missed_now;
            }

            if (r.zoh_hold_ticks > 0) {
                // Zero-Order Hold: keep stale actuator command u_{k-1}
                for (int m = 0; m < 4; ++m) d->ctrl[m] = r.last_ctrl[m];
                --r.zoh_hold_ticks;
            } else {
                // Fresh control update via identical SE(3) controller
                compute_se3_control(d, ref, r.last_ctrl);
                for (int m = 0; m < 4; ++m) d->ctrl[m] = r.last_ctrl[m];
            }

            // Apply identical external wind-gust / payload wrench to all 3 mjData bodies
            d->xfrc_applied[x2_body_id * 6 + 0] = gust_fx;
            d->xfrc_applied[x2_body_id * 6 + 1] = gust_fy;
            d->xfrc_applied[x2_body_id * 6 + 2] = gust_fz;
            d->xfrc_applied[x2_body_id * 6 + 3] = gust_tx;
            d->xfrc_applied[x2_body_id * 6 + 4] = gust_ty;
            d->xfrc_applied[x2_body_id * 6 + 5] = 0.0;

            // Advance real MuJoCo 4.1.0 rigid-body dynamics
            mj_step(model, d);

            // Safety recovery ONLY if a severely stalled drone hits the floor (z < 0.20m)
            if (d->qpos[2] < 0.20) {
                d->qpos[2] = 0.35;
                d->qvel[2] = std::max(0.5, d->qvel[2]);
                d->qpos[3] = 1.0; d->qpos[4] = 0.0; d->qpos[5] = 0.0; d->qpos[6] = 0.0;
                mj_forward(model, d);
            }

            // Checkpoint / Gate / Delivery scoring per scenario
            if (scenario_id == 0) {
                const double gate_theta = static_cast<double>(r.next_gate) * (2.0 * kPi / kGateCount);
                const double wrap_theta = std::fmod(theta, 2.0 * kPi);
                const double dth = std::fabs(wrap_theta - gate_theta);
                if (dth < 0.14 || (2.0 * kPi - dth) < 0.14) {
                    const RefState gpos = eval_slalom_ref(gate_theta);
                    const double gdist = std::sqrt(
                        (d->qpos[0] - gpos.pos[0])*(d->qpos[0] - gpos.pos[0]) +
                        (d->qpos[1] - gpos.pos[1])*(d->qpos[1] - gpos.pos[1]) +
                        (d->qpos[2] - gpos.pos[2])*(d->qpos[2] - gpos.pos[2]));
                    if (gdist < 1.35) {
                        ++r.gates_passed;
                        r.next_gate = (r.next_gate + 1) % kGateCount;
                        if (r.next_gate == 0) ++r.lap_count;
                    }
                }
            } else {
                // Scenarios 1/2/3: score precision checkpoint every 2.0s if within 0.85m of reference
                const int cp = static_cast<int>(sim_time / 2.0);
                if (cp > r.next_gate && err_m < 0.85) {
                    ++r.gates_passed;
                    r.next_gate = cp;
                }
            }
        }

        sim_time += kDt;
        ++step_idx;

        // Publish compact 368-byte binary frame every 8 physics steps (~62.5 Hz)
        if ((step_idx & 7ULL) == 0ULL) {
            const auto now = std::chrono::steady_clock::now();
            const double rate_dt = std::chrono::duration<double>(now - last_rate_ts).count();
            if (rate_dt >= 0.5) {
                for (int i = 0; i < 3; ++i) {
                    runners[i].memcpy_bps = static_cast<uint64_t>(runners[i].bytes_copied_window / rate_dt);
                    runners[i].allocs_ps  = static_cast<uint64_t>(runners[i].allocs_window / rate_dt);
                    runners[i].bytes_copied_window = 0;
                    runners[i].allocs_window = 0;
                }
                last_rate_ts = now;
            }

            RaceTelemetryFrame f{};
            f.magic = 0x4F435452u;
            f.version = 1u;
            f.sim_time = sim_time;
            f.active_q3_edge_mask = octulip_stack.last_q3_mask;
            f.flags = (gust_timer > 0.0 ? 1u : 0u)
                    | (burst_timer > 0.0 ? 2u : 0u)
                    | (static_cast<uint32_t>(scenario_id & 3) << 2)
                    | (carrying_payload ? 16u : 0u);

            for (int i = 0; i < 3; ++i) {
                DroneRunner& r = runners[i];
                r.lat_win.compute();
                DroneRaceState& dst = f.drones[i];
                dst.pos[0] = static_cast<float>(r.data->qpos[0]);
                dst.pos[1] = static_cast<float>(r.data->qpos[1]);
                dst.pos[2] = static_cast<float>(r.data->qpos[2]);
                dst.quat[0] = static_cast<float>(r.data->qpos[3]);
                dst.quat[1] = static_cast<float>(r.data->qpos[4]);
                dst.quat[2] = static_cast<float>(r.data->qpos[5]);
                dst.quat[3] = static_cast<float>(r.data->qpos[6]);
                for (int m = 0; m < 4; ++m) {
                    dst.rotor_rpm[m] = static_cast<float>(std::clamp(r.data->ctrl[m] / 13.0, 0.0, 1.0));
                }
                dst.p50_ns  = r.lat_win.p50;
                dst.p999_ns = r.lat_win.p999;
                dst.max_ns  = r.lat_win.max_val;
                dst.cross_track_err_cm = static_cast<float>(r.last_err_cm);
                dst.rms_err_cm = (r.err_samples > 0)
                    ? static_cast<float>(std::sqrt(r.err_sq_sum / static_cast<double>(r.err_samples)))
                    : 0.0f;
                dst.last_lat_ns = static_cast<float>(r.last_lat_ns);
                dst.missed_deadlines = r.missed_deadlines;
                dst.gates_passed = r.gates_passed;
                dst.dropped_telemetry = r.dropped_telemetry;
                dst.stale_hold_active = (r.zoh_hold_ticks > 0) ? 1u : 0u;
                dst.lap_count = r.lap_count;
                dst.memcpy_bytes_per_sec = r.memcpy_bps;
                dst.heap_allocs_per_sec = r.allocs_ps;
                dst.speed_mps = static_cast<float>(norm3(r.data->qvel));
            }
            f.fnv1a64_digest = fnv1a64(&f, sizeof(RaceTelemetryFrame) - sizeof(uint64_t));

            latest_frame_seqlock.publish(f);

            // Periodic concise console telemetry summary (every 3s, interactive mode)
            if (!headless && std::chrono::duration<double>(now - last_log_ts).count() >= 3.0) {
                std::printf("[t=%5.1fs] OCTULIP p99.9=%5.0fns miss=%3u rms=%4.1fcm | "
                            "IND p99.9=%6.0fns miss=%3u rms=%4.1fcm | "
                            "LEG p99.9=%7.0fns miss=%4u rms=%4.1fcm\n",
                            sim_time,
                            f.drones[0].p999_ns, f.drones[0].missed_deadlines, f.drones[0].rms_err_cm,
                            f.drones[1].p999_ns, f.drones[1].missed_deadlines, f.drones[1].rms_err_cm,
                            f.drones[2].p999_ns, f.drones[2].missed_deadlines, f.drones[2].rms_err_cm);
                std::fflush(stdout);
                last_log_ts = now;
            }
        }

        // Real-time 500 Hz pacing in interactive mode; unthrottled in --headless
        if (!headless) {
            next_tick += std::chrono::microseconds(2000);
            const auto now = std::chrono::steady_clock::now();
            if (next_tick > now) {
                std::this_thread::sleep_until(next_tick);
            } else if (now - next_tick > std::chrono::milliseconds(20)) {
                next_tick = now;
            }
        }
    }

    if (ws_thread.joinable()) ws_thread.join();

    if (headless) {
        static constexpr const char* kScNames[4] = {"SLALOM", "DELIVERY", "STORM", "SPIRAL"};
        static constexpr const char* kStackNames[3] = {"Octulip_Core_TMA", "Industry_mimalloc_moodycamel", "Legacy_malloc_mutex_fwrite"};
        std::FILE* csv = csv_path.empty() ? nullptr : std::fopen(csv_path.c_str(), "wb");
        if (csv) {
            std::fprintf(csv, "scenario,stack,steps,p50_ns,p999_ns,max_ns,missed_deadlines,rms_err_cm,gates_passed,dropped_telemetry,memcpy_bps,allocs_ps\n");
        }
        std::printf("\n=== HEADLESS SUMMARY (scenario=%s, steps=%llu, dt=2ms) ===\n",
                    kScNames[scenario_id], (unsigned long long)step_idx);
        for (int i = 0; i < 3; ++i) {
            DroneRunner& r = runners[i];
            r.lat_win.compute();
            const double rms = (r.err_samples > 0)
                ? std::sqrt(r.err_sq_sum / static_cast<double>(r.err_samples))
                : 0.0;
            std::printf("  %-30s | p50=%7.1f ns | p99.9=%9.1f ns | max=%10.1f ns | miss=%5u | rms=%6.2f cm | gates=%3u | drops=%u\n",
                        kStackNames[i], r.lat_win.p50, r.lat_win.p999, r.lat_win.max_val,
                        r.missed_deadlines, rms, r.gates_passed, r.dropped_telemetry);
            if (csv) {
                std::fprintf(csv, "%s,%s,%llu,%.2f,%.2f,%.2f,%u,%.3f,%u,%u,%llu,%llu\n",
                             kScNames[scenario_id], kStackNames[i], (unsigned long long)step_idx,
                             r.lat_win.p50, r.lat_win.p999, r.lat_win.max_val,
                             r.missed_deadlines, rms, r.gates_passed, r.dropped_telemetry,
                             (unsigned long long)r.memcpy_bps, (unsigned long long)r.allocs_ps);
            }
        }
        if (csv) {
            std::fclose(csv);
            std::printf("[HEADLESS] Wrote CSV: %s\n", csv_path.c_str());
        }
#if OCTULIP_RACE_HAS_FLIGHT_RECORDER
        if (dump_enabled) {
            (void)flight_recorder.drain_to_cold();
            octulip::ext::flight::CrashDumper dumper;
            if (dumper.open_file(dump_path.c_str())) {
                const auto bytes = std::as_bytes(
                    std::span<const octulip::ext::flight::TelemetrySample>{dump_samples});
                const std::size_t written = dumper.dump_span(bytes);
                dumper.close();
                std::printf("[FLIGHT RECORDER] sent=%llu persisted=%llu dropped=%llu | dump=%s (%zu B)\n",
                            (unsigned long long)flight_recorder.sent_count(),
                            (unsigned long long)flight_recorder.persisted_count(),
                            (unsigned long long)flight_recorder.dropped_count(),
                            dump_path.c_str(), written);
            } else {
                std::fprintf(stderr, "[FLIGHT RECORDER] ERROR: failed to open '%s'\n", dump_path.c_str());
            }
        }
#elif 1
        if (!dump_path.empty()) {
            std::printf("[FLIGHT RECORDER] Not compiled in (public octulip-core build without extensions/flight_telemetry)\n");
        }
#endif
        std::fflush(stdout);
    }

    for (int i = 0; i < 3; ++i) mj_deleteData(runners[i].data);
    mj_deleteModel(model);
#if defined(_WIN32)
    if (!headless) WSACleanup();
    timeEndPeriod(1);
#endif
    return 0;
}
