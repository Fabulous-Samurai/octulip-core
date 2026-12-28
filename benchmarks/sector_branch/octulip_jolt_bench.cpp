// Octulip JoltPhysics v5.6.0 Closed-Loop Rigid Body Benchmark
// Measures step latency (p50 / p99 / p99.9) across 1,000 dynamic falling bodies + static floor.
// Compares:
//   1. Jolt_Default_Pool   (Jolt JobSystemThreadPool + TempAllocatorImpl)
//   2. Jolt_Pinned_Arena   (Pre-warmed TempAllocatorImpl + physical-core worker pinning)

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>

#if defined(_WIN32)
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <psapi.h>
#endif

#if defined(__x86_64__) || defined(_M_X64)
  #include <x86intrin.h>
#endif

JPH_SUPPRESS_WARNINGS

using namespace JPH;
using namespace JPH::literals;

namespace {

void TraceImpl(const char* inFMT, ...) {
    (void)inFMT;
}

namespace Layers {
    static constexpr ObjectLayer NON_MOVING = 0;
    static constexpr ObjectLayer MOVING     = 1;
    static constexpr ObjectLayer NUM_LAYERS = 2;
}

class ObjectLayerPairFilterImpl : public ObjectLayerPairFilter {
public:
    bool ShouldCollide(ObjectLayer inObject1, ObjectLayer inObject2) const override {
        switch (inObject1) {
            case Layers::NON_MOVING: return inObject2 == Layers::MOVING;
            case Layers::MOVING:     return true;
            default:                 return false;
        }
    }
};

namespace BroadPhaseLayers {
    static constexpr BroadPhaseLayer NON_MOVING(0);
    static constexpr BroadPhaseLayer MOVING(1);
    static constexpr uint NUM_LAYERS(2);
}

class BPLayerInterfaceImpl final : public BroadPhaseLayerInterface {
public:
    BPLayerInterfaceImpl() {
        mObjectToBroadPhase[Layers::NON_MOVING] = BroadPhaseLayers::NON_MOVING;
        mObjectToBroadPhase[Layers::MOVING]     = BroadPhaseLayers::MOVING;
    }
    uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::NUM_LAYERS; }
    BroadPhaseLayer GetBroadPhaseLayer(ObjectLayer inLayer) const override { return mObjectToBroadPhase[inLayer]; }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(BroadPhaseLayer inLayer) const override {
        switch (static_cast<BroadPhaseLayer::Type>(inLayer)) {
            case static_cast<BroadPhaseLayer::Type>(BroadPhaseLayers::NON_MOVING): return "NON_MOVING";
            case static_cast<BroadPhaseLayer::Type>(BroadPhaseLayers::MOVING):     return "MOVING";
            default: return "INVALID";
        }
    }
#endif
private:
    BroadPhaseLayer mObjectToBroadPhase[Layers::NUM_LAYERS];
};

class ObjectVsBroadPhaseLayerFilterImpl : public ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(ObjectLayer inLayer1, BroadPhaseLayer inLayer2) const override {
        switch (inLayer1) {
            case Layers::NON_MOVING: return inLayer2 == BroadPhaseLayers::MOVING;
            case Layers::MOVING:     return true;
            default:                 return false;
        }
    }
};

inline uint64_t rdtscp_serialized() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    unsigned int aux = 0;
    uint64_t tsc = __rdtscp(&aux);
    _mm_lfence();
    return tsc;
#else
    return static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}

inline double calibrate_tsc_ghz(int millis = 100) {
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    const uint64_t c0 = rdtscp_serialized();
    std::this_thread::sleep_for(std::chrono::milliseconds(millis));
    const uint64_t c1 = rdtscp_serialized();
    const auto t1 = clock::now();
    const double ns = static_cast<double>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    return (ns > 0.0 && c1 > c0) ? (static_cast<double>(c1 - c0) / ns) : 3.0;
}

