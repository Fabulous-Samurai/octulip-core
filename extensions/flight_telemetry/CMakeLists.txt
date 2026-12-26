# ============================================================================
# extensions/flight_telemetry/CMakeLists.txt — Octulip v2.3.0
# Optional, header-only black-box flight telemetry extension.
# Zero impact on octulip-core when OCTULIP_EXT_FLIGHT_TELEMETRY=OFF.
# ============================================================================

add_library(octulip_ext_flight_telemetry INTERFACE)
add_library(Octulip::FlightTelemetry ALIAS octulip_ext_flight_telemetry)

target_include_directories(octulip_ext_flight_telemetry
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(octulip_ext_flight_telemetry INTERFACE cxx_std_26)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/flight_dump_reader.cpp")
    add_executable(octulip_flight_dump_reader tools/flight_dump_reader.cpp)
    target_link_libraries(octulip_flight_dump_reader PRIVATE
        Octulip::FlightTelemetry
        octulip_compiler_flags
    )
    if(DEFINED DUCKDB_LIB AND DUCKDB_LIB)
        target_link_libraries(octulip_flight_dump_reader PRIVATE ${DUCKDB_LIB})
    endif()
    if(DEFINED DUCKDB_INCLUDE_DIR AND DUCKDB_INCLUDE_DIR)
        target_include_directories(octulip_flight_dump_reader PRIVATE ${DUCKDB_INCLUDE_DIR})
    endif()
endif()

if(OCTULIP_EXT_FLIGHT_TELEMETRY_TESTS)
    find_package(GTest QUIET)
    if(GTest_FOUND)
        add_executable(test_flight_telemetry tests/test_flight_telemetry.cpp)
        target_link_libraries(test_flight_telemetry PRIVATE
            Octulip::FlightTelemetry
            octulip_compiler_flags
            GTest::gtest
            GTest::gtest_main
        )
        add_test(NAME FlightTelemetry COMMAND test_flight_telemetry)
        set_tests_properties(FlightTelemetry PROPERTIES LABELS "fast;telemetry")

        if(EXISTS "${CMAKE_SOURCE_DIR}/tests/test_octulip_regression_suite.cpp")
            add_executable(test_octulip_regression_suite ${CMAKE_SOURCE_DIR}/tests/test_octulip_regression_suite.cpp)
            target_link_libraries(test_octulip_regression_suite PRIVATE
                Octulip::FlightTelemetry
                octulip_compiler_flags
                GTest::gtest
                GTest::gtest_main
            )
            add_test(NAME OctulipRegressionSuite COMMAND test_octulip_regression_suite)
            set_tests_properties(OctulipRegressionSuite PROPERTIES LABELS "fast;regression;telemetry")
        endif()

        if(EXISTS "${CMAKE_SOURCE_DIR}/tests/stress/test_property_and_soak.cpp")
            add_executable(test_property_and_soak ${CMAKE_SOURCE_DIR}/tests/stress/test_property_and_soak.cpp)
            target_link_libraries(test_property_and_soak PRIVATE
                Octulip::FlightTelemetry
                octulip_compiler_flags
                GTest::gtest
                GTest::gtest_main
            )
            add_test(NAME StressPropertyAndSoak COMMAND test_property_and_soak)
            set_tests_properties(StressPropertyAndSoak PROPERTIES LABELS "stress;property;soak" RUN_SERIAL TRUE)
        endif()
    else()
        message(WARNING "GTest not found; skipping test_flight_telemetry")
    endif()
endif()
