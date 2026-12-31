cmake_minimum_required(VERSION 3.24)
project(hairfall VERSION 0.1.0 LANGUAGES CXX)

# Lets the guide lines of a groom fall under their own weight onto a body, with the strands of Jolt Physics.
# A trial beside UzToolbox (2026-12-31), built alone: cmake -S . -B out && cmake --build out --config Release
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(USE_STATIC_MSVC_RUNTIME_LIBRARY ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(ENABLE_INSTALL OFF)
set(ENABLE_OBJECT_STREAM OFF)
set(INTERPROCEDURAL_OPTIMIZATION OFF)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(JPH_USE_DX12 OFF)
set(JPH_USE_VK OFF)
set(JPH_USE_MTL OFF)
set(JPH_USE_CPU_COMPUTE ON)

# Jolt Physics 5.7.0 (MIT). A copy on the disk is taken with -DFETCHCONTENT_SOURCE_DIR_JOLT=<JoltPhysics-5.7.0>.
include(FetchContent)
FetchContent_Declare(jolt
    URL https://github.com/jrouwe/JoltPhysics/archive/refs/tags/v5.7.0.zip
    URL_HASH SHA256=e98f1c5b3e7227a96e7aef9c7ffc25fb35bb1cfe16c69207442bd4c1a447d924
    SOURCE_SUBDIR Build)
FetchContent_MakeAvailable(jolt)

add_executable(hairfall src/main.cpp)
target_include_directories(hairfall SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party)
target_link_libraries(hairfall PRIVATE Jolt)
if(MSVC)
    target_compile_options(hairfall PRIVATE /W4 /permissive- /utf-8 /EHsc)
    target_compile_definitions(hairfall PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
endif()
