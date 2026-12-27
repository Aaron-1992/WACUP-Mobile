cmake_minimum_required(VERSION 3.20)
project(chip8bit_native LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(chip8bit_core
    src/midi.cpp
    src/converter.cpp
)
target_include_directories(chip8bit_core PUBLIC include)
target_compile_features(chip8bit_core PUBLIC cxx_std_17)
if(WIN32)
    target_compile_definitions(chip8bit_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(MSVC)
    target_compile_options(chip8bit_core PRIVATE /W4 /utf-8)
else()
    target_compile_options(chip8bit_core PRIVATE -Wall -Wextra -pedantic)
endif()

add_executable(chip8bit_native
    src/main.cpp
    src/cli.cpp
)
target_link_libraries(chip8bit_native PRIVATE chip8bit_core)
if(WIN32)
    target_sources(chip8bit_native PRIVATE src/ui_win32.cpp)
    target_link_libraries(chip8bit_native PRIVATE comdlg32 winmm)
    if(MSVC)
        target_compile_options(chip8bit_native PRIVATE /W4 /utf-8)
    endif()
endif()
set_target_properties(chip8bit_native PROPERTIES OUTPUT_NAME "chip8bit-native")

add_executable(chip8bit_core_tests tests.cpp)
target_link_libraries(chip8bit_core_tests PRIVATE chip8bit_core)
if(MSVC)
    target_compile_options(chip8bit_core_tests PRIVATE /W4 /utf-8)
endif()

enable_testing()
add_test(NAME chip8bit_core_tests COMMAND chip8bit_core_tests)
