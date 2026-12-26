#pragma once

// ============================================================================
// include/telemetry/octulip_trace.h — Zero-Overhead Tracy Profiler Isolation Layer
//
// Core headers MUST include this file instead of <tracy/Tracy.hpp> directly.
// When TRACY_ENABLE is not defined (OCTULIP_ENABLE_TRACY=OFF, the default),
// every macro compiles away to a complete no-op with zero runtime/binary cost.
//
// Hot-path discipline:
//   - NEVER pass dynamically formatted strings or call ZoneText per order.
//   - Emit FrameMark / Plot / Message at batch/frame boundaries only.
// ============================================================================

#include <cstddef>
#include <cstdint>

#if defined(TRACY_ENABLE)

  #include <tracy/Tracy.hpp>

  #if defined(_WIN32)
    #ifndef NOMINMAX
      #define NOMINMAX
    #endif
    #include <windows.h>
    #include <mmsystem.h>
  #elif defined(__linux__)
    #include <pthread.h>
    #include <sched.h>
  #endif

  // --------------------------------------------------------------------------
  // Frame & Zone macros (compile-time literal names only)
  // --------------------------------------------------------------------------
  #define OCTULIP_FRAME_MARK()               FrameMark
  #define OCTULIP_ZONE(name)                 ZoneScopedN(name)

  // --------------------------------------------------------------------------
  // Live Plot macro (call once per batch/frame, NOT per individual order)
  // --------------------------------------------------------------------------
  #define OCTULIP_PLOT(name, value)          TracyPlot(name, static_cast<double>(value))

  // --------------------------------------------------------------------------
  // Sparse event messages (mode switches, HWM >= 85%, safety/integrity events)
  // --------------------------------------------------------------------------
  #define OCTULIP_MESSAGE(msg)               TracyMessageL(msg)

  // --------------------------------------------------------------------------
  // Zero-allocation proof hooks (bind at arena / global boundary only)
  // --------------------------------------------------------------------------
  #define OCTULIP_ALLOC(ptr, size)           TracyAlloc((ptr), static_cast<std::size_t>(size))
  #define OCTULIP_FREE(ptr)                  TracyFree((ptr))

  // --------------------------------------------------------------------------
  // E-Core / Cold-Core isolation hook for Tracy background profiler thread
  // --------------------------------------------------------------------------
  namespace octulip::trace {

  inline bool pin_current_thread_to_ecore(unsigned ecore_id = 12U) noexcept {
  #if defined(_WIN32)
      const DWORD_PTR mask = static_cast<DWORD_PTR>(1ULL) << (ecore_id % 64U);
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
      return SetThreadAffinityMask(GetCurrentThread(), mask) != 0;
  #elif defined(__linux__)
      cpu_set_t set;
      CPU_ZERO(&set);
      CPU_SET(ecore_id % CPU_SETSIZE, &set);
      return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
  #else
      (void)ecore_id;
      return false;
  #endif
  }

  inline bool pin_current_thread_to_pcore(unsigned pcore_id = 2U) noexcept {
  #if defined(_WIN32)
      const DWORD_PTR mask = static_cast<DWORD_PTR>(1ULL) << (pcore_id % 64U);
      const bool ok_prio = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL) != 0;
      const bool ok_aff = SetThreadAffinityMask(GetCurrentThread(), mask) != 0;
      return ok_prio && ok_aff;
  #elif defined(__linux__)
      cpu_set_t set;
      CPU_ZERO(&set);
      CPU_SET(pcore_id % CPU_SETSIZE, &set);
      return pthread_setaffinity_np(pthread_self(), sizeof(set), &set) == 0;
  #else
      (void)pcore_id;
      return false;
  #endif
  }

  inline bool boost_process_priority_high() noexcept {
  #if defined(_WIN32)
      return SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS) != 0;
  #else
      return false;
  #endif
  }

  struct ScopedTimerResolution1ms {
  #if defined(_WIN32)
      bool active{false};
      ScopedTimerResolution1ms() noexcept : active(timeBeginPeriod(1U) == TIMERR_NOERROR) {}
      ~ScopedTimerResolution1ms() noexcept { if (active) { timeEndPeriod(1U); } }
  #else
      ScopedTimerResolution1ms() noexcept = default;
      ~ScopedTimerResolution1ms() noexcept = default;
  #endif
  };

  inline void set_thread_name(const char* name) noexcept {
      if (name) {
          tracy::SetThreadName(name);
      }
  }

  } // namespace octulip::trace

#else // !defined(TRACY_ENABLE) — Zero-Overhead No-Op Mode (Default: OFF)

  #define OCTULIP_FRAME_MARK()               ((void)0)
  #define OCTULIP_ZONE(name)                 ((void)0)
  #define OCTULIP_PLOT(name, value)          ((void)0)
  #define OCTULIP_MESSAGE(msg)               ((void)0)
  #define OCTULIP_ALLOC(ptr, size)           ((void)0)
  #define OCTULIP_FREE(ptr)                  ((void)0)

  namespace octulip::trace {

  inline constexpr bool pin_current_thread_to_ecore(unsigned = 12U) noexcept {
      return false;
  }

  inline constexpr bool pin_current_thread_to_pcore(unsigned = 2U) noexcept {
      return false;
  }

  inline constexpr bool boost_process_priority_high() noexcept {
      return false;
  }

  struct ScopedTimerResolution1ms {
      constexpr ScopedTimerResolution1ms() noexcept = default;
      constexpr ~ScopedTimerResolution1ms() noexcept = default;
  };

  inline constexpr void set_thread_name(const char*) noexcept {
      // Intentional no-op when TRACY_ENABLE is not defined.
  }

  } // namespace octulip::trace

#endif // defined(TRACY_ENABLE)
