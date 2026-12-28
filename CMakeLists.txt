cmake_minimum_required(VERSION 3.28...4.5) # Compatible with Ubuntu 24.04 CMake 3.28; no 3.31-only features used

project(Octulip VERSION 2.3.0 LANGUAGES C CXX)



# C++26 and C23 standards

set(CMAKE_CXX_STANDARD 26)

set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_CXX_EXTENSIONS OFF)



set(CMAKE_C_STANDARD 23)

set(CMAKE_C_STANDARD_REQUIRED ON)

# Subproject-friendly defaults (zero-friction FetchContent / add_subdirectory)
option(OCTULIP_ENABLE_DUCKDB "Enable DuckDB telemetry bridge" ON)
option(OCTULIP_BUILD_TESTS "Build Octulip test suite" ${PROJECT_IS_TOP_LEVEL})
option(OCTULIP_BUILD_BENCHMARKS "Build Octulip benchmarks" ${PROJECT_IS_TOP_LEVEL})
option(OCTULIP_BUILD_EXAMPLES "Build Octulip examples" ${PROJECT_IS_TOP_LEVEL})
option(OCTULIP_BUILD_BACH "Build Bach Neuro-Symbolic Engine & Tools" ${PROJECT_IS_TOP_LEVEL})



# clangd / IDE integration: compile commands JSON (Ninja/Make generator)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)



# ---------------------------------------------------------------------------

# 1. COMPILER FLAGS (Platform-independent)

# ---------------------------------------------------------------------------

add_library(octulip_compiler_flags INTERFACE)



if(MSVC)

  target_compile_options(octulip_compiler_flags INTERFACE

        /W4 /permissive- /Zc:preprocessor /utf-8 /arch:AVX2

    )

else()

  target_compile_options(octulip_compiler_flags INTERFACE

        -Wall -Wextra -Wpedantic

        -O3

    )



  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")

    target_compile_options(octulip_compiler_flags INTERFACE -Wno-interference-size)

  endif()



  if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")

    include(CheckCXXCompilerFlag)

    check_cxx_compiler_flag("-march=native" OCTULIP_HAS_MARCH_NATIVE)

    if(OCTULIP_HAS_MARCH_NATIVE)

      target_compile_options(octulip_compiler_flags INTERFACE -march=native)

    else()

      target_compile_options(octulip_compiler_flags INTERFACE -maes -mpclmul -mavx2 -mfma)

    endif()

  elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")

    target_compile_options(octulip_compiler_flags INTERFACE -march=armv8-a+simd+crypto)

  endif()

endif()



# ---------------------------------------------------------------------------

# 1b. WINDOWS SDK / CLANG INTRINSIC UYUM KATMANI

# ---------------------------------------------------------------------------

