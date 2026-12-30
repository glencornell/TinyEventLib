cmake_minimum_required(VERSION 3.25)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(TinyEventLibExamples LANGUAGES CXX)
    set(CMAKE_CXX_EXTENSIONS OFF)
    find_package(TinyEventLib CONFIG REQUIRED)
    include(CTest)
    set(_example_tests ${BUILD_TESTING})
else()
    set(_example_tests ${TINYEVENT_BUILD_TESTS})
endif()

foreach(example quick_start periodic_timer descriptor_watch signal_shutdown worker_submission audio_io_pilot)
    set(target tinyevent_${example})
    add_executable(${target} ${example}.cpp)
    target_link_libraries(${target} PRIVATE tinyevent::tinyevent)
    # Preserve build-root example paths for the library's documented commands.
    set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
    if(COMMAND tinyevent_development_options)
        tinyevent_development_options(${target})
    endif()
endforeach()

# Allocation measurement is developer-only; standalone examples need no test
# headers, and sanitizer builds must use their own allocator interceptors.
if(COMMAND tinyevent_development_options AND
   NOT TINYEVENT_ENABLE_SANITIZERS AND NOT TINYEVENT_ENABLE_THREAD_SANITIZER)
    target_sources(tinyevent_audio_io_pilot PRIVATE "${PROJECT_SOURCE_DIR}/tests/support/allocation_probe.cpp")
    target_include_directories(tinyevent_audio_io_pilot PRIVATE "${PROJECT_SOURCE_DIR}/tests/support")
    target_compile_definitions(tinyevent_audio_io_pilot PRIVATE TINYEVENT_COUNT_ALLOCATIONS)
endif()

if(_example_tests)
    foreach(backend poll epoll)
        foreach(example quick_start periodic_timer descriptor_watch signal_shutdown worker_submission)
            add_test(NAME tinyevent_${example}_${backend}
                COMMAND tinyevent_${example} ${backend})
            set_tests_properties(tinyevent_${example}_${backend} PROPERTIES TIMEOUT 20)
        endforeach()
        add_test(NAME tinyevent_audio_io_${backend}
            COMMAND tinyevent_audio_io_pilot ${backend} 12)
        add_test(NAME tinyevent_audio_io_${backend}_worker
            COMMAND tinyevent_audio_io_pilot ${backend} 12 worker)
        set_tests_properties(tinyevent_audio_io_${backend} tinyevent_audio_io_${backend}_worker
            PROPERTIES TIMEOUT 20)
    endforeach()
endif()