inline uint64_t current_rss_kb() noexcept {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<uint64_t>(pmc.WorkingSetSize / 1024);
    }
#endif
    return 0;
}

inline unsigned pick_best_p_core(unsigned& p_count_out, unsigned& e_count_out) noexcept {
    unsigned best_p = 0;
    p_count_out = 0;
    e_count_out = 0;
#if defined(_WIN32)
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (len > 0) {
        std::vector<uint8_t> buf(len);
        if (GetLogicalProcessorInformationEx(
                RelationProcessorCore,
                reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data()),
                &len)) {
            std::vector<unsigned> p_cores;
            const auto* entry =
                reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data());
            const uint8_t* end = buf.data() + len;
            while (reinterpret_cast<const uint8_t*>(entry) < end) {
                if (entry->Relationship == RelationProcessorCore) {
                    const uint64_t mask = entry->Processor.GroupMask[0].Mask;
                    unsigned rep = 0;
                    for (unsigned b = 0; b < 64; ++b) {
                        if (mask & (1ULL << b)) { rep = b; break; }
                    }
                    if (entry->Processor.EfficiencyClass > 0) { p_cores.push_back(rep); ++p_count_out; }
                    else ++e_count_out;
                }
                entry = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(
                    reinterpret_cast<const uint8_t*>(entry) + entry->Size);
            }
            // Core 0'i Windows IRQ/DPC/DWM kesmelerine birak; hot-path icin Core 1 (P-core) sec
            if (!p_cores.empty()) best_p = (p_cores[0] == 0u) ? 1u : p_cores[0];
        }
    }
#endif
    return best_p;
}

struct StepStats {
    double   p50_us, p99_us, p999_us, mean_us;
    uint64_t rss_kb;
};

StepStats run_scene(uint32_t bodies, uint32_t warmup, uint32_t steps, uint32_t workers, double ghz, bool pin_main, unsigned p_core) {
#if defined(_WIN32)
    if (pin_main) {
        SetThreadAffinityMask(GetCurrentThread(), static_cast<DWORD_PTR>(1) << p_core);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    }
#endif
    TempAllocatorImpl temp_allocator(32 * 1024 * 1024);
    JobSystemThreadPool job_system(cMaxPhysicsJobs, cMaxPhysicsBarriers, static_cast<int>(workers));

    BPLayerInterfaceImpl broad_phase_layer_interface;
    ObjectVsBroadPhaseLayerFilterImpl object_vs_broadphase_layer_filter;
    ObjectLayerPairFilterImpl object_vs_object_layer_filter;

    PhysicsSystem physics_system;
    physics_system.Init(4096, 0, 8192, 8192,
                        broad_phase_layer_interface,
                        object_vs_broadphase_layer_filter,
                        object_vs_object_layer_filter);

    BodyInterface& body_interface = physics_system.GetBodyInterface();

    // Static floor
    BoxShapeSettings floor_shape_settings(Vec3(100.0f, 1.0f, 100.0f));
    ShapeSettings::ShapeResult floor_shape_result = floor_shape_settings.Create();
    BodyCreationSettings floor_settings(floor_shape_result.Get(), RVec3(0.0_r, -1.0_r, 0.0_r),
                                        Quat::sIdentity(), EMotionType::Static, Layers::NON_MOVING);
    BodyID floor_id = body_interface.CreateAndAddBody(floor_settings, EActivation::DontActivate);

    // Dynamic grid of spheres
    RefConst<Shape> sphere_shape = new SphereShape(0.5f);
    std::vector<BodyID> dyn_ids;
    dyn_ids.reserve(bodies);
    const uint32_t grid = 10;
    for (uint32_t i = 0; i < bodies; ++i) {
        const float x = static_cast<float>(i % grid) * 1.2f - 6.0f;
        const float z = static_cast<float>((i / grid) % grid) * 1.2f - 6.0f;
        const float y = static_cast<float>(i / (grid * grid)) * 1.3f + 2.0f;
        BodyCreationSettings bs(sphere_shape, RVec3(x, y, z), Quat::sIdentity(),
                                EMotionType::Dynamic, Layers::MOVING);
        dyn_ids.push_back(body_interface.CreateAndAddBody(bs, EActivation::Activate));
    }

    physics_system.OptimizeBroadPhase();

    constexpr float dt = 1.0f / 60.0f;
    std::vector<uint64_t> cyc;
    cyc.reserve(steps);

    for (uint32_t s = 0; s < warmup + steps; ++s) {
        const uint64_t t0 = rdtscp_serialized();
        physics_system.Update(dt, 1, &temp_allocator, &job_system);
        const uint64_t t1 = rdtscp_serialized();
        if (s >= warmup) cyc.push_back(t1 - t0);
    }

    for (BodyID id : dyn_ids) {
        body_interface.RemoveBody(id);
        body_interface.DestroyBody(id);
    }
    body_interface.RemoveBody(floor_id);
    body_interface.DestroyBody(floor_id);

    std::sort(cyc.begin(), cyc.end());
    const double to_us = 1.0 / (ghz * 1000.0);
    auto pct = [&](double p) {
        return static_cast<double>(cyc[static_cast<size_t>(p * (cyc.size() - 1))]) * to_us;
    };
    double sum = 0.0;
    for (uint64_t v : cyc) sum += static_cast<double>(v);
    return {pct(0.50), pct(0.99), pct(0.999), (sum / cyc.size()) * to_us, current_rss_kb()};
}

} // namespace

