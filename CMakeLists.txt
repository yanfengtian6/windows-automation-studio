cmake_minimum_required(VERSION 3.27)
project(WindowsAutomationStudio VERSION 0.1.0 LANGUAGES CXX RC)

if(NOT WIN32 OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    message(FATAL_ERROR "Windows Automation Studio requires Windows and Microsoft Visual C++")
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

add_library(AutomationS1Common STATIC
    src/s1/json.cpp src/s1/local.cpp src/s1/schema.cpp src/s1/window.cpp src/s1/workflow.cpp
    src/s1/flow_logic.cpp src/s1/flow_expand.cpp)
add_library(AutomationLoopback STATIC src/s1/tcp.cpp)
add_executable(AutomationAgent src/s1/agent.cpp src/s1/journal.cpp cmake/s0.rc)
add_executable(AutomationWorker src/s1/worker.cpp src/s1/uia.cpp cmake/s0.rc)
add_executable(AutomationStudio WIN32 src/s1/studio.cpp src/s1/project_view.cpp src/s1/task_view.cpp cmake/s0.rc)
add_executable(AutomationCLI src/s1/cli.cpp cmake/s0.rc)
add_executable(AutomationS1Tests tests/s1_integration.cpp src/s1/journal.cpp cmake/s0.rc)
configure_file(examples/mock-project.json mock-project.json COPYONLY)
configure_file(examples/platform-project.json platform-project.json COPYONLY)
configure_file(cmake/version.h.in generated/automation_version.h @ONLY)

foreach(target IN ITEMS AutomationMockTarget AutomationS0Probe AutomationAgent AutomationWorker AutomationStudio AutomationCLI AutomationS1Common AutomationLoopback AutomationS1Tests)
    target_include_directories(${target} PRIVATE src/probes cmake "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE WINVER=0x0601
        _WIN32_WINNT=0x0601 NTDDI_VERSION=0x06010100 NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(${target} PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>)
endforeach()
target_link_options(AutomationMockTarget PRIVATE /MANIFEST:NO /SUBSYSTEM:WINDOWS,6.01)
target_link_options(AutomationStudio PRIVATE /MANIFEST:NO /SUBSYSTEM:WINDOWS,6.01)
foreach(target IN ITEMS AutomationS0Probe AutomationAgent AutomationWorker AutomationCLI AutomationS1Tests)
    target_link_options(${target} PRIVATE /MANIFEST:NO /SUBSYSTEM:CONSOLE,6.01)
endforeach()
target_link_libraries(AutomationMockTarget PRIVATE comctl32 user32 gdi32)
target_link_libraries(AutomationS0Probe PRIVATE user32 gdi32 ole32 oleaut32 oleacc
    uiautomationcore ws2_32)
target_link_libraries(AutomationS1Common PUBLIC advapi32 ole32 shell32 user32)
target_link_libraries(AutomationLoopback PUBLIC AutomationS1Common ws2_32 bcrypt)
target_link_libraries(AutomationAgent PRIVATE AutomationLoopback)
target_link_libraries(AutomationCLI PRIVATE AutomationLoopback)
target_link_libraries(AutomationWorker PRIVATE AutomationS1Common oleaut32 oleacc uiautomationcore)
target_link_libraries(AutomationStudio PRIVATE AutomationS1Common comctl32 gdi32 comdlg32)
target_link_libraries(AutomationS1Tests PRIVATE AutomationLoopback gdi32)
