cmake_minimum_required(VERSION 3.16)

project(jpgpack_container VERSION 1.0.0 LANGUAGES CXX)

find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(jpgpack_core STATIC
    src/common.cpp
    src/fileio.cpp
    src/batch.cpp
)
target_include_directories(jpgpack_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(jpgpack_core PUBLIC Threads::Threads)

if(MSVC)
    target_compile_options(jpgpack_core PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(jpgpack_core PRIVATE -Wall -Wextra -Wpedantic)
    if(UNIX)
        target_compile_definitions(jpgpack_core PRIVATE _FILE_OFFSET_BITS=64)
    endif()
endif()

add_executable(jpgpack src/jpgpack.cpp)
target_link_libraries(jpgpack PRIVATE jpgpack_core)

add_executable(jpgrestore src/jpgrestore.cpp)
target_link_libraries(jpgrestore PRIVATE jpgpack_core)

if(MSVC)
    target_compile_options(jpgpack PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(jpgrestore PRIVATE /W4 /permissive- /utf-8)
endif()

if(MINGW)
    # wmain() entry point plus self-contained executables (no MinGW DLLs).
    target_link_options(jpgpack PRIVATE -municode -static)
    target_link_options(jpgrestore PRIVATE -municode -static)
endif()

install(TARGETS jpgpack jpgrestore RUNTIME DESTINATION bin)
