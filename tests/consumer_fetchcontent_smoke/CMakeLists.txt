cmake_minimum_required(VERSION 3.31...4.5)

project(octulip_consumer_smoke LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(
    USE_INSTALLED_OCTULIP
    "Use an installed Octulip package via find_package(Octulip CONFIG REQUIRED) instead of FetchContent"
    OFF
)

if(USE_INSTALLED_OCTULIP)
    find_package(Octulip CONFIG REQUIRED)
else()
    include(FetchContent)
    FetchContent_Declare(
        octulip_core
        GIT_REPOSITORY https://github.com/Fabulous-Samurai/octulip-core.git
        GIT_TAG        v2.4.1
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(octulip_core)
endif()

add_executable(octulip_consumer_smoke main.cpp)
target_link_libraries(octulip_consumer_smoke PRIVATE Octulip::octulip_core)

if(MSVC)
    target_compile_options(octulip_consumer_smoke PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(octulip_consumer_smoke PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_test(NAME OctulipConsumerSmoke COMMAND octulip_consumer_smoke)
