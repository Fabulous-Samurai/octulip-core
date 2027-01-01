cmake_minimum_required(VERSION 3.31...4.5)

project(octulip_microbench LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT TARGET octulip_core)
    set(OCTULIP_HEADER_ONLY ON CACHE BOOL "Build only the zero-dependency header-only octulip_core target" FORCE)
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../.." "${CMAKE_CURRENT_BINARY_DIR}/octulip_core_dep" EXCLUDE_FROM_ALL)
endif()

include(FetchContent)

# 1. rigtorp/SPSCQueue v1.1 (header-only; SOURCE_SUBDIR include avoids pulling SPSCQueue tests)
FetchContent_Declare(
    spscqueue
    GIT_REPOSITORY https://github.com/rigtorp/SPSCQueue.git
    GIT_TAG        v1.1
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  include
)
FetchContent_MakeAvailable(spscqueue)

if(NOT TARGET rigtorp_spscqueue)
    add_library(rigtorp_spscqueue INTERFACE)
    target_include_directories(rigtorp_spscqueue SYSTEM INTERFACE "${spscqueue_SOURCE_DIR}/include")
endif()

# 2. HdrHistogram_c 0.11.8 (static core library only; no zlib / test programs)
set(HDR_HISTOGRAM_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(HDR_HISTOGRAM_BUILD_SHARED   OFF CACHE BOOL "" FORCE)
set(HDR_HISTOGRAM_BUILD_STATIC   ON  CACHE BOOL "" FORCE)
set(HDR_LOG_REQUIRED             OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    hdr_histogram
    GIT_REPOSITORY https://github.com/HdrHistogram/HdrHistogram_c.git
    GIT_TAG        0.11.8
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(hdr_histogram)

# Shared compile options for microbenchmark binaries (zero dependency on DuckDB/SQLite/Highway)
add_library(octulip_microbench_flags INTERFACE)
target_compile_definitions(octulip_microbench_flags INTERFACE OCTULIP_HAS_DUCKDB_C_API=0)
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(octulip_microbench_flags INTERFACE
        /W4 /permissive- /Zc:preprocessor /utf-8 /arch:AVX2
        $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:/O2>
    )
else()
    target_compile_options(octulip_microbench_flags INTERFACE
        -Wall -Wextra -Wpedantic
        $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-O3>
    )
endif()

# Benchmark 1: octulip::storage::SpscRing vs rigtorp::SPSCQueue
add_executable(bench_spsc_vs_rigtorp bench_spsc_vs_rigtorp.cpp)
target_include_directories(bench_spsc_vs_rigtorp SYSTEM PRIVATE "${hdr_histogram_SOURCE_DIR}/include")
target_link_libraries(bench_spsc_vs_rigtorp PRIVATE
    octulip_core
    rigtorp_spscqueue
    hdr_histogram_static
    octulip_microbench_flags
)

# Benchmark 2: octulip::telemetry::Seqlock vs std::mutex vs std::shared_mutex
add_executable(bench_seqlock bench_seqlock.cpp)
target_include_directories(bench_seqlock SYSTEM PRIVATE "${hdr_histogram_SOURCE_DIR}/include")
target_link_libraries(bench_seqlock PRIVATE
    octulip_core
    hdr_histogram_static
    octulip_microbench_flags
)

# Benchmark 3: OctahedralMemorySupervisor (7-CAS MPMC) vs SpscTulipSupervisor (0-CAS RMW-Free)
add_executable(bench_tulip_mpmc_vs_rmw_free bench_tulip_mpmc_vs_rmw_free.cpp)
target_include_directories(bench_tulip_mpmc_vs_rmw_free SYSTEM PRIVATE "${hdr_histogram_SOURCE_DIR}/include")
target_link_libraries(bench_tulip_mpmc_vs_rmw_free PRIVATE
    octulip_core
    hdr_histogram_static
    octulip_microbench_flags
)

# Benchmark 4: octulip::telemetry::SingleHopRing<56B> vs rigtorp::SPSCQueue<56B>
add_executable(bench_single_hop_vs_rigtorp bench_single_hop_vs_rigtorp.cpp)
target_include_directories(bench_single_hop_vs_rigtorp SYSTEM PRIVATE "${hdr_histogram_SOURCE_DIR}/include")
target_link_libraries(bench_single_hop_vs_rigtorp PRIVATE
    octulip_core
    rigtorp_spscqueue
    hdr_histogram_static
    octulip_microbench_flags
)
