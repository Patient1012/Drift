cmake_minimum_required(VERSION 3.16)

project(drift C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(DRIFT_SOURCES
    main.c
    driver.c
    lexer.c
    parser.c
    codegen.c
    x86.c
    arm.c
    toolchain.c
    config.c
    modules.c
)

if(WIN32)
    list(APPEND DRIFT_SOURCES platform_windows.c)
else()
    list(APPEND DRIFT_SOURCES platform_posix.c)
endif()

add_executable(drift ${DRIFT_SOURCES})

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