if(WIN32 AND (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang"))

  target_compile_options(octulip_compiler_flags INTERFACE

      "-include${CMAKE_CURRENT_SOURCE_DIR}/core/win_compat.h")

endif()



# ---------------------------------------------------------------------------

# 2. EXTERNAL DEPENDENCIES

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

    if(OCTULIP_BUILD_TESTS OR OCTULIP_BUILD_BENCHMARKS OR OCTULIP_BUILD_EXAMPLES)
      message(FATAL_ERROR "Google Highway (hwy) bulunamadi! Lutfen vcpkg veya MSYS2 uzerinden kurun.")
    else()
      message(STATUS "Google Highway (hwy) not found; skipping (not required for octulip::core).")
    endif()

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

if(OCTULIP_ENABLE_DUCKDB)
  find_library(DUCKDB_LIB NAMES duckdb REQUIRED)
  find_path(DUCKDB_INCLUDE_DIR NAMES duckdb.h)
endif()



# ---------------------------------------------------------------------------

# SANITIZER SUPPORT

# ---------------------------------------------------------------------------

option(OCTULIP_ENABLE_SANITIZERS "Enable Address and Undefined Sanitizers" OFF)

option(OCTULIP_ENABLE_TSAN "Enable ThreadSanitizer instead of ASan (GNU/Clang only)" OFF)

# ---------------------------------------------------------------------------
# TRACY PROFILER SUPPORT (Default OFF — Zero Runtime / Binary Overhead)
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

  add_executable(octulip_tracy_e2e_demo examples/octulip_tracy_e2e_demo.cpp)
  target_include_directories(octulip_tracy_e2e_demo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(octulip_tracy_e2e_demo PRIVATE octulip_compiler_flags)
  if(WIN32)
    target_link_libraries(octulip_tracy_e2e_demo PRIVATE winmm)
  endif()
  set_target_properties(octulip_tracy_e2e_demo PROPERTIES CXX_STANDARD 26 CXX_STANDARD_REQUIRED ON)
endif()



if(OCTULIP_ENABLE_SANITIZERS)

  if(MSVC)

    message(STATUS "MSVC ASan aktif ediliyor...")

    target_compile_options(octulip_compiler_flags INTERFACE /fsanitize=address)

    target_link_options(octulip_compiler_flags INTERFACE /fsanitize=address)

  else()

    if(OCTULIP_ENABLE_TSAN)

      message(STATUS "ThreadSanitizer aktif (ASan/UBSan yerine)...")

      set(SANITIZER_FLAGS -fsanitize=thread -fno-omit-frame-pointer -g)

    else()

      message(STATUS "AddressSanitizer + UBSan aktif...")

      set(SANITIZER_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -g)

    endif()

    target_compile_options(octulip_compiler_flags INTERFACE ${SANITIZER_FLAGS})

    target_link_options(octulip_compiler_flags INTERFACE ${SANITIZER_FLAGS})

  endif()

endif()



# ---------------------------------------------------------------------------

# 3. CORE LIBRARY (OCTULIP SHARED)

# ---------------------------------------------------------------------------

add_library(octulip SHARED

    c_api/octulip_c_api.cpp

    c_api/octulip_rt.cpp

    c_api/octulip_ai.cpp

)

add_library(octulip::core ALIAS octulip)



target_include_directories(octulip

    PUBLIC

        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>

        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>

        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/c_api>

        $<INSTALL_INTERFACE:include>

)



if(OCTULIP_ENABLE_DUCKDB AND DUCKDB_INCLUDE_DIR)

  target_include_directories(octulip PUBLIC $<BUILD_INTERFACE:${DUCKDB_INCLUDE_DIR}>)

endif()



target_compile_definitions(octulip PRIVATE OCTULIP_BUILD_SHARED)

target_compile_definitions(octulip INTERFACE OCTULIP_USE_SHARED)



target_link_libraries(octulip

    PUBLIC

        $<$<BOOL:${OCTULIP_ENABLE_DUCKDB}>:${DUCKDB_LIB}>

    PRIVATE

        octulip_compiler_flags

        SQLite3::SQLite3

)



if(WIN32)

  target_link_libraries(octulip PUBLIC powrprof)

  target_compile_definitions(octulip PUBLIC VK_USE_PLATFORM_WIN32_KHR)

endif()



# ---------------------------------------------------------------------------

# 4. INSTALL AND PACKAGING

# ---------------------------------------------------------------------------

include(GNUInstallDirs)

include(CMakePackageConfigHelpers)



install(TARGETS octulip

    EXPORT OctulipTargets

    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}

    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}

    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}

    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}

)



install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip)

install(FILES c_api/octulip_c_api.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip)

install(FILES c_api/octulip_rt.h     DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip)

install(FILES c_api/octulip_ai.h     DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip)

install(FILES c_api/maestro_abi.h    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip OPTIONAL)

install(FILES runtime/core_runtime_engine.hpp   DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/runtime)

install(FILES storage/duckdb_telemetry_bridge.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/octulip/storage)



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

if(OCTULIP_BUILD_TESTS)
include(CTest)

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



if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_bach_engine.cpp")

  octulip_test_plain(BachEngine tests/test_bach_engine.cpp)

endif()



if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_maestro_petri.cpp")

  octulip_test_plain(MaestroPetri tests/test_maestro_petri.cpp)

endif()



