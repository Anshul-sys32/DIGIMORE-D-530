cmake_minimum_required(VERSION 3.24)
project(MIC32 VERSION 0.5.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
    add_definitions(-DUNICODE -D_UNICODE -DNOMINMAX -DWIN32_LEAN_AND_MEAN)
endif()

add_library(mic32_core INTERFACE)
target_include_directories(mic32_core INTERFACE src/core)
target_link_libraries(mic32_core INTERFACE ole32)

add_library(mic32_usb STATIC src/usb/usb_probe.cpp)
target_include_directories(mic32_usb PUBLIC src/usb)
target_link_libraries(mic32_usb PUBLIC mic32_core setupapi cfgmgr32)

add_library(mic32_uac STATIC src/uac/uac_probe.cpp src/uac/hardware_control.cpp)
target_include_directories(mic32_uac PUBLIC src/uac)
target_link_libraries(mic32_uac PUBLIC mic32_core ole32 oleaut32 uuid ksuser propsys winmm)

add_library(mic32_hid STATIC src/hid/hid_listener.cpp)
target_include_directories(mic32_hid PUBLIC src/hid)
target_link_libraries(mic32_hid PUBLIC mic32_core hid setupapi)

add_library(mic32_audio STATIC src/audio/capture.cpp)
target_include_directories(mic32_audio PUBLIC src/audio)
target_link_libraries(mic32_audio PUBLIC mic32_uac)

add_executable(mic32 src/cli/main.cpp)
target_link_libraries(mic32 PRIVATE mic32_core mic32_usb mic32_uac mic32_hid mic32_audio)
add_executable(mic32-studio WIN32 src/gui/studio.cpp)
target_link_libraries(mic32-studio PRIVATE mic32_core mic32_usb mic32_uac comctl32 shell32 user32 gdi32)
