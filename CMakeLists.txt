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

# Instrumented developer libraries are not distributable as ordinary packages.
# Avoid exporting a static archive whose sanitizer runtime is missing downstream.
set(_tinyevent_install_default ${PROJECT_IS_TOP_LEVEL})
if(TINYEVENT_ENABLE_SANITIZERS OR TINYEVENT_ENABLE_THREAD_SANITIZER)
    set(_tinyevent_install_default OFF)
endif()
option(TINYEVENT_INSTALL "Generate TinyEventLib installation rules" ${_tinyevent_install_default})
unset(_tinyevent_install_default)
if(TINYEVENT_INSTALL AND (TINYEVENT_ENABLE_SANITIZERS OR TINYEVENT_ENABLE_THREAD_SANITIZER))
    message(FATAL_ERROR "Sanitizer builds are development-only; configure with TINYEVENT_INSTALL=OFF.")
endif()

include(GNUInstallDirs)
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
set_target_properties(tinyevent PROPERTIES
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
)
# Install the supported surface explicitly, plus the implementation header
# required by the public timer templates. Other backend/test internals stay
# in the source tree and are not part of the installed interface.
target_sources(tinyevent PUBLIC
    FILE_SET api_headers TYPE HEADERS
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/include"
    FILES
        include/tinyevent/event_loop.hpp
        include/tinyevent/event_loop_thread.hpp
        include/tinyevent/io_events.hpp
        include/tinyevent/linux/signal_service.hpp
        include/tinyevent/linux/unique_fd.hpp
        include/tinyevent/registration.hpp
        include/tinyevent/result.hpp
        include/tinyevent/submission_handle.hpp
        include/tinyevent/task.hpp
        include/tinyevent/tv.hpp
        include/tinyevent/detail/timer_clock.hpp
)
target_include_directories(tinyevent PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(tinyevent PUBLIC Threads::Threads)
tinyevent_development_options(tinyevent)

if(TINYEVENT_INSTALL)
    include(CMakePackageConfigHelpers)
    set(_tinyevent_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/TinyEventLib")
    configure_package_config_file(
        cmake/TinyEventLibConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/TinyEventLibConfig.cmake"
        INSTALL_DESTINATION "${_tinyevent_package_dir}"
    )
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/TinyEventLibConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )
    install(TARGETS tinyevent EXPORT TinyEventLibTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        FILE_SET api_headers DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    )
    install(EXPORT TinyEventLibTargets
        NAMESPACE tinyevent::
        DESTINATION "${_tinyevent_package_dir}"
    )
    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/TinyEventLibConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/TinyEventLibConfigVersion.cmake"
        DESTINATION "${_tinyevent_package_dir}"
    )
    install(FILES LICENSE README.md DESTINATION "${CMAKE_INSTALL_DOCDIR}")
    install(DIRECTORY docs/ DESTINATION "${CMAKE_INSTALL_DOCDIR}/docs"
        FILES_MATCHING PATTERN "*.md" PATTERN "*.txt")
    install(FILES examples/quick_start.cpp examples/audio_io_pilot.cpp
        DESTINATION "${CMAKE_INSTALL_DOCDIR}/examples")
    unset(_tinyevent_package_dir)
endif()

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
    add_executable(tinyevent_quick_start examples/quick_start.cpp)
    target_link_libraries(tinyevent_quick_start PRIVATE tinyevent::tinyevent)
    tinyevent_development_options(tinyevent_quick_start)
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
            add_test(NAME tinyevent_quick_start_${backend}
                COMMAND tinyevent_quick_start ${backend})
            set_tests_properties(tinyevent_quick_start_${backend} PROPERTIES TIMEOUT 20)
            add_test(NAME tinyevent_audio_io_${backend}
                COMMAND tinyevent_audio_io_pilot ${backend} 12)
            add_test(NAME tinyevent_audio_io_${backend}_worker
                COMMAND tinyevent_audio_io_pilot ${backend} 12 worker)
            set_tests_properties(tinyevent_audio_io_${backend} tinyevent_audio_io_${backend}_worker
                PROPERTIES TIMEOUT 20)
        endforeach()
    endif()
endif()