if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_rwkv7_engine.cpp")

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



  # --- Core component tests (v1.8-1.9) ---

  octulip_test(WorkStealing      tests/test_work_stealing.cpp)

  octulip_test(CAPI              tests/test_c_api.cpp)

  octulip_test(RtGuard           tests/test_rt_guard.cpp)

  octulip_test(Bandit            tests/test_bandit.cpp)

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_octulip_industrial_suite.cpp")

    octulip_test_hwy(IndustrialSuite tests/test_octulip_industrial_suite.cpp)

  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_mamba_hf_engine.cpp")

    octulip_test_hwy(MambaHfEngine tests/test_mamba_hf_engine.cpp)

  endif()

  octulip_test_hwy(SIMDMath      tests/test_simd_math.cpp)



  # --- ECS and parallel dispatch ---

  add_executable(test_ecs_parallel tests/test_ecs_parallel.cpp)

  target_compile_definitions(test_ecs_parallel PRIVATE OCTULIP_ENABLE_PROFILING)

  target_link_libraries(test_ecs_parallel PRIVATE

      octulip octulip_compiler_flags GTest::gtest GTest::gtest_main)

  add_test(NAME ECSParallel COMMAND test_ecs_parallel)



  # --- Security and cryptography ---

  octulip_test(SecureCell        tests/test_secure_cell.cpp)

  octulip_test_hwy(Obfuscation   tests/test_obfuscation.cpp)



  # --- Koloni sistemleri ---

  octulip_test(Hypercube         tests/test_hypercube.cpp)

  octulip_test(AtomicSupervisor  tests/test_atomic_supervisor.cpp)

  octulip_test(TrenchWarfare     tests/test_trench_warfare.cpp)

  octulip_test(CellularAllocator tests/test_cellular_allocator.cpp)

  octulip_test(SentinelTCell     tests/test_sentinel_tcell.cpp)



  # --- Telemetry and ECS variants ---

  octulip_test(CoreStats         tests/test_core_stats.cpp)

  octulip_test(FractalEcs        tests/test_fractal_ecs.cpp)

  octulip_test(BloomFilter       tests/test_bloom_filter.cpp)

  octulip_test_hwy(GpuDispatch   tests/test_gpu_dispatch.cpp)

  octulip_test(V140Consolidation tests/test_v1_4_0_consolidation.cpp)



  # --- WCET Benchmark ---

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



  # --- Yetim sprint testleri ---

  octulip_test_plain(Sprint4Simd tests/sprint4_simd_tests.cpp

      simd/vector_ops.cpp simd/tensor_ops.cpp)

  octulip_test_plain(Sprint5Inference tests/sprint5_inference_pipeline.cpp

      simd/tensor_ops.cpp simd/vector_ops.cpp)

  octulip_test_plain(Sprint7Ecs  tests/sprint7_ecs_tests.cpp)

  octulip_test_plain(Sprint8SecureCell tests/sprint8_test_secure_cell.cpp)

  octulip_test_plain(Sprint9Reorder tests/sprint9_reorder_buffer.cpp)

  octulip_test_plain(Sprint10Ai  tests/test_sprint10_ai.cpp)



  octulip_test(OctulipCore       tests/test_octulip_core.cpp)

  octulip_test_plain(HybridStorage tests/test_hybrid_storage.cpp)

  octulip_test_plain(FullPipelineStress tests/test_full_pipeline_stress.cpp)



  octulip_test(AdaptiveAllocator tests/test_adaptive_allocator.cpp)

  octulip_test(TieredMemory      tests/test_tiered_memory.cpp)

  octulip_test_hwy(HeterogeneousDispatcher tests/test_heterogeneous_dispatcher.cpp)

  octulip_test(CoverageGaps      tests/test_coverage_gaps.cpp)

  # --- CTest Etiketleme (fast / stress / wcet) ---
  set_tests_properties(
      PetalSlab CAPI RtGuard Bandit SIMDMath SecureCell Obfuscation
      Hypercube AtomicSupervisor TrenchWarfare CellularAllocator SentinelTCell
      CoreStats FractalEcs BloomFilter GpuDispatch V140Consolidation
      AdaptiveAllocator TieredMemory HeterogeneousDispatcher
      CoverageGaps sprint1_verification sprint2_supervisor_tests
      Sprint4Simd Sprint5Inference Sprint7Ecs Sprint8SecureCell Sprint9Reorder
      OctulipCore HybridStorage
      PROPERTIES LABELS "fast"
  )

  set_tests_properties(
      CoreRuntimeDuckDB BachEngine MaestroPetri Rwkv7Engine
      sprint3_concurrency_tsan sprint6_general_hpc_tests
      WorkStealing IndustrialSuite MambaHfEngine ECSParallel
      Sprint10Ai FullPipelineStress
      PROPERTIES LABELS "stress"
  )

  set_tests_properties(
      WCET
      PROPERTIES LABELS "wcet;stress" RUN_SERIAL TRUE
  )

