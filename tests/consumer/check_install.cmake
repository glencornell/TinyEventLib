cmake_minimum_required(VERSION 3.25)
# Run against an already-built, unsanitized, library-only configuration.
# All temporary files are isolated under a dedicated subdirectory of the build.
foreach(required BUILD_DIR SOURCE_DIR CXX SHARED)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "Missing ${required}")
    endif()
endforeach()
if(NOT EXISTS "${BUILD_DIR}/CMakeCache.txt" OR NOT IS_ABSOLUTE "${BUILD_DIR}")
    message(FATAL_ERROR "BUILD_DIR must be an existing absolute CMake build directory")
endif()
if(NOT DEFINED CONFIG)
    set(CONFIG Release)
endif()
if(NOT DEFINED CXX_FLAGS)
    set(CXX_FLAGS "")
endif()

function(run)
    execute_process(COMMAND ${ARGV} COMMAND_ERROR_IS_FATAL ANY)
endfunction()

set(root "${BUILD_DIR}/package-smoke")
file(REMOVE_RECURSE "${root}")
file(MAKE_DIRECTORY "${root}")
set(stage "${root}/stage")
set(prefix "${root}/relocated package")
run("${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config "${CONFIG}" --prefix "${stage}")
file(RENAME "${stage}" "${prefix}")

# Check the actual installation is deliberately small; the detail timer
# header is necessary for templates, other detail headers are not exported.
file(GLOB_RECURSE actual_headers LIST_DIRECTORIES FALSE
    RELATIVE "${prefix}/include" "${prefix}/include/*")
set(expected_headers
    tinyevent/detail/timer_clock.hpp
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
)
list(SORT actual_headers)
list(SORT expected_headers)
if(NOT actual_headers STREQUAL expected_headers)
    message(FATAL_ERROR "Unexpected installed headers: ${actual_headers}")
endif()

if(SHARED)
    if(NOT EXISTS "${prefix}/lib/libtinyevent.so" OR
       NOT EXISTS "${prefix}/lib/libtinyevent.so.2" OR
       NOT EXISTS "${prefix}/lib/libtinyevent.so.2.0.0" OR
       EXISTS "${prefix}/lib/libtinyevent.a")
        message(FATAL_ERROR "Expected versioned shared library")
    endif()
else()
    if(NOT EXISTS "${prefix}/lib/libtinyevent.a" OR
       EXISTS "${prefix}/lib/libtinyevent.so")
        message(FATAL_ERROR "Expected static archive")
    endif()
endif()
if(NOT EXISTS "${prefix}/share/doc/TinyEventLib/LICENSE" OR
   NOT EXISTS "${prefix}/share/doc/TinyEventLib/docs/api.md" OR
   NOT EXISTS "${prefix}/share/doc/TinyEventLib/docs/architecture.md" OR
   NOT EXISTS "${prefix}/share/doc/TinyEventLib/examples/README.md" OR
   NOT EXISTS "${prefix}/share/doc/TinyEventLib/examples/CMakeLists.txt")
    message(FATAL_ERROR "Missing installed license, documentation or examples")
endif()
if(EXISTS "${prefix}/bin" OR EXISTS "${prefix}/tests")
    message(FATAL_ERROR "Developer executables/tests must not be installed")
endif()

file(GLOB package_files "${prefix}/lib/cmake/TinyEventLib/*.cmake")
foreach(required TinyEventLibConfig.cmake TinyEventLibConfigVersion.cmake TinyEventLibTargets.cmake)
    if(NOT EXISTS "${prefix}/lib/cmake/TinyEventLib/${required}")
        message(FATAL_ERROR "Missing installed package file ${required}")
    endif()
endforeach()
foreach(package_file IN LISTS package_files)
    file(READ "${package_file}" content)
    foreach(forbidden "${SOURCE_DIR}" "${BUILD_DIR}" "${stage}")
        string(FIND "${content}" "${forbidden}" match)
        if(NOT match EQUAL -1)
            message(FATAL_ERROR "Nonrelocatable path in ${package_file}: ${forbidden}")
        endif()
    endforeach()
endforeach()

# Copy the consumer into an independent source directory. It only receives
# the relocated package and its own compiler flags, never project include
# paths or test/internal linking options.
file(COPY "${SOURCE_DIR}/tests/consumer/" DESTINATION "${root}/consumer-source")
set(consumer_source "${root}/consumer-source")
run("${CMAKE_COMMAND}" -S "${consumer_source}" -B "${root}/installed-consumer"
    "-DCMAKE_CXX_COMPILER=${CXX}" "-DCMAKE_CXX_FLAGS=${CXX_FLAGS}"
    "-DCMAKE_BUILD_TYPE=${CONFIG}" "-DTINY_TEST_PREFIX=${prefix}"
    "-DCMAKE_PREFIX_PATH=${prefix}")
run("${CMAKE_COMMAND}" --build "${root}/installed-consumer" --config "${CONFIG}" --parallel 2)
run("${CMAKE_CTEST_COMMAND}" --test-dir "${root}/installed-consumer"
    -C "${CONFIG}" --output-on-failure)

# Build the actual installed example sources using only the relocated package.
run("${CMAKE_COMMAND}" -S "${prefix}/share/doc/TinyEventLib/examples" -B "${root}/installed-examples"
    "-DCMAKE_CXX_COMPILER=${CXX}" "-DCMAKE_CXX_FLAGS=${CXX_FLAGS}"
    "-DCMAKE_BUILD_TYPE=${CONFIG}" "-DCMAKE_PREFIX_PATH=${prefix}"
    "-DTinyEventLib_DIR=${prefix}/lib/cmake/TinyEventLib" "-DBUILD_TESTING=ON")
run("${CMAKE_COMMAND}" --build "${root}/installed-examples" --config "${CONFIG}" --parallel 2)
run("${CMAKE_CTEST_COMMAND}" --test-dir "${root}/installed-examples"
    -C "${CONFIG}" --output-on-failure)

# Repeat with a source-embedded consumer and no install/test/example options.
run("${CMAKE_COMMAND}" -S "${consumer_source}" -B "${root}/embedded-consumer"
    "-DCMAKE_CXX_COMPILER=${CXX}" "-DCMAKE_CXX_FLAGS=${CXX_FLAGS}"
    "-DCMAKE_BUILD_TYPE=${CONFIG}" "-DBUILD_SHARED_LIBS=${SHARED}"
    "-DTINY_TEST_SOURCE=${SOURCE_DIR}")
run("${CMAKE_COMMAND}" --build "${root}/embedded-consumer" --config "${CONFIG}" --parallel 2)
run("${CMAKE_CTEST_COMMAND}" --test-dir "${root}/embedded-consumer"
    -C "${CONFIG}" --output-on-failure)
message(STATUS "Relocated installation and embedded consumer passed")
