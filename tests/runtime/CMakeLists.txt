function(tinyevent_add_test name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE tinyevent::tinyevent)
    tinyevent_development_options(${name})
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 20)
endfunction()

tinyevent_add_test(tinyevent_baseline baseline.cpp)
tinyevent_add_test(tinyevent_result_test result_test.cpp)
tinyevent_add_test(tinyevent_unique_fd_test unique_fd_test.cpp)
tinyevent_add_test(tinyevent_registration_test registration_test.cpp)
tinyevent_add_test(tinyevent_event_loop_test event_loop_test.cpp)
tinyevent_add_test(tinyevent_readiness_test readiness_test.cpp)
tinyevent_add_test(tinyevent_poll_backend_test poll_backend_test.cpp)
tinyevent_add_test(tinyevent_epoll_backend_test epoll_backend_test.cpp)
tinyevent_add_test(tinyevent_signal_service_test signal_service_test.cpp)
tinyevent_add_test(tinyevent_submission_test submission_test.cpp)
tinyevent_add_test(tinyevent_timer_test timer_test.cpp)
tinyevent_add_test(tinyevent_event_loop_thread_test event_loop_thread_test.cpp)

# Compile each public header alone in a separate translation unit.
file(GLOB_RECURSE public_headers CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/include/tinyevent/*.hpp")
foreach(header IN LISTS public_headers)
    file(RELATIVE_PATH relative_header "${PROJECT_SOURCE_DIR}/include" "${header}")
    string(MAKE_C_IDENTIFIER "${relative_header}" header_id)
    set(probe "${CMAKE_CURRENT_BINARY_DIR}/header_${header_id}.cpp")
    file(WRITE "${probe}" "#include <${relative_header}>\n")
    target_sources(tinyevent_baseline PRIVATE "${probe}")
endforeach()

tinyevent_add_test(tinyevent_bounded_profile_test bounded_profile_test.cpp)
target_include_directories(tinyevent_bounded_profile_test PRIVATE "${PROJECT_SOURCE_DIR}/tests/support")
if(NOT TINYEVENT_ENABLE_SANITIZERS AND NOT TINYEVENT_ENABLE_THREAD_SANITIZER)
    target_sources(tinyevent_bounded_profile_test PRIVATE "${PROJECT_SOURCE_DIR}/tests/support/allocation_probe.cpp")
    target_compile_definitions(tinyevent_bounded_profile_test PRIVATE TINYEVENT_COUNT_ALLOCATIONS)
endif()

if(NOT BUILD_SHARED_LIBS)
    tinyevent_add_test(tinyevent_fault_injection_test
        fault_injection_test.cpp
        "${PROJECT_SOURCE_DIR}/tests/support/syscall_faults.cpp")
    target_include_directories(tinyevent_fault_injection_test PRIVATE "${PROJECT_SOURCE_DIR}/tests/support")
    if(NOT TINYEVENT_ENABLE_SANITIZERS AND NOT TINYEVENT_ENABLE_THREAD_SANITIZER)
        target_sources(tinyevent_fault_injection_test PRIVATE "${PROJECT_SOURCE_DIR}/tests/support/allocation_probe.cpp")
        target_compile_definitions(tinyevent_fault_injection_test PRIVATE TINYEVENT_COUNT_ALLOCATIONS)
    endif()
    foreach(symbol fcntl close eventfd epoll_create1 epoll_ctl signalfd pthread_sigmask read write)
        target_link_options(tinyevent_fault_injection_test PRIVATE "LINKER:--wrap=${symbol}")
    endforeach()
endif()

tinyevent_add_test(tinyevent_reliability_test reliability_test.cpp)
set_tests_properties(tinyevent_reliability_test PROPERTIES TIMEOUT 60)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_test(NAME tinyevent_nodiscard_contract
        COMMAND "${CMAKE_COMMAND}"
            "-DCXX=${CMAKE_CXX_COMPILER}"
            "-DCXX_FLAGS=${CMAKE_CXX_FLAGS}"
            "-DINCLUDE_DIR=${PROJECT_SOURCE_DIR}/include"
            "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/nodiscard_probe.cpp"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/check_nodiscard.cmake")
    set_tests_properties(tinyevent_nodiscard_contract PROPERTIES TIMEOUT 120)
endif()
