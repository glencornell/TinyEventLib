cmake_minimum_required(VERSION 3.25)
project(TinyEventConsumer LANGUAGES CXX)

# A consumer with a lower default standard must get C++23 from the target.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(DEFINED TINY_TEST_SOURCE)
    add_subdirectory("${TINY_TEST_SOURCE}" lib)
    if(TINYEVENT_BUILD_TESTS OR TINYEVENT_BUILD_EXAMPLES OR TINYEVENT_BUILD_BENCHMARKS OR TINYEVENT_INSTALL)
        message(FATAL_ERROR "An embedded library must default to a library-only build")
    endif()
    if(NOT CMAKE_CXX_STANDARD EQUAL 20)
        message(FATAL_ERROR "Library configuration leaked into the parent project")
    endif()
else()
    # Only search the relocated prefix; do not silently use an existing package.
    find_package(TinyEventLib 1 CONFIG QUIET PATHS "${TINY_TEST_PREFIX}" NO_DEFAULT_PATH)
    if(TinyEventLib_FOUND)
        message(FATAL_ERROR "Package must reject an incompatible major-version request")
    endif()
    # Exercise the documented CMAKE_PREFIX_PATH lookup and exact version.
    set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
    set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
    find_package(TinyEventLib 2 CONFIG REQUIRED)
    if(NOT TinyEventLib_DIR STREQUAL "${TINY_TEST_PREFIX}/lib/cmake/TinyEventLib")
        message(FATAL_ERROR "Consumer resolved a package other than the relocated one")
    endif()
    find_package(TinyEventLib 2.0.0 EXACT CONFIG REQUIRED
        PATHS "${TINY_TEST_PREFIX}" NO_DEFAULT_PATH)
    if(NOT TARGET Threads::Threads)
        message(FATAL_ERROR "Package must discover its transitive thread dependency")
    endif()
endif()

if(NOT TARGET tinyevent::tinyevent)
    message(FATAL_ERROR "Missing canonical CMake target")
endif()
get_target_property(features tinyevent::tinyevent INTERFACE_COMPILE_FEATURES)
if(NOT "cxx_std_23" IN_LIST features)
    message(FATAL_ERROR "C++23 requirement must be transitive")
endif()
get_target_property(options tinyevent::tinyevent INTERFACE_COMPILE_OPTIONS)
if(options)
    message(FATAL_ERROR "Development warning/instrumentation options must stay private")
endif()

# The independent TUs exercise the installed headers, including the header
# that is transitively required for timer templates. No source include paths.
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE tinyevent::tinyevent)
add_library(canonical_headers OBJECT canonical.cpp)
target_link_libraries(canonical_headers PRIVATE tinyevent::tinyevent)
set(public_headers
    tinyevent/event_loop.hpp
    tinyevent/event_loop_thread.hpp
    tinyevent/io_events.hpp
    tinyevent/linux/signal_service.hpp
    tinyevent/linux/unique_fd.hpp
    tinyevent/registration.hpp
    tinyevent/result.hpp
    tinyevent/submission_handle.hpp
    tinyevent/task.hpp
    tinyevent/tv.hpp
    tinyevent/detail/timer_clock.hpp
)
foreach(header IN LISTS public_headers)
    string(MAKE_C_IDENTIFIER "${header}" id)
    set(probe "${CMAKE_CURRENT_BINARY_DIR}/header_${id}.cpp")
    file(WRITE "${probe}" "#include <${header}>\n")
    target_sources(canonical_headers PRIVATE "${probe}")
endforeach()

enable_testing()
foreach(backend poll epoll)
    add_test(NAME consumer_${backend} COMMAND consumer "${backend}")
    set_tests_properties(consumer_${backend} PROPERTIES TIMEOUT 20)
endforeach()
