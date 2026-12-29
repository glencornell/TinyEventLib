cmake_minimum_required(VERSION 3.25)
project(TinyEventLib VERSION 2.0.0 LANGUAGES CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "TinyEventLib 2.0 currently supports Linux only.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TINYEVENT_BUILD_TESTS "Build TinyEventLib's dependency-free tests" ${PROJECT_IS_TOP_LEVEL})
option(TINYEVENT_WARNINGS_AS_ERRORS "Treat project warnings as errors" OFF)
option(TINYEVENT_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(TINYEVENT_ENABLE_THREAD_SANITIZER "Enable ThreadSanitizer" OFF)
if(TINYEVENT_ENABLE_SANITIZERS AND TINYEVENT_ENABLE_THREAD_SANITIZER)
    message(FATAL_ERROR "ThreadSanitizer cannot be combined with ASan/UBSan in this build.")
endif()

find_package(Threads REQUIRED)
include(cmake/CheckCxx23.cmake)
include(cmake/Development.cmake)

add_library(tinyevent
    src/v2/result.cpp
    src/v2/registration.cpp
    src/v2/submission_handle.cpp
    src/v2/event_loop.cpp
    src/v2/event_loop_thread.cpp
    src/v2/linux/unique_fd.cpp
    src/v2/linux/poll_backend.cpp
    src/v2/linux/epoll_backend.cpp
    src/v2/linux/signal_service.cpp
)
add_library(tinyevent::tinyevent ALIAS tinyevent)
target_compile_features(tinyevent PUBLIC cxx_std_23)
target_include_directories(tinyevent PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(tinyevent PUBLIC Threads::Threads)
tinyevent_development_options(tinyevent)

if(TINYEVENT_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests/v2)
endif()

option(TINYEVENT_BUILD_BENCHMARKS "Build instrumented runtime benchmarks" OFF)
if(TINYEVENT_BUILD_BENCHMARKS)
    if(TINYEVENT_ENABLE_SANITIZERS OR TINYEVENT_ENABLE_THREAD_SANITIZER)
        message(FATAL_ERROR "Allocation-counting benchmarks require an unsanitized build.")
    endif()
    add_executable(tinyevent_runtime_benchmark
        benchmarks/runtime_benchmark.cpp
        tests/support/allocation_probe.cpp
    )
    target_include_directories(tinyevent_runtime_benchmark PRIVATE tests/support)
    target_compile_definitions(tinyevent_runtime_benchmark PRIVATE TINYEVENT_COUNT_ALLOCATIONS)
    target_link_libraries(tinyevent_runtime_benchmark PRIVATE tinyevent::tinyevent)
    tinyevent_development_options(tinyevent_runtime_benchmark)
endif()

option(TINYEVENT_BUILD_EXAMPLES "Build standalone runtime examples" OFF)
if(TINYEVENT_BUILD_EXAMPLES OR TINYEVENT_BUILD_TESTS)
    add_executable(tinyevent_audio_io_pilot examples/audio_io_pilot.cpp)
    target_link_libraries(tinyevent_audio_io_pilot PRIVATE tinyevent::tinyevent)
    target_include_directories(tinyevent_audio_io_pilot PRIVATE tests/support)
    tinyevent_development_options(tinyevent_audio_io_pilot)
    if(NOT TINYEVENT_ENABLE_SANITIZERS AND NOT TINYEVENT_ENABLE_THREAD_SANITIZER)
        target_sources(tinyevent_audio_io_pilot PRIVATE tests/support/allocation_probe.cpp)
        target_compile_definitions(tinyevent_audio_io_pilot PRIVATE TINYEVENT_COUNT_ALLOCATIONS)
    endif()
    if(TINYEVENT_BUILD_TESTS)
        foreach(backend poll epoll)
            add_test(NAME tinyevent_audio_io_${backend}
                COMMAND tinyevent_audio_io_pilot ${backend} 12)
            add_test(NAME tinyevent_audio_io_${backend}_worker
                COMMAND tinyevent_audio_io_pilot ${backend} 12 worker)
            set_tests_properties(tinyevent_audio_io_${backend} tinyevent_audio_io_${backend}_worker
                PROPERTIES TIMEOUT 20)
        endforeach()
    endif()
endif()
