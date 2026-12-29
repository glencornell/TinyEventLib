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
