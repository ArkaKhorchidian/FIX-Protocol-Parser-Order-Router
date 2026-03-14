cmake_minimum_required(VERSION 3.20)
project(fix_parser VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ── Compiler flags ─────────────────────────────────────────────────────────────
# O2 not O3: correctness over raw throughput — protocol parsers are not the
# bottleneck in most trading architectures.
add_compile_options(
    -O2
    -march=native
    -Wall
    -Wextra
    -Wpedantic
    -Wno-unused-parameter
)

# ── Dependencies ───────────────────────────────────────────────────────────────

# spdlog — single-header, widely used in trading systems.
find_package(spdlog REQUIRED)

# GoogleTest — fetched via CMake FetchContent if not found as system package.
find_package(GTest QUIET)
if(NOT GTest_FOUND)
    include(FetchContent)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG        v1.14.0
    )
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
endif()

# Optional: libpcap for fix_replay pcap input.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(PCAP QUIET libpcap)
endif()

# ── Include paths ──────────────────────────────────────────────────────────────
include_directories(include)

# ── Core library ──────────────────────────────────────────────────────────────
add_library(fix_lib STATIC
    src/fix/message.cpp
    src/fix/parser.cpp
    src/fix/session.cpp
    src/router/order_router.cpp
    src/router/venue.cpp
)

target_include_directories(fix_lib PUBLIC include)
target_link_libraries(fix_lib PUBLIC spdlog::spdlog)

# ── Test executable ────────────────────────────────────────────────────────────
enable_testing()

add_executable(fix_tests
    test/test_parser.cpp
    test/test_session.cpp
    test/test_checksum.cpp
    test/test_router.cpp
)

target_link_libraries(fix_tests
    fix_lib
    GTest::gtest
    GTest::gtest_main
    spdlog::spdlog
)

# Address and UB sanitizers on test builds.
target_compile_options(fix_tests PRIVATE -fsanitize=address,undefined)
target_link_options(fix_tests  PRIVATE -fsanitize=address,undefined)

# Copy test fixtures next to the test binary.
add_custom_command(TARGET fix_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
        $<TARGET_FILE_DIR:fix_tests>/fixtures
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/test/fixtures/valid_logon.fix
        ${CMAKE_SOURCE_DIR}/test/fixtures/valid_nos.fix
        ${CMAKE_SOURCE_DIR}/test/fixtures/invalid_checksum.fix
        $<TARGET_FILE_DIR:fix_tests>/fixtures/
)

include(GoogleTest)
# DISCOVERY_MODE PRE_TEST: enumerate tests at ctest time, not build time.
# This avoids ASan false-positive container-overflow in gtest's JSON printer
# that triggers when the test binary is run with --gtest_list_tests during build.
gtest_discover_tests(fix_tests DISCOVERY_MODE PRE_TEST)

# ── Tools ─────────────────────────────────────────────────────────────────────

add_executable(fix_replay tools/fix_replay.cpp)
target_link_libraries(fix_replay fix_lib spdlog::spdlog)
if(PCAP_FOUND)
    target_link_libraries(fix_replay ${PCAP_LIBRARIES})
    target_compile_definitions(fix_replay PRIVATE HAVE_PCAP)
endif()

add_executable(fix_gen tools/fix_gen.cpp)
target_link_libraries(fix_gen fix_lib spdlog::spdlog)

# ── Install ───────────────────────────────────────────────────────────────────
install(TARGETS fix_replay fix_gen RUNTIME DESTINATION bin)
install(DIRECTORY include/ DESTINATION include)
