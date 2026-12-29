cmake_minimum_required(VERSION 3.16)

project(drift C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(DRIFT_SOURCES
    core/main.c
    core/driver.c
    core/lexer.c
    core/parser.c
    core/analysis.c
    codegen/codegen.c
    codegen/x86.c
    codegen/arm.c
    toolchain/toolchain.c
    toolchain/config.c
    modules/modules.c
    runtime/runtime_registry.c
    toolchain/path_utils.c
    toolchain/platform_common.c
)

if(WIN32)
    list(APPEND DRIFT_SOURCES toolchain/platform_windows.c)
else()
    list(APPEND DRIFT_SOURCES toolchain/platform_posix.c)
endif()

add_executable(drift ${DRIFT_SOURCES})

# Allow relative includes like "../core/drift.h" to resolve.
target_include_directories(drift PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

if(MSVC)
    target_compile_options(drift PRIVATE /W4)
else()
    target_compile_options(drift PRIVATE -Wall -Wextra -Wpedantic)
endif()

find_package(Python3 COMPONENTS Interpreter)

if(Python3_Interpreter_FOUND)
    enable_testing()
    add_test(
        NAME drift-toolchain-tests
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/../tests/run_tests.py
                --binary $<TARGET_FILE:drift>
    )
endif()