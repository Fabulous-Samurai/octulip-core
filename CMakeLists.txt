cmake_minimum_required(VERSION 3.31...4.5)

project(Octulip VERSION 2.6.0 LANGUAGES C CXX)



# C++26 ve C23 Standardı

set(CMAKE_CXX_STANDARD 26)

set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_CXX_EXTENSIONS OFF)



set(CMAKE_C_STANDARD 23)

set(CMAKE_C_STANDARD_REQUIRED ON)



# clangd / IDE entegrasyonu: derleme komutlari JSON'u (Ninja/Make generator)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)



# ---------------------------------------------------------------------------

# 1. DERLEYİCİ AYARLARI (Platform Bağımsız)

# ---------------------------------------------------------------------------

add_library(octulip_compiler_flags INTERFACE)


option(OCTULIP_ENABLE_NATIVE_ARCH "Enable -march=native on non-cross-compiled x86_64 builds" OFF)

option(OCTULIP_ENABLE_RTSAN "Enable Clang 20+ RealtimeSanitizer (-fsanitize=realtime)" OFF)
if(OCTULIP_ENABLE_RTSAN)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS "20.0")
    message(FATAL_ERROR "OCTULIP_ENABLE_RTSAN requires Clang 20.0 or higher.")
  endif()
  target_compile_options(octulip_compiler_flags INTERFACE -fsanitize=realtime)
  target_link_options(octulip_compiler_flags INTERFACE -fsanitize=realtime)
endif()


if(MSVC)

  target_compile_options(octulip_compiler_flags INTERFACE

        /W4 /permissive- /Zc:preprocessor /utf-8 /arch:AVX2

    )

else()

  target_compile_options(octulip_compiler_flags INTERFACE

        -Wall -Wextra -Wpedantic

        $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>>:-O3>

    )



  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")

    target_compile_options(octulip_compiler_flags INTERFACE -Wno-interference-size)

  endif()



  if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")

    include(CheckCXXCompilerFlag)

    check_cxx_compiler_flag("-march=native" OCTULIP_HAS_MARCH_NATIVE)

    if(OCTULIP_ENABLE_NATIVE_ARCH AND NOT CMAKE_CROSSCOMPILING AND OCTULIP_HAS_MARCH_NATIVE)

      target_compile_options(octulip_compiler_flags INTERFACE -march=native)

    else()

      target_compile_options(octulip_compiler_flags INTERFACE -maes -mpclmul -mavx2 -mfma)

    endif()

  elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")

    target_compile_options(octulip_compiler_flags INTERFACE -march=armv8-a+simd+crypto)

  endif()

endif()


if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(octulip_compiler_flags INTERFACE Threads::Threads)
endif()

# ---------------------------------------------------------------------------
# 1b. HEADER-ONLY & EXPERIMENTAL SEAM OPTIONS (Phase 4)
# ---------------------------------------------------------------------------
if(PROJECT_IS_TOP_LEVEL)
  set(_octulip_header_only_default OFF)
else()
  set(_octulip_header_only_default ON)
endif()
option(OCTULIP_HEADER_ONLY
       "Build only the zero-dependency header-only octulip_core target"
       ${_octulip_header_only_default})
option(OCTULIP_BUILD_SHARED
       "Build shared octulip library even when OCTULIP_HEADER_ONLY is ON"
       OFF)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ai/bandit.hpp" AND NOT OCTULIP_HEADER_ONLY)
  set(_octulip_experimental_default ON)
else()
  set(_octulip_experimental_default OFF)
endif()
option(OCTULIP_ENABLE_EXPERIMENTAL
       "Enable experimental AI, colony, and GPU modules"
       ${_octulip_experimental_default})
