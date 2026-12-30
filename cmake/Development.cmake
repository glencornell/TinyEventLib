# Project-only options: do not impose warning settings on downstream consumers.
function(tinyevent_development_options target)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion)
        if(TINYEVENT_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
        if(TINYEVENT_ENABLE_SANITIZERS)
            target_compile_options(${target} PRIVATE
                -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${target} PRIVATE -fsanitize=address,undefined)
        endif()
        if(TINYEVENT_ENABLE_THREAD_SANITIZER)
            target_compile_options(${target} PRIVATE
                -fsanitize=thread -fno-omit-frame-pointer)
            target_link_options(${target} PRIVATE -fsanitize=thread)
        endif()
    elseif(TINYEVENT_ENABLE_SANITIZERS OR TINYEVENT_ENABLE_THREAD_SANITIZER)
        message(FATAL_ERROR "Sanitizers requested for an unsupported compiler.")
    endif()
endfunction()