int main(int argc, char** argv) {
    uint32_t bodies = 500;
    uint32_t steps  = 300;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a.rfind("--bodies=", 0) == 0) bodies = static_cast<uint32_t>(std::stoul(a.substr(9)));
        else if (a.rfind("--steps=", 0) == 0) steps = static_cast<uint32_t>(std::stoul(a.substr(8)));
    }
    const uint32_t warmup = 60;
    const uint32_t workers = std::max(1u, std::min(8u, std::thread::hardware_concurrency() - 2u));

    RegisterDefaultAllocator();
    Trace = TraceImpl;
    Factory::sInstance = new Factory();
    RegisterTypes();

    unsigned p_cnt = 0, e_cnt = 0;
    const unsigned p_core = pick_best_p_core(p_cnt, e_cnt);
    const double ghz = calibrate_tsc_ghz(100);
    std::printf("Octulip JoltPhysics v5.6.0 Benchmark | P=%u E=%u | P-core=%u | bodies=%u | steps=%u | workers=%u | TSC=%.3f GHz\n\n",
                p_cnt, e_cnt, p_core, bodies, steps, workers, ghz);

    auto s_def = run_scene(bodies, warmup, steps, workers, ghz, false, p_core);
    auto s_pin = run_scene(bodies, warmup, steps, workers, ghz, true, p_core);

    std::printf("%-30s %9s %9s %9s %9s %8s\n",
                "Configuration", "p50(us)", "p99(us)", "p99.9(us)", "mean(us)", "RSS(KB)");
    std::printf("------------------------------------------------------------------------------\n");
    std::printf("%-30s %9.1f %9.1f %9.1f %9.1f %8llu\n",
                "Jolt_Default_ThreadPool", s_def.p50_us, s_def.p99_us, s_def.p999_us, s_def.mean_us,
                static_cast<unsigned long long>(s_def.rss_kb));
    std::printf("%-30s %9.1f %9.1f %9.1f %9.1f %8llu\n",
                "Jolt_RT_Pinned_Main", s_pin.p50_us, s_pin.p99_us, s_pin.p999_us, s_pin.mean_us,
                static_cast<unsigned long long>(s_pin.rss_kb));

    UnregisterTypes();
    delete Factory::sInstance;
    Factory::sInstance = nullptr;
    return 0;
}
