cmake_minimum_required(VERSION 3.27)
project(WindowsAutomationStudioS0 LANGUAGES CXX RC)

if(NOT WIN32 OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    message(FATAL_ERROR "S0 requires Windows and Microsoft Visual C++")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(AutomationMockTarget WIN32
    tests/mock_target/mock.cpp cmake/s0.rc)
add_executable(AutomationS0Probe
    src/probes/main.cpp src/probes/desktop.cpp src/probes/job.cpp
    src/probes/transport.cpp cmake/s0.rc)

foreach(target IN ITEMS AutomationMockTarget AutomationS0Probe)
    target_include_directories(${target} PRIVATE src/probes cmake)
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE WINVER=0x0601
        _WIN32_WINNT=0x0601 NTDDI_VERSION=0x06010100 NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(${target} PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>)
    target_link_options(${target} PRIVATE /MANIFEST:NO)
endforeach()
target_link_options(AutomationMockTarget PRIVATE /SUBSYSTEM:WINDOWS,6.01)
target_link_options(AutomationS0Probe PRIVATE /SUBSYSTEM:CONSOLE,6.01)
target_link_libraries(AutomationMockTarget PRIVATE comctl32 user32 gdi32)
target_link_libraries(AutomationS0Probe PRIVATE user32 gdi32 ole32 oleaut32 oleacc
    uiautomationcore ws2_32)
