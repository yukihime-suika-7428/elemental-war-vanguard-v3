cmake_minimum_required(VERSION 3.20)
project(ElementalWarVanguard LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/O2 /EHsc /utf-8 /W3)
else()
    add_compile_options(-O3 -Wall -Wextra)
endif()

add_executable(elemwar_engine src/main.cpp)
add_executable(sample_bot bots/sample_bot.cpp)
