# Run the supported compiler against small positive and negative controls.
# A negative test must fail for the nodiscard/unused-result diagnostic, not
# merely because the header or toolchain is broken.
separate_arguments(extra_flags NATIVE_COMMAND "${CXX_FLAGS}")
foreach(probe RANGE 1 7)
    set(command "${CXX}" ${extra_flags} -std=c++23 "-I${INCLUDE_DIR}"
        -Werror=unused-result -fsyntax-only "-DPROBE=${probe}" "${SOURCE}")
    execute_process(COMMAND ${command}
        RESULT_VARIABLE positive OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
    if(NOT positive EQUAL 0)
        message(FATAL_ERROR "Positive nodiscard probe ${probe} failed:\n${stdout}\n${stderr}")
    endif()
    execute_process(COMMAND ${command} -DDISCARD
        RESULT_VARIABLE negative OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
    if(negative EQUAL 0 OR NOT stderr MATCHES "nodiscard|unused-result")
        message(FATAL_ERROR "Expected nodiscard diagnostic for probe ${probe}:\n${stdout}\n${stderr}")
    endif()
endforeach()