if(OCTULIP_ENABLE_EXPERIMENTAL AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ai/bandit.hpp")
  message(STATUS "ai/bandit.hpp not found; disabling OCTULIP_ENABLE_EXPERIMENTAL")
  set(OCTULIP_ENABLE_EXPERIMENTAL OFF CACHE BOOL "Enable experimental AI, colony, and GPU modules" FORCE)
endif()

option(OCTULIP_ENABLE_EXPERIMENTAL_HYBRID_STUB
       "Enable legacy HybridDatabaseEngine routing stub tests"
       OFF)
if(OCTULIP_ENABLE_EXPERIMENTAL_HYBRID_STUB AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/storage/hybrid_engine.hpp")
  set(_octulip_hybrid_stub_enabled 1)
else()
  set(_octulip_hybrid_stub_enabled 0)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

target_compile_definitions(octulip_compiler_flags INTERFACE
    OCTULIP_ENABLE_EXPERIMENTAL=$<IF:$<BOOL:${OCTULIP_ENABLE_EXPERIMENTAL}>,1,0>
    OCTULIP_ENABLE_EXPERIMENTAL_HYBRID_STUB=${_octulip_hybrid_stub_enabled}
)

# Zero-dependency header-only core target (for downstream robotics / ROS 2 / C++ consumers)
add_library(octulip_core INTERFACE)
add_library(Octulip::octulip_core ALIAS octulip_core)
target_include_directories(octulip_core INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/octulip>
)
target_compile_features(octulip_core INTERFACE cxx_std_26)
target_compile_definitions(octulip_core INTERFACE
    OCTULIP_ENABLE_EXPERIMENTAL=$<IF:$<BOOL:${OCTULIP_ENABLE_EXPERIMENTAL}>,1,0>
)
if(NOT WIN32)
  target_link_libraries(octulip_core INTERFACE Threads::Threads)
endif()

if(NOT OCTULIP_HEADER_ONLY OR OCTULIP_BUILD_SHARED)

# ---------------------------------------------------------------------------

# 1c. WINDOWS SDK / CLANG INTRINSIC UYUM KATMANI

# ---------------------------------------------------------------------------

if(WIN32 AND (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang"))

  target_compile_options(octulip_compiler_flags INTERFACE

      "-include${CMAKE_CURRENT_SOURCE_DIR}/core/win_compat.h")

endif()



# ---------------------------------------------------------------------------

# 2. DIŞ BAĞIMLILIKLAR

# ---------------------------------------------------------------------------

find_package(hwy CONFIG QUIET)

if(TARGET hwy::hwy)

  set(HWY_TARGET hwy::hwy)

elseif(TARGET hwy)

  set(HWY_TARGET hwy)

else()

  find_path(HIGHWAY_INCLUDE_DIR NAMES hwy/highway.h)

  find_library(HIGHWAY_LIBRARY NAMES hwy)

  if(HIGHWAY_INCLUDE_DIR AND HIGHWAY_LIBRARY)

    add_library(octulip_highway INTERFACE IMPORTED)

    target_include_directories(octulip_highway INTERFACE ${HIGHWAY_INCLUDE_DIR})

    target_link_libraries(octulip_highway INTERFACE ${HIGHWAY_LIBRARY})

    set(HWY_TARGET octulip_highway)

  else()

    message(FATAL_ERROR "Google Highway (hwy) bulunamadi! Lutfen vcpkg veya MSYS2 uzerinden kurun.")

  endif()

endif()



find_package(OpenMP)

add_library(octulip_openmp_flags INTERFACE)

if(OpenMP_CXX_FOUND)

  target_link_libraries(octulip_openmp_flags INTERFACE OpenMP::OpenMP_CXX)

endif()



find_package(SQLite3 REQUIRED)
if(TARGET SQLite::SQLite3 AND NOT TARGET SQLite3::SQLite3)
  add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
endif()

find_library(DUCKDB_LIB NAMES duckdb HINTS "$ENV{USERPROFILE}/.local/duckdb/lib" REQUIRED)

find_path(DUCKDB_INCLUDE_DIR NAMES duckdb.h HINTS "$ENV{USERPROFILE}/.local/duckdb/include")



# ---------------------------------------------------------------------------

# SANITIZER DESTEĞİ

# ---------------------------------------------------------------------------

option(OCTULIP_ENABLE_SANITIZERS "Enable Address and Undefined Sanitizers" OFF)

option(OCTULIP_ENABLE_TSAN "Enable ThreadSanitizer instead of ASan (GNU/Clang only)" OFF)

# ---------------------------------------------------------------------------
# TRACY PROFILER DESTEĞİ (Varsayılan OFF — Sıfır Runtime / Binary Overhead)
# ---------------------------------------------------------------------------
option(OCTULIP_ENABLE_TRACY "Enable Tracy Profiler instrumentation (OFF by default)" OFF)

if(OCTULIP_ENABLE_TRACY)
  include(FetchContent)
  set(TRACY_ENABLE ON CACHE BOOL "Enable Tracy profiling" FORCE)
  set(TRACY_ON_DEMAND ON CACHE BOOL "Tracy on-demand mode" FORCE)
  set(TRACY_ONLY_LOCALHOST ON CACHE BOOL "Restrict Tracy to localhost" FORCE)
  set(TRACY_NO_BROADCAST ON CACHE BOOL "Disable Tracy UDP broadcast" FORCE)
  FetchContent_Declare(
      tracy
      GIT_REPOSITORY https://github.com/wolfpld/tracy.git
      GIT_TAG v0.11.1
      GIT_SHALLOW TRUE
  )
  FetchContent_MakeAvailable(tracy)
  target_compile_definitions(octulip_compiler_flags INTERFACE TRACY_ENABLE)
  target_link_libraries(octulip_compiler_flags INTERFACE Tracy::TracyClient)
  message(STATUS "Tracy Profiler aktif (TRACY_ENABLE=ON, on-demand, localhost-only)...")
endif()



if(OCTULIP_ENABLE_SANITIZERS AND OCTULIP_ENABLE_TSAN)
  message(FATAL_ERROR "OCTULIP_ENABLE_SANITIZERS (ASan+UBSan) and OCTULIP_ENABLE_TSAN cannot be enabled simultaneously.")
endif()

if(OCTULIP_ENABLE_TSAN)
  if(MSVC)
    message(FATAL_ERROR "OCTULIP_ENABLE_TSAN is only supported on GNU/Clang toolchains.")
  endif()
  message(STATUS "ThreadSanitizer aktif...")
  set(SANITIZER_FLAGS -fsanitize=thread -fno-omit-frame-pointer -g)
  target_compile_options(octulip_compiler_flags INTERFACE ${SANITIZER_FLAGS})
  target_link_options(octulip_compiler_flags INTERFACE ${SANITIZER_FLAGS})
elseif(OCTULIP_ENABLE_SANITIZERS)
  if(MSVC)
    message(STATUS "MSVC ASan aktif ediliyor...")
    target_compile_options(octulip_compiler_flags INTERFACE /fsanitize=address)
    target_link_options(octulip_compiler_flags INTERFACE /fsanitize=address)
  else()
    message(STATUS "AddressSanitizer + UBSan aktif...")
    set(SANITIZER_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -g)
    target_compile_options(octulip_compiler_flags INTERFACE ${SANITIZER_FLAGS})
    target_link_options(octulip_compiler_flags INTERFACE ${SANITIZER_FLAGS})
  endif()
endif()



# ---------------------------------------------------------------------------
# 2b. OPEN-CORE & MODULAR FEATURE OPTIONS
# ---------------------------------------------------------------------------
option(OCTULIP_ENABLE_LICENSING "Enable commercial LicenseManager in C-API" ON)
if(OCTULIP_ENABLE_LICENSING AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/security/license_manager.hpp")
  message(STATUS "security/license_manager.hpp not found; building open-core mode (OCTULIP_ENABLE_LICENSING=OFF)")
  set(OCTULIP_ENABLE_LICENSING OFF CACHE BOOL "Enable commercial LicenseManager in C-API" FORCE)
endif()

# ---------------------------------------------------------------------------

# 3. ANA KÜTÜPHANE (OCTULIP SHARED)

# ---------------------------------------------------------------------------

set(_octulip_shared_sources

    c_api/octulip_c_api.cpp

    c_api/octulip_rt.cpp

)

if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/c_api/octulip_ai.cpp")

  list(APPEND _octulip_shared_sources c_api/octulip_ai.cpp)

endif()

add_library(octulip SHARED ${_octulip_shared_sources})



target_include_directories(octulip

    PUBLIC

        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>

        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>

        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/c_api>

        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>

        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/octulip>

)



if(DUCKDB_INCLUDE_DIR)

  target_include_directories(octulip PUBLIC $<BUILD_INTERFACE:${DUCKDB_INCLUDE_DIR}>)

endif()



target_compile_definitions(octulip PRIVATE OCTULIP_BUILD_SHARED)
target_compile_definitions(octulip PRIVATE
    OCTULIP_ENABLE_LICENSING=$<IF:$<BOOL:${OCTULIP_ENABLE_LICENSING}>,1,0>
)

target_compile_definitions(octulip INTERFACE OCTULIP_USE_SHARED)



target_link_libraries(octulip

    PUBLIC

        ${DUCKDB_LIB}

    PRIVATE

        octulip_compiler_flags

        SQLite3::SQLite3

)



if(WIN32)

  target_link_libraries(octulip PUBLIC powrprof)

endif()



endif() # NOT OCTULIP_HEADER_ONLY OR OCTULIP_BUILD_SHARED


# ---------------------------------------------------------------------------

# 4. KURULUM (INSTALL) VE PAKETLEME

# ---------------------------------------------------------------------------

if(NOT OCTULIP_HEADER_ONLY OR OCTULIP_BUILD_SHARED)

  install(TARGETS octulip octulip_core

      EXPORT OctulipTargets

      LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}

      ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}

      RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}

      INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}

  )

else()

  install(TARGETS octulip_core

      EXPORT OctulipTargets

      INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}

  )

