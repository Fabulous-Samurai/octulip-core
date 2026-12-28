cmake_minimum_required(VERSION 3.30)
project(OctulipSectorBench LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

# 1. Microsoft mimalloc v3.7.2 (MI_OVERRIDE=OFF: global malloc baseline'ini bozmaz)
set(MI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(MI_BUILD_TESTS  OFF CACHE BOOL "" FORCE)
set(MI_BUILD_OBJECT OFF CACHE BOOL "" FORCE)
set(MI_OVERRIDE     OFF CACHE BOOL "" FORCE)
set(MI_STATS        OFF CACHE BOOL "" FORCE)
set(MI_PROFILE      OFF CACHE BOOL "" FORCE)
FetchContent_Declare(mimalloc
    GIT_REPOSITORY https://github.com/microsoft/mimalloc.git
    GIT_TAG        v3.7.2
    GIT_SHALLOW    TRUE)

# 2. moodycamel::ConcurrentQueue v1.0.5
FetchContent_Declare(concurrentqueue
    GIT_REPOSITORY https://github.com/cameron314/concurrentqueue.git
    GIT_TAG        v1.0.5
    GIT_SHALLOW    TRUE)

# 3. spdlog v1.17.0
set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG        v1.17.0
    GIT_SHALLOW    TRUE)

# 4. EnTT v3.16.0 (header-only ECS)
FetchContent_Declare(entt
    GIT_REPOSITORY https://github.com/skypjack/entt.git
    GIT_TAG        v3.16.0
    GIT_SHALLOW    TRUE)

# 5. Flecs v4.2.0 (archetype ECS)
set(FLECS_STATIC ON  CACHE BOOL "" FORCE)
set(FLECS_SHARED OFF CACHE BOOL "" FORCE)
set(FLECS_TESTS  OFF CACHE BOOL "" FORCE)
set(FLECS_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(flecs
    GIT_REPOSITORY https://github.com/SanderMertens/flecs.git
    GIT_TAG        v4.2.0
    GIT_SHALLOW    TRUE)

# 6. JoltPhysics v5.6.0 (multi-core rigid body physics)
set(TARGET_UNIT_TESTS       OFF CACHE BOOL "" FORCE)
set(TARGET_HELLO_WORLD      OFF CACHE BOOL "" FORCE)
set(TARGET_PERFORMANCE_TEST OFF CACHE BOOL "" FORCE)
set(TARGET_SAMPLES          OFF CACHE BOOL "" FORCE)
set(TARGET_VIEWER           OFF CACHE BOOL "" FORCE)
set(OVERRIDE_CXX_FLAGS      OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS     OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(JPH_USE_DX12            OFF CACHE BOOL "" FORCE)
set(JPH_USE_VK              OFF CACHE BOOL "" FORCE)
set(JPH_USE_MTL             OFF CACHE BOOL "" FORCE)
FetchContent_Declare(JoltPhysics
    GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
    GIT_TAG        v5.6.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  Build)

# 7. Quill v14.1.0 (ultra-low-latency async logger for non-strawman baseline)
set(QUILL_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(QUILL_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
FetchContent_Declare(quill
    GIT_REPOSITORY https://github.com/odygrd/quill.git
    GIT_TAG        v14.1.0
    GIT_SHALLOW    TRUE)

FetchContent_MakeAvailable(mimalloc concurrentqueue spdlog entt flecs JoltPhysics quill)

add_executable(octulip_one_shot_bench octulip_one_shot_bench.cpp)

target_include_directories(octulip_one_shot_bench PRIVATE
    ${concurrentqueue_SOURCE_DIR}
)

target_link_libraries(octulip_one_shot_bench PRIVATE
    mimalloc-static
    concurrentqueue
    spdlog::spdlog
)

set(MUJOCO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/mujoco")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/octulip_mujoco_bench.cpp")
add_executable(octulip_mujoco_bench octulip_mujoco_bench.cpp)
target_include_directories(octulip_mujoco_bench PRIVATE
    ${concurrentqueue_SOURCE_DIR}
    ${MUJOCO_DIR}/include
)
target_link_libraries(octulip_mujoco_bench PRIVATE
    ${MUJOCO_DIR}/lib/mujoco.lib
    mimalloc-static
    concurrentqueue
    spdlog::spdlog
    psapi
)
target_compile_options(octulip_mujoco_bench PRIVATE -O3 -march=native -Wall -Wextra)
add_custom_command(TARGET octulip_mujoco_bench POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${MUJOCO_DIR}/bin/mujoco.dll" $<TARGET_FILE_DIR:octulip_mujoco_bench>
)
endif()

# --- HFT Limit Order Book Benchmark ---
# NOT: Benchmark'lar ABOVE_NORMAL oncelik ve busy-spin kullanir. Windows arayuzunun
# takilmamasi icin `ninja -j` derlemesi veya `ctest -j` ile ayni anda calistirmayin.
add_executable(octulip_hft_lob_bench octulip_hft_lob_bench.cpp)
target_include_directories(octulip_hft_lob_bench PRIVATE
    ${concurrentqueue_SOURCE_DIR}
)
target_link_libraries(octulip_hft_lob_bench PRIVATE
    mimalloc-static
    concurrentqueue
    spdlog::spdlog
    quill::quill
)
if(WIN32)
    target_link_libraries(octulip_hft_lob_bench PRIVATE psapi)
else()
    target_link_libraries(octulip_hft_lob_bench PRIVATE pthread)
endif()
target_compile_options(octulip_hft_lob_bench PRIVATE -O3 -march=native -Wall -Wextra)

# --- Isolated Sparse vs Dense LOB Benchmark (Linear vs 2L Bitmap) ---
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/octulip_sparse_lob_bench.cpp")
add_executable(octulip_sparse_lob_bench octulip_sparse_lob_bench.cpp)
if(WIN32)
    target_link_libraries(octulip_sparse_lob_bench PRIVATE psapi)
else()
    target_link_libraries(octulip_sparse_lob_bench PRIVATE pthread)
endif()
target_compile_options(octulip_sparse_lob_bench PRIVATE -O3 -march=native -Wall -Wextra)
endif()

# --- Octulip ECS vs EnTT v3.16.0 vs Flecs v4.2.0 ---
add_executable(octulip_ecs_vs_entt_flecs octulip_ecs_vs_entt_flecs.cpp)
target_link_libraries(octulip_ecs_vs_entt_flecs PRIVATE
    EnTT::EnTT
    flecs::flecs_static
)
if(WIN32)
    target_link_libraries(octulip_ecs_vs_entt_flecs PRIVATE psapi)
endif()
target_compile_options(octulip_ecs_vs_entt_flecs PRIVATE -O3 -march=native -Wall -Wextra)

# --- JoltPhysics v5.6.0 Benchmark ---
add_executable(octulip_jolt_bench octulip_jolt_bench.cpp)
target_link_libraries(octulip_jolt_bench PRIVATE Jolt)
if(WIN32)
    target_link_libraries(octulip_jolt_bench PRIVATE psapi)
endif()
target_compile_options(octulip_jolt_bench PRIVATE -O3 -march=native -Wall -Wextra)

# --- Pure C++26 + MuJoCo 4.1.0 3-Stack Autonomous Slalom Race Server ---
if(WIN32 AND EXISTS "${MUJOCO_DIR}/lib/mujoco.lib")
    set(OCTULIP_RACE_MUJOCO_LIB "${MUJOCO_DIR}/lib/mujoco.lib")
else()
    find_library(OCTULIP_RACE_MUJOCO_LIB NAMES mujoco HINTS "${MUJOCO_DIR}/lib" /usr/local/lib)
endif()

if(OCTULIP_RACE_MUJOCO_LIB AND EXISTS "${MUJOCO_DIR}/include/mujoco/mujoco.h")
    add_executable(octulip_mujoco_race_server octulip_mujoco_race_server.cpp)
    target_include_directories(octulip_mujoco_race_server PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../.."
        "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
        ${concurrentqueue_SOURCE_DIR}
        ${MUJOCO_DIR}/include
    )
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../extensions/flight_telemetry/include/octulip/ext/flight_recorder.hpp")
        target_include_directories(octulip_mujoco_race_server PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/../../extensions/flight_telemetry/include"
        )
    endif()
    target_link_libraries(octulip_mujoco_race_server PRIVATE
        ${OCTULIP_RACE_MUJOCO_LIB}
        mimalloc-static
        concurrentqueue
    )
    if(WIN32)
        target_link_libraries(octulip_mujoco_race_server PRIVATE ws2_32 winmm psapi)
        if(EXISTS "${MUJOCO_DIR}/bin/mujoco.dll")
            add_custom_command(TARGET octulip_mujoco_race_server POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${MUJOCO_DIR}/bin/mujoco.dll" $<TARGET_FILE_DIR:octulip_mujoco_race_server>
            )
        endif()
    else()
        target_link_libraries(octulip_mujoco_race_server PRIVATE pthread)
    endif()
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        target_compile_options(octulip_mujoco_race_server PRIVATE -O3 -maes -mpclmul -mavx2 -mfma -Wall -Wextra)
    else()
        target_compile_options(octulip_mujoco_race_server PRIVATE -O3 -Wall -Wextra)
    endif()
else()
    message(STATUS "MuJoCo library/headers not found in ${MUJOCO_DIR}; skipping octulip_mujoco_race_server")
endif()

if(WIN32)
    target_link_libraries(octulip_one_shot_bench PRIVATE psapi)
else()
    target_link_libraries(octulip_one_shot_bench PRIVATE pthread)
endif()

if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(octulip_one_shot_bench PRIVATE /O2 /arch:AVX2 /W4)
else()
    target_compile_options(octulip_one_shot_bench PRIVATE -O3 -march=native -Wall -Wextra)
endif()
