cmake_minimum_required(VERSION 3.14)
project(ordbook LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/O2 /W4 /EHsc)
else()
    add_compile_options(-O2 -Wall -Wextra -Wpedantic)
    if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "arm|aarch64")
        add_compile_options(-march=native)
    endif()
endif()

# Header-only library
add_library(ordbook_lib INTERFACE)
target_include_directories(ordbook_lib INTERFACE include)

# Server executable
add_executable(ordbook_server src/main.cpp)
target_link_libraries(ordbook_server PRIVATE ordbook_lib)

# Load generator executable
add_executable(load_generator src/load_generator.cpp)
target_link_libraries(load_generator PRIVATE ordbook_lib)

# Platform-specific socket libraries
if(WIN32)
    target_link_libraries(ordbook_server PRIVATE ws2_32)
    target_link_libraries(load_generator PRIVATE ws2_32)
endif()

if(UNIX AND NOT APPLE)
    target_link_libraries(ordbook_server PRIVATE pthread)
    target_link_libraries(load_generator PRIVATE pthread)
endif()