endif()



install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip)

install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/include)

install(FILES c_api/octulip_c_api.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip)

install(FILES c_api/octulip_rt.h     DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip)

install(FILES
    c_api/octulip_c_api.h
    c_api/octulip_rt.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/c_api
)

if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/c_api/octulip_ai.h")

  install(FILES c_api/octulip_ai.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip)

  install(FILES c_api/octulip_ai.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/c_api)

endif()

install(DIRECTORY backend/    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/backend    FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

install(DIRECTORY core/       DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/core       FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

install(DIRECTORY ecs/        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/ecs        FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

install(DIRECTORY supervisor/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/supervisor FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

install(DIRECTORY protocol/   DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/protocol   FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/colony")

  install(DIRECTORY colony/   DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/colony     FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

endif()

install(DIRECTORY simd/       DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/simd       FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ai")

  install(DIRECTORY ai/       DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/ai         FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

endif()

install(DIRECTORY security/   DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/security   FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp" PATTERN "license_manager.hpp" EXCLUDE PATTERN "ed25519*" EXCLUDE)

install(DIRECTORY runtime/    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/runtime    FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

install(DIRECTORY storage/    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/storage    FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp" PATTERN "hybrid_engine.hpp" EXCLUDE)



install(EXPORT OctulipTargets

    FILE OctulipTargets.cmake

    NAMESPACE Octulip::

    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Octulip

)



configure_package_config_file(

    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/OctulipConfig.cmake.in

    ${CMAKE_CURRENT_BINARY_DIR}/OctulipConfig.cmake

    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Octulip

)



write_basic_package_version_file(

    ${CMAKE_CURRENT_BINARY_DIR}/OctulipConfigVersion.cmake

    VERSION ${PROJECT_VERSION}

    COMPATIBILITY SameMajorVersion

)



install(FILES

    ${CMAKE_CURRENT_BINARY_DIR}/OctulipConfig.cmake

    ${CMAKE_CURRENT_BINARY_DIR}/OctulipConfigVersion.cmake

    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Octulip

)



# ---------------------------------------------------------------------------

# 5. TESTLER

# ---------------------------------------------------------------------------

if(NOT OCTULIP_HEADER_ONLY OR OCTULIP_BUILD_SHARED)

include(CTest)

# Built-in test license key: enabled only for test builds.
option(OCTULIP_ENABLE_TEST_LICENSE "Enable the built-in test license key (test builds only)" ${BUILD_TESTING})
if(OCTULIP_ENABLE_TEST_LICENSE)
  target_compile_definitions(octulip_compiler_flags INTERFACE OCTULIP_ENABLE_TEST_LICENSE=1)
endif()

find_package(GTest QUIET)



function(octulip_test TEST_NAME)

  add_executable(test_${TEST_NAME} ${ARGN})

  target_link_libraries(test_${TEST_NAME} PRIVATE

      octulip octulip_compiler_flags GTest::gtest GTest::gtest_main)

  add_test(NAME ${TEST_NAME} COMMAND test_${TEST_NAME})

endfunction()



function(octulip_test_plain TEST_NAME)

  add_executable(test_${TEST_NAME} ${ARGN})

  target_link_libraries(test_${TEST_NAME} PRIVATE

      octulip octulip_compiler_flags ${HWY_TARGET})

  add_test(NAME ${TEST_NAME} COMMAND test_${TEST_NAME})

endfunction()



function(octulip_test_hwy TEST_NAME)

  add_executable(test_${TEST_NAME} ${ARGN})

  target_link_libraries(test_${TEST_NAME} PRIVATE

      octulip octulip_compiler_flags ${HWY_TARGET} GTest::gtest GTest::gtest_main)

  add_test(NAME ${TEST_NAME} COMMAND test_${TEST_NAME})

endfunction()



# CoreRuntimeEngine + DuckDB entegrasyon testi (GTest gerektirmez, her zaman derlenir)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_petal_slab.cpp")
  octulip_test_plain(PetalSlab tests/test_petal_slab.cpp)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_core_runtime_duckdb.cpp")

  octulip_test_plain(CoreRuntimeDuckDB tests/test_core_runtime_duckdb.cpp)

endif()



if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bach_engine.cpp")

  octulip_test_plain(BachEngine tests/test_bach_engine.cpp)

endif()



if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_maestro_petri.cpp")

  octulip_test_plain(MaestroPetri tests/test_maestro_petri.cpp)

endif()



if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rwkv7_engine.cpp")

  octulip_test_plain(Rwkv7Engine tests/test_rwkv7_engine.cpp)

endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/soak_arm64_weak_memory.cpp")
  find_package(Threads REQUIRED)
  add_executable(soak_arm64_weak_memory tests/soak_arm64_weak_memory.cpp)
  target_include_directories(soak_arm64_weak_memory PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(soak_arm64_weak_memory PRIVATE octulip_compiler_flags Threads::Threads)
endif()



if(BUILD_TESTING AND GTest_FOUND)



  # --- Temel Sprint Testleri (GTest'li) ---

  octulip_test(sprint1_verification    tests/sprint1_verification.cpp)

  octulip_test(sprint2_supervisor_tests tests/sprint2_supervisor_tests.cpp)

  octulip_test(sprint3_concurrency_tsan tests/sprint3_concurrency_tsan.cpp)

  octulip_test(sprint6_general_hpc_tests tests/sprint6_general_hpc_tests.cpp)



  # --- Çekirdek bileşen testleri (v1.8-1.9) ---

  octulip_test(WorkStealing      tests/test_work_stealing.cpp)

  octulip_test(CAPI              tests/test_c_api.cpp)

  octulip_test(RtGuard           tests/test_rt_guard.cpp)

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bandit.cpp")

    octulip_test(Bandit          tests/test_bandit.cpp)

  endif()

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_octulip_industrial_suite.cpp")

    octulip_test_hwy(IndustrialSuite tests/test_octulip_industrial_suite.cpp)

  endif()

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mamba_hf_engine.cpp")

    octulip_test_hwy(MambaHfEngine tests/test_mamba_hf_engine.cpp)

  endif()

  octulip_test_hwy(SIMDMath      tests/test_simd_math.cpp)



  # --- ECS ve paralel dağıtım ---

  add_executable(test_ecs_parallel tests/test_ecs_parallel.cpp)

  target_compile_definitions(test_ecs_parallel PRIVATE OCTULIP_ENABLE_PROFILING)

  target_link_libraries(test_ecs_parallel PRIVATE

      octulip octulip_compiler_flags GTest::gtest GTest::gtest_main)

  add_test(NAME ECSParallel COMMAND test_ecs_parallel)



  # --- Güvenlik ve kripto ---

  octulip_test(SecureCell        tests/test_secure_cell.cpp)



  # --- Koloni sistemleri ---

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_atomic_supervisor.cpp")

    octulip_test(AtomicSupervisor  tests/test_atomic_supervisor.cpp)

  endif()

  octulip_test(CellularAllocator tests/test_cellular_allocator.cpp)

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_sentinel_tcell.cpp")

    octulip_test(SentinelTCell     tests/test_sentinel_tcell.cpp)

  endif()



  # --- Telemetri ve ECS varyantları ---

  octulip_test(CoreStats         tests/test_core_stats.cpp)

  octulip_test(FractalEcs        tests/test_fractal_ecs.cpp)

  octulip_test(BloomFilter       tests/test_bloom_filter.cpp)

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gpu_dispatch.cpp")

    octulip_test_hwy(GpuDispatch   tests/test_gpu_dispatch.cpp)

  endif()

  octulip_test(V140Consolidation tests/test_v1_4_0_consolidation.cpp)



  # --- WCET Benchmark ---

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/c_api/octulip_ai.h")

    add_executable(benchmark_wcet tests/benchmark_wcet.cpp)

    target_link_libraries(benchmark_wcet PRIVATE

        octulip octulip_compiler_flags GTest::gtest GTest::gtest_main)

    if(WIN32)

      target_link_libraries(benchmark_wcet PRIVATE powrprof)

    endif()

    add_test(NAME WCET COMMAND benchmark_wcet)
    # NOT: WCET ve yuksek oncelikli RT testleri Windows DWM/arayuzunu kilitlememek
    # icin seri calistirilmalidir (Intel Core Ultra 7 255U: P=2, E=10).
    # `ctest -j` yerine `ctest --test-dir build --output-on-failure` kullanin.
    # Bu ozellik degistiginde `cmake -S . -B build` ile yeniden configure edin.
    set_tests_properties(WCET PROPERTIES RUN_SERIAL TRUE)

  endif()



  # --- Yetim sprint testleri ---

  octulip_test_plain(Sprint7Ecs  tests/sprint7_ecs_tests.cpp)

  octulip_test_plain(Sprint8SecureCell tests/sprint8_test_secure_cell.cpp)

  octulip_test_plain(Sprint9Reorder tests/sprint9_reorder_buffer.cpp)

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_sprint10_ai.cpp")

    octulip_test_plain(Sprint10Ai  tests/test_sprint10_ai.cpp)

  endif()



  octulip_test(OctulipCore       tests/test_octulip_core.cpp)

  if(OCTULIP_ENABLE_EXPERIMENTAL_HYBRID_STUB AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/storage/hybrid_engine.hpp")

    octulip_test_plain(HybridStorage tests/test_hybrid_storage.cpp)

  endif()

  octulip_test_plain(FullPipelineStress tests/test_full_pipeline_stress.cpp)



  octulip_test(AdaptiveAllocator tests/test_adaptive_allocator.cpp)

  octulip_test(TieredMemory      tests/test_tiered_memory.cpp)

  octulip_test(CoverageGaps      tests/test_coverage_gaps.cpp)
  target_compile_definitions(test_CoverageGaps PRIVATE OCTULIP_ENABLE_KEYGEN=1)

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_milestone_acceptance.cpp")
    octulip_test(MilestoneAcceptance tests/test_milestone_acceptance.cpp)
  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_spsc_tulip_supervisor.cpp")
    octulip_test(SpscTulipSupervisor tests/test_spsc_tulip_supervisor.cpp)
  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_single_hop_ring.cpp")
    octulip_test(SingleHopRing tests/test_single_hop_ring.cpp)
  endif()

  if(OCTULIP_ENABLE_LICENSING AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_license_lifecycle.cpp")
    octulip_test(LicenseLifecycle tests/test_license_lifecycle.cpp)
    target_compile_definitions(test_LicenseLifecycle PRIVATE OCTULIP_ENABLE_KEYGEN=1)
  endif()

  # --- Guvenlik regresyon testleri ---
  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_model_file_security.cpp")
    octulip_test_hwy(SecurityModels tests/test_model_file_security.cpp)
  endif()

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/rwkv7_ide_server.cpp" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_http_server_security.cpp")
    octulip_test_hwy(SecurityHTTPServer tests/test_http_server_security.cpp)
    if(WIN32)
      target_link_libraries(test_SecurityHTTPServer PRIVATE ws2_32)
    endif()
  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/ws_telemetry_bridge/ws_telemetry_bridge.cpp" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ws_bridge_security.cpp")
    add_executable(test_SecurityWSBridge tests/test_ws_bridge_security.cpp)
    target_include_directories(test_SecurityWSBridge PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(test_SecurityWSBridge PRIVATE
        octulip_compiler_flags GTest::gtest GTest::gtest_main)
    if(WIN32)
      target_link_libraries(test_SecurityWSBridge PRIVATE ws2_32 winmm)
    else()
      target_link_libraries(test_SecurityWSBridge PRIVATE pthread)
    endif()
    add_test(NAME SecurityWSBridge COMMAND test_SecurityWSBridge)
  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/main.cpp" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli_capi_security.cpp")
    add_executable(test_SecurityCliCapi tests/test_cli_capi_security.cpp)
    target_include_directories(test_SecurityCliCapi PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(test_SecurityCliCapi PRIVATE
        octulip octulip_compiler_flags GTest::gtest)
    if(NOT WIN32)
      target_link_libraries(test_SecurityCliCapi PRIVATE pthread)
    endif()
    add_test(NAME SecurityCliCapi COMMAND test_SecurityCliCapi)
  endif()

  # --- Cross-process shared-memory IPC & arena-backed ChaseLev tests ---
  add_executable(test_ShmIpc tests/test_shm_ipc.cpp)
  target_link_libraries(test_ShmIpc PRIVATE octulip_core GTest::gtest)
  if(NOT WIN32)
    target_link_libraries(test_ShmIpc PRIVATE pthread rt)
  endif()
  add_test(NAME ShmIpc COMMAND test_ShmIpc)

  # --- Coverage & edge-case hardening tests (no production changes) ---
  add_executable(test_WsMinimalHardening tests/test_ws_minimal_hardening.cpp)
  target_include_directories(test_WsMinimalHardening PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(test_WsMinimalHardening PRIVATE
      octulip_compiler_flags GTest::gtest GTest::gtest_main)
  if(WIN32)
    target_link_libraries(test_WsMinimalHardening PRIVATE ws2_32)
  else()
    target_link_libraries(test_WsMinimalHardening PRIVATE pthread)
  endif()
  add_test(NAME WsMinimalHardening COMMAND test_WsMinimalHardening)

  add_executable(test_IpcStorageHardening tests/test_ipc_storage_hardening.cpp)
  target_include_directories(test_IpcStorageHardening PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(test_IpcStorageHardening PRIVATE
      octulip octulip_compiler_flags GTest::gtest GTest::gtest_main)
  if(NOT WIN32)
    target_link_libraries(test_IpcStorageHardening PRIVATE pthread rt)
  endif()
  add_test(NAME IpcStorageHardening COMMAND test_IpcStorageHardening)

  add_executable(test_CoreSupervisorHardening tests/test_core_supervisor_hardening.cpp)
  target_include_directories(test_CoreSupervisorHardening PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(test_CoreSupervisorHardening PRIVATE
      octulip octulip_compiler_flags GTest::gtest GTest::gtest_main)
  if(NOT WIN32)
    target_link_libraries(test_CoreSupervisorHardening PRIVATE pthread)
  endif()
  add_test(NAME CoreSupervisorHardening COMMAND test_CoreSupervisorHardening)

  add_executable(test_HardenedCodecFallback tests/test_hardened_codec_fallback.cpp)
  target_include_directories(test_HardenedCodecFallback PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_compile_features(test_HardenedCodecFallback PRIVATE cxx_std_26)
  target_link_libraries(test_HardenedCodecFallback PRIVATE
      GTest::gtest GTest::gtest_main)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    target_compile_options(test_HardenedCodecFallback PRIVATE -mno-aes -Wall -Wextra)
  elseif(MSVC)
    target_compile_options(test_HardenedCodecFallback PRIVATE /W4)
  endif()
  if(NOT WIN32)
    target_link_libraries(test_HardenedCodecFallback PRIVATE pthread)
  endif()
  add_test(NAME HardenedCodecFallback COMMAND test_HardenedCodecFallback)

  # --- Model loader fuzzer (libFuzzer, Clang only, OFF by default) ---
  option(OCTULIP_BUILD_FUZZERS "Build libFuzzer targets for model loaders (Clang only)" OFF)
  if(OCTULIP_BUILD_FUZZERS AND OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz_model_loaders.cpp")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
      add_executable(fuzz_model_loaders tests/fuzz_model_loaders.cpp)
      target_include_directories(fuzz_model_loaders PRIVATE
          ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include)
      target_compile_options(fuzz_model_loaders PRIVATE -fsanitize=fuzzer,address -fno-omit-frame-pointer)
      target_link_options(fuzz_model_loaders PRIVATE -fsanitize=fuzzer,address)
      target_link_libraries(fuzz_model_loaders PRIVATE octulip octulip_compiler_flags ${HWY_TARGET})
      if(WIN32)
        target_link_libraries(fuzz_model_loaders PRIVATE ws2_32 winmm)
      else()
        target_link_libraries(fuzz_model_loaders PRIVATE pthread)
      endif()
    else()
      message(WARNING "OCTULIP_BUILD_FUZZERS requires Clang; skipping fuzz_model_loaders")
    endif()
  endif()

  # --- CTest Etiketleme (fast / stress / wcet) ---
  if(TEST PetalSlab)
    set_tests_properties(PetalSlab PROPERTIES LABELS "fast")
  endif()
  foreach(_fast_t
      CAPI RtGuard Bandit SIMDMath SecureCell
      AtomicSupervisor CellularAllocator SentinelTCell
      CoreStats FractalEcs BloomFilter GpuDispatch V140Consolidation
      AdaptiveAllocator TieredMemory
      CoverageGaps SecurityModels SecurityHTTPServer SecurityWSBridge SecurityCliCapi ShmIpc
      WsMinimalHardening IpcStorageHardening CoreSupervisorHardening HardenedCodecFallback
      sprint1_verification sprint2_supervisor_tests
      Sprint7Ecs Sprint8SecureCell Sprint9Reorder
      OctulipCore HybridStorage MilestoneAcceptance SpscTulipSupervisor SingleHopRing)
    if(TEST ${_fast_t})
      set_tests_properties(${_fast_t} PROPERTIES LABELS "fast")
    endif()
  endforeach()
  if(TARGET test_LicenseLifecycle)
    set_tests_properties(LicenseLifecycle PROPERTIES LABELS "fast")
  endif()

  foreach(_stress_t
      CoreRuntimeDuckDB BachEngine MaestroPetri Rwkv7Engine
      sprint3_concurrency_tsan sprint6_general_hpc_tests
      WorkStealing IndustrialSuite MambaHfEngine ECSParallel
      Sprint10Ai FullPipelineStress)
    if(TEST ${_stress_t})
      set_tests_properties(${_stress_t} PROPERTIES LABELS "stress")
    endif()
  endforeach()

  if(TEST WCET)
    set_tests_properties(
        WCET
        PROPERTIES LABELS "wcet;stress" RUN_SERIAL TRUE
    )
  endif()

  # Previously quarantined legacy tests are now re-enabled after ownership & codec fixes.

endif()



# ---------------------------------------------------------------------------

# 6. BENCHMARK'LAR

# ---------------------------------------------------------------------------

option(BUILD_BENCHMARKS "Build Octulip benchmarks" ON)



if(BUILD_BENCHMARKS)

  add_executable(benchmark_enterprise benchmarks/benchmark_suite_enterprise.cpp)

  target_link_libraries(benchmark_enterprise PRIVATE octulip octulip_compiler_flags)

  add_executable(benchmark_boids benchmarks/benchmark_boids.cpp)

  target_link_libraries(benchmark_boids PRIVATE octulip octulip_compiler_flags)

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/octulip_full_showcase.cpp")

    add_executable(octulip_showcase benchmarks/octulip_full_showcase.cpp)

    target_link_libraries(octulip_showcase PRIVATE octulip octulip_compiler_flags ${HWY_TARGET})

  endif()

  if(WIN32)

    set(GRAPHICS_BENCHMARKS

            chaos_window_1m

            solar_system_10k_pmu

            solar_interactive_sim

            agario_sim

        )

    foreach(bench ${GRAPHICS_BENCHMARKS})

      add_executable(${bench} benchmarks/${bench}.cpp)

      target_link_libraries(${bench} PRIVATE

          octulip octulip_compiler_flags octulip_openmp_flags opengl32 gdi32 user32)

    endforeach()

  endif()

endif()



# ---------------------------------------------------------------------------

# 7. ÖRNEK PROJELER

# ---------------------------------------------------------------------------

option(BUILD_EXAMPLES "Build Octulip examples" ON)



if(BUILD_EXAMPLES)

  add_executable(quickstart examples/quickstart.cpp)

  target_link_libraries(quickstart PRIVATE octulip octulip_compiler_flags)

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/bach_cli.cpp")

    add_executable(bach_cli_cpp examples/bach_cli.cpp)

    target_link_libraries(bach_cli_cpp PRIVATE octulip octulip_compiler_flags ${HWY_TARGET})

  endif()

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/mamba_cpp_cli.cpp")

    add_executable(mamba_cpp_cli examples/mamba_cpp_cli.cpp)

    target_link_libraries(mamba_cpp_cli PRIVATE octulip octulip_compiler_flags ${HWY_TARGET})

  endif()

  if(OCTULIP_ENABLE_EXPERIMENTAL AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/rwkv7_ide_server.cpp")

    add_executable(octulip_ide_server examples/rwkv7_ide_server.cpp)

    target_link_libraries(octulip_ide_server PRIVATE octulip octulip_compiler_flags ${HWY_TARGET})

    if(WIN32)

      target_link_libraries(octulip_ide_server PRIVATE ws2_32)

    endif()

  endif()

endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/ws_telemetry_bridge/ws_telemetry_bridge.cpp")
  add_executable(octulip_ws_bridge tools/ws_telemetry_bridge/ws_telemetry_bridge.cpp)
  target_include_directories(octulip_ws_bridge PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(octulip_ws_bridge PRIVATE octulip_compiler_flags)
  if(WIN32)
    target_link_libraries(octulip_ws_bridge PRIVATE ws2_32 winmm)
  else()
    target_link_libraries(octulip_ws_bridge PRIVATE pthread)
  endif()
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/main.cpp")
  add_executable(octulip_hub main.cpp)
  target_link_libraries(octulip_hub PRIVATE octulip octulip_compiler_flags)
  if(WIN32)
    target_link_libraries(octulip_hub PRIVATE ws2_32 winmm)
  endif()
endif()

# ---------------------------------------------------------------------------
# 9. PUBLIC FLIGHT TELEMETRY & OPTIONAL EXTENSIONS
# ---------------------------------------------------------------------------
option(OCTULIP_FLIGHT_TELEMETRY "Build public flight telemetry library, reader, and tests (ADR-0003)" ON)
if(OCTULIP_FLIGHT_TELEMETRY)
  add_library(octulip_flight_telemetry INTERFACE)
  add_library(Octulip::FlightTelemetry ALIAS octulip_flight_telemetry)
  target_include_directories(octulip_flight_telemetry INTERFACE
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/flight_telemetry>
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/octulip/flight_telemetry>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/octulip>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
  )
  target_compile_features(octulip_flight_telemetry INTERFACE cxx_std_26)

  install(TARGETS octulip_flight_telemetry
      EXPORT OctulipTargets
      INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
  )

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/flight_console/flight_dump_reader.cpp")
    add_executable(octulip_flight_dump_reader examples/flight_console/flight_dump_reader.cpp)
    target_link_libraries(octulip_flight_dump_reader PRIVATE
        Octulip::FlightTelemetry
        octulip_compiler_flags
    )
    if(DEFINED DUCKDB_LIB AND DUCKDB_LIB AND DEFINED DUCKDB_INCLUDE_DIR AND DUCKDB_INCLUDE_DIR)
      target_link_libraries(octulip_flight_dump_reader PRIVATE ${DUCKDB_LIB})
      target_include_directories(octulip_flight_dump_reader PRIVATE ${DUCKDB_INCLUDE_DIR})
      target_compile_definitions(octulip_flight_dump_reader PRIVATE OCTULIP_FLIGHT_READER_HAS_DUCKDB=1)
      if(WIN32)
        get_filename_component(_octulip_duckdb_lib_dir "${DUCKDB_LIB}" DIRECTORY)
        find_file(OCTULIP_DUCKDB_RUNTIME_DLL
            NAMES libduckdb.dll duckdb.dll
            HINTS
                "${_octulip_duckdb_lib_dir}/../bin"
                "${_octulip_duckdb_lib_dir}"
                "$ENV{USERPROFILE}/.local/duckdb/bin"
                "$ENV{USERPROFILE}/.local/duckdb/lib"
            NO_DEFAULT_PATH
        )
        if(OCTULIP_DUCKDB_RUNTIME_DLL)
          add_custom_command(TARGET octulip_flight_dump_reader POST_BUILD
              COMMAND ${CMAKE_COMMAND} -E copy_if_different
                  "${OCTULIP_DUCKDB_RUNTIME_DLL}"
                  "$<TARGET_FILE_DIR:octulip_flight_dump_reader>"
              VERBATIM
          )
        endif()
      endif()
    endif()
  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/flight_console/flight_console_server.cpp")
    add_executable(octulip_flight_console examples/flight_console/flight_console_server.cpp)
    target_link_libraries(octulip_flight_console PRIVATE
        Octulip::FlightTelemetry
        octulip_compiler_flags
    )
    if(WIN32)
      target_link_libraries(octulip_flight_console PRIVATE ws2_32)
    else()
      target_link_libraries(octulip_flight_console PRIVATE pthread)
    endif()
  endif()

  if(BUILD_TESTING AND GTest_FOUND)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_flight_telemetry.cpp")
      add_executable(test_flight_telemetry tests/test_flight_telemetry.cpp)
      target_link_libraries(test_flight_telemetry PRIVATE
          Octulip::FlightTelemetry
          octulip_compiler_flags
          GTest::gtest
          GTest::gtest_main
      )
      add_test(NAME FlightTelemetry COMMAND test_flight_telemetry)
      set_tests_properties(FlightTelemetry PROPERTIES LABELS "fast;telemetry")
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_arrow_duckdb_bridge.cpp")
      add_executable(test_arrow_duckdb_bridge tests/test_arrow_duckdb_bridge.cpp)
      target_link_libraries(test_arrow_duckdb_bridge PRIVATE
          Octulip::FlightTelemetry
          octulip_compiler_flags
          GTest::gtest
          GTest::gtest_main
      )
      if(DEFINED DUCKDB_LIB AND DUCKDB_LIB AND DEFINED DUCKDB_INCLUDE_DIR AND DUCKDB_INCLUDE_DIR)
        target_link_libraries(test_arrow_duckdb_bridge PRIVATE ${DUCKDB_LIB})
        target_include_directories(test_arrow_duckdb_bridge PRIVATE ${DUCKDB_INCLUDE_DIR})
        target_compile_definitions(test_arrow_duckdb_bridge PRIVATE OCTULIP_HAS_DUCKDB_C_API=1)
        if(WIN32 AND DEFINED OCTULIP_DUCKDB_RUNTIME_DLL AND OCTULIP_DUCKDB_RUNTIME_DLL)
          add_custom_command(TARGET test_arrow_duckdb_bridge POST_BUILD
              COMMAND ${CMAKE_COMMAND} -E copy_if_different
                  "${OCTULIP_DUCKDB_RUNTIME_DLL}"
                  "$<TARGET_FILE_DIR:test_arrow_duckdb_bridge>"
              VERBATIM
          )
        endif()
      else()
        target_compile_definitions(test_arrow_duckdb_bridge PRIVATE OCTULIP_HAS_DUCKDB_C_API=0)
      endif()
      add_test(NAME ArrowDuckDBBridge COMMAND test_arrow_duckdb_bridge)
      set_tests_properties(ArrowDuckDBBridge PROPERTIES LABELS "fast;telemetry")
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rtsan_hotpaths.cpp")
      add_executable(test_rtsan_hotpaths tests/test_rtsan_hotpaths.cpp)
      target_link_libraries(test_rtsan_hotpaths PRIVATE
          Octulip::FlightTelemetry
          octulip_compiler_flags
      )
      add_test(NAME RtsanHotPaths COMMAND test_rtsan_hotpaths)
      set_tests_properties(RtsanHotPaths PROPERTIES LABELS "fast;rtsan")
    endif()

    if(TARGET octulip_flight_console AND TARGET octulip_flight_dump_reader AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_flight_console_e2e.cpp")
      add_executable(test_flight_console_e2e tests/test_flight_console_e2e.cpp)
      target_link_libraries(test_flight_console_e2e PRIVATE
          Octulip::FlightTelemetry
          octulip_compiler_flags
          GTest::gtest
          GTest::gtest_main
      )
      target_compile_definitions(test_flight_console_e2e PRIVATE
          OCTULIP_FLIGHT_CONSOLE_BIN="$<TARGET_FILE:octulip_flight_console>"
          OCTULIP_FLIGHT_READER_BIN="$<TARGET_FILE:octulip_flight_dump_reader>"
          OCTULIP_FLIGHT_WEB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples/flight_console"
      )
      if(WIN32)
        target_link_libraries(test_flight_console_e2e PRIVATE ws2_32)
      else()
        target_link_libraries(test_flight_console_e2e PRIVATE pthread)
      endif()
      add_dependencies(test_flight_console_e2e octulip_flight_console octulip_flight_dump_reader)
      add_test(NAME FlightConsoleE2E COMMAND test_flight_console_e2e)
      set_tests_properties(FlightConsoleE2E PROPERTIES LABELS "fast;telemetry")
    endif()

    if(TARGET octulip_flight_dump_reader AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_flight_dump_reader.cpp")
      add_executable(test_flight_dump_reader tests/test_flight_dump_reader.cpp)
      target_link_libraries(test_flight_dump_reader PRIVATE
          Octulip::FlightTelemetry
          octulip_compiler_flags
          GTest::gtest
          GTest::gtest_main
      )
      target_compile_definitions(test_flight_dump_reader PRIVATE
          OCTULIP_FLIGHT_READER_BIN="$<TARGET_FILE:octulip_flight_dump_reader>"
      )
      if(DEFINED DUCKDB_LIB AND DUCKDB_LIB AND DEFINED DUCKDB_INCLUDE_DIR AND DUCKDB_INCLUDE_DIR)
        target_link_libraries(test_flight_dump_reader PRIVATE ${DUCKDB_LIB})
        target_include_directories(test_flight_dump_reader PRIVATE ${DUCKDB_INCLUDE_DIR})
        target_compile_definitions(test_flight_dump_reader PRIVATE OCTULIP_FLIGHT_READER_HAS_DUCKDB=1)
      endif()
      add_dependencies(test_flight_dump_reader octulip_flight_dump_reader)
      if(WIN32 AND DEFINED OCTULIP_DUCKDB_RUNTIME_DLL AND OCTULIP_DUCKDB_RUNTIME_DLL)
        add_custom_command(TARGET test_flight_dump_reader POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${OCTULIP_DUCKDB_RUNTIME_DLL}"
                "$<TARGET_FILE_DIR:test_flight_dump_reader>"
            VERBATIM
        )
      endif()
      add_test(NAME FlightDumpReaderIntegrity COMMAND test_flight_dump_reader)
      set_tests_properties(FlightDumpReaderIntegrity PROPERTIES LABELS "fast;telemetry")
    endif()
  endif()
endif()

include(CMakeDependentOption)
option(OCTULIP_EXT_FLIGHT_TELEMETRY "Build optional flight telemetry extension" OFF)
cmake_dependent_option(
    OCTULIP_EXT_FLIGHT_TELEMETRY_TESTS
    "Build tests for optional flight telemetry extension"
    ON
    "OCTULIP_EXT_FLIGHT_TELEMETRY;BUILD_TESTING"
    OFF
)

if(OCTULIP_EXT_FLIGHT_TELEMETRY)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/extensions/flight_telemetry/CMakeLists.txt")
    add_subdirectory(extensions/flight_telemetry)
  else()
    message(STATUS "extensions/flight_telemetry not present (public octulip-core); skipping.")
  endif()
endif()

endif() # NOT OCTULIP_HEADER_ONLY OR OCTULIP_BUILD_SHARED

# ---------------------------------------------------------------------------
# 10. TLA+ NDJSON TRACE EMITTER (Milestone H2 — standalone, zero extra deps)
# ---------------------------------------------------------------------------
option(OCTULIP_BUILD_TRACE_EMITTER "Build standalone TLA+ NDJSON trace emitter" OFF)
if(OCTULIP_BUILD_TRACE_EMITTER)
  add_executable(octulip_tla_trace_emitter verify/tla_trace_emitter.cpp)
  target_link_libraries(octulip_tla_trace_emitter PRIVATE octulip_core)
  if(NOT WIN32)
    target_link_libraries(octulip_tla_trace_emitter PRIVATE Threads::Threads)
  endif()
  target_compile_definitions(octulip_tla_trace_emitter PRIVATE OCTULIP_ENABLE_TLA_TRACE=1)
  if(MSVC)
    target_compile_options(octulip_tla_trace_emitter PRIVATE /W4 /permissive- /Zc:preprocessor /utf-8)
  else()
    target_compile_options(octulip_tla_trace_emitter PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()

# ---------------------------------------------------------------------------
# 11. H3 COMPARATIVE MICROBENCHMARKS (standalone or opt-in, zero core deps)
# ---------------------------------------------------------------------------
option(OCTULIP_BUILD_MICROBENCH "Build H3 comparative micro-primitive benchmarks" OFF)
if(OCTULIP_BUILD_MICROBENCH)
  add_subdirectory(benchmarks/micro EXCLUDE_FROM_ALL)
endif()


