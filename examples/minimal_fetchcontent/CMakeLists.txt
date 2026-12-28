cmake_minimum_required(VERSION 3.28)
project(octulip_minimal_fetchcontent LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Option A: consume via FetchContent (recommended for external repos)
# include(FetchContent)
# FetchContent_Declare(
#   octulip_core
#   GIT_REPOSITORY https://github.com/Fabulous-Samurai/octulip-core.git
#   GIT_TAG v2.4.0
#   GIT_SHALLOW TRUE
# )
# FetchContent_MakeAvailable(octulip_core)

# Option B: local checkout (used by CI & local smoke verification)
set(OCTULIP_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "Path to octulip-core")
add_subdirectory("${OCTULIP_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/octulip_core")

add_executable(minimal_smoke main.cpp)
target_link_libraries(minimal_smoke PRIVATE octulip::core)
