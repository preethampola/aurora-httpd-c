cmake_minimum_required(VERSION 3.20)

project(aurora_httpd_c VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

option(AURORA_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(AURORA_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

find_package(Threads REQUIRED)

function(aurora_configure_target target)
    target_compile_definitions(${target} PRIVATE _GNU_SOURCE)
    target_compile_options(${target} PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wshadow
        $<$<BOOL:${AURORA_WARNINGS_AS_ERRORS}>:-Werror>
    )
    if(AURORA_ENABLE_SANITIZERS AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE
            -fsanitize=address,undefined -fno-omit-frame-pointer
        )
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
endfunction()

add_library(aurora_c STATIC
    src/buffer.c
    src/completion_queue.c
    src/http.c
    src/thread_pool.c
)
target_include_directories(aurora_c PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(aurora_c PUBLIC Threads::Threads)
aurora_configure_target(aurora_c)

add_executable(aurora_httpd_c src/server.c)
target_link_libraries(aurora_httpd_c PRIVATE aurora_c Threads::Threads)
aurora_configure_target(aurora_httpd_c)

include(CTest)
if(BUILD_TESTING)
    add_executable(aurora_http_tests tests/http_tests.c)
    target_link_libraries(aurora_http_tests PRIVATE aurora_c)
    aurora_configure_target(aurora_http_tests)
    add_test(NAME aurora_http_unit COMMAND aurora_http_tests)

    add_test(
        NAME aurora_http_integration
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/integration_test.sh"
                     $<TARGET_FILE:aurora_httpd_c>
    )
    set_tests_properties(aurora_http_integration PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        TIMEOUT 45
        RUN_SERIAL TRUE
    )

    add_test(
        NAME aurora_http_concurrency
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/concurrency_test.sh"
                     $<TARGET_FILE:aurora_httpd_c>
    )
    set_tests_properties(aurora_http_concurrency PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        TIMEOUT 45
        RUN_SERIAL TRUE
    )
endif()
