cmake_minimum_required(VERSION 3.24)
project(syscall_selftest LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(syscall_selftest
    ../syscall_selftest.cpp
    ../../src/syscall.cpp)
target_include_directories(syscall_selftest PRIVATE ../../src)
