cmake_minimum_required(VERSION 3.20)
project(JpegStego LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

add_library(stego_core STATIC
    src/jpeg.cpp
    src/stego.cpp
)
target_include_directories(stego_core PUBLIC src)

add_executable(stego src/main.cpp)
target_link_libraries(stego PRIVATE stego_core)
