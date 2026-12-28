ECS — Real Parallel Dispatch Over Dense Arenas
The design
Components for a pool live contiguously in a dense arena: entity index ioccupies bytes [i * stride, (i+1) * stride) inside a chain of supervisorbanks (~16KB each). No sparse maps, no pointer chasing — dispatch is astraightline memory walk.

Dispatch splits the arena into chunks of at most 256 components and submitsone task per chunk to the Work-Stealing runtime (round-robin across workers).Chunks write to disjoint memory, so parallel writes are safe without locks.

The data pointer your system receives points directly into bank memory.No staging, no marshaling — C++, C#, and the memory supervisor all see thesame bytes.

C++ usage
// SetupOctulipEngineHandle engine = octulip_engine_create();octulip_engine_init(engine);OctulipEcsHandle ecs = octulip_ecs_create_registry(engine);// Entities + components (stride locked on first write)uint64_t e = octulip_ecs_create_entity(ecs, 0);const float pos[3] = { x, y, z };octulip_ecs_set_component(ecs, e, pos, sizeof(pos));// Parallel system — blocks until all chunks completeoctulip_ecs_dispatch_system(runtime, ecs, 0, 12, MoveObjectsSystem);void MoveObjectsSystem(void* data, uint32_t count, uint32_t worker_id) {    auto* p = static_cast<float*>(data);    for (uint32_t i = 0; i < count; ++i) {        p[i*3+0] += vx; p[i*3+1] += vy; p[i*3+2] += vz;    }}
C# usage (Unity)
See Unity/Samples~/EcsDispatchDemo/EcsDispatchDemo.cs in the package.Summary:

octulip.EcsDispatch(ecs, pool: 0, componentSize: 12, MoveSystem);[AOT.MonoPInvokeCallback(typeof(Octulip.Bridge.EcsSystemDelegate))]static void MoveSystem(IntPtr data, uint count, uint workerId) {    unsafe {        float* p = (float*)data;        for (uint i = 0; i < count; ++i) { /* ... */ }    }}
Unity requires "Allow 'unsafe' Code" enabled (Project Settings > Player).

Contracts
component_size = 0 -> uses the arena's registered stride.
A mismatched stride is REJECTED (no silent corruption).
Unwritten slots read as zero.
One component type (stride) per pool — heterogeneous components belong indifferent pools.
reset/destruction returns banks to the supervisor — no leaks.
Measured performance
1000-component dispatch over 8 workers: ~1-2us total distribution cost(idle RTT p99 = 0.75us per chunk handoff). The SIMD kinematic kernel overbank-resident data: 1712 M entity/s (L1-resident ceiling — see DETERMINISM.mdfor why field scenarios are bandwidth-bound).