endif()
endif() # OCTULIP_BUILD_TESTS



# ---------------------------------------------------------------------------

# 6. BENCHMARK'LAR

# ---------------------------------------------------------------------------

option(BUILD_BENCHMARKS "Build Octulip benchmarks" ${OCTULIP_BUILD_BENCHMARKS})



if(OCTULIP_BUILD_BENCHMARKS AND BUILD_BENCHMARKS)

  add_executable(benchmark_enterprise benchmarks/benchmark_suite_enterprise.cpp)

  target_link_libraries(benchmark_enterprise PRIVATE octulip octulip_compiler_flags)

  add_executable(benchmark_boids benchmarks/benchmark_boids.cpp)

  target_link_libraries(benchmark_boids PRIVATE octulip octulip_compiler_flags)

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/octulip_full_showcase.cpp")

    add_executable(octulip_showcase benchmarks/octulip_full_showcase.cpp)

    target_link_libraries(octulip_showcase PRIVATE octulip octulip_compiler_flags ${HWY_TARGET})

  endif()

endif()



# ---------------------------------------------------------------------------

# 7. EXAMPLE PROJECTS

# ---------------------------------------------------------------------------

option(BUILD_EXAMPLES "Build Octulip examples" ${OCTULIP_BUILD_EXAMPLES})



if(OCTULIP_BUILD_EXAMPLES AND BUILD_EXAMPLES)

  add_executable(quickstart examples/quickstart.cpp)

  target_link_libraries(quickstart PRIVATE octulip octulip_compiler_flags)

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/bach_cli.cpp")

    add_executable(bach_cli_cpp examples/bach_cli.cpp)

    target_link_libraries(bach_cli_cpp PRIVATE octulip octulip_compiler_flags ${HWY_TARGET})

  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/mamba_cpp_cli.cpp")

    add_executable(mamba_cpp_cli examples/mamba_cpp_cli.cpp)

    target_link_libraries(mamba_cpp_cli PRIVATE octulip octulip_compiler_flags ${HWY_TARGET})

  endif()

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/rwkv7_ide_server.cpp")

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
    target_link_libraries(octulip_ws_bridge PRIVATE ws2_32)
  else()
    target_link_libraries(octulip_ws_bridge PRIVATE pthread)
  endif()
endif()

# ---------------------------------------------------------------------------
# 9. OPTIONAL EXTENSIONS (v2.3.0: default OFF, zero impact on octulip-core)
# ---------------------------------------------------------------------------
# Commercial/optional extensions (e.g. flight_telemetry) live in the private
# octulip monorepo and are excluded from the public octulip-core tree.





# ---------------------------------------------------------------------------

# 8. BACH NEURO-SYMBOLIC ENGINE & ZIG CLI

#    Vowpal Wabbit, FAISS, and Stockfish were removed; replaced by Maestro

#    (Alpha-Beta + Petri Net + LinUCB) ve Harmonics (Mamba+RWKV) motorumuz kondu.

# ---------------------------------------------------------------------------

if(OCTULIP_BUILD_BACH)

  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ai/bach_bridge.cpp")

    add_library(bach_core STATIC ai/bach_bridge.cpp)

    target_include_directories(bach_core PUBLIC

        ${CMAKE_CURRENT_SOURCE_DIR}/include

        ${CMAKE_CURRENT_SOURCE_DIR}/c_api

        ${CMAKE_CURRENT_SOURCE_DIR}/ai

    )

    target_link_libraries(bach_core PUBLIC

        octulip

        octulip_compiler_flags

        ${HWY_TARGET}

    )

  endif()


  find_program(ZIG_EXECUTABLE zig)

  if(ZIG_EXECUTABLE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/bach_cli.zig")

    add_custom_target(bach_cli ALL

        COMMAND ${ZIG_EXECUTABLE} build-exe

                ${CMAKE_CURRENT_SOURCE_DIR}/tools/bach_cli.zig

                -I${CMAKE_CURRENT_SOURCE_DIR}/c_api

                -I${CMAKE_CURRENT_SOURCE_DIR}/include

                -O ReleaseFast

                --name bach

        WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}

        COMMENT "Zig ile tek binary bach CLI + Overture Diyagram Motoru derleniyor..."

        VERBATIM

    )

    if(TARGET bach_core)

      add_dependencies(bach_cli bach_core)

    endif()

  endif()

endif()

