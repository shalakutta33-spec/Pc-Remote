cmake_minimum_required(VERSION 3.16)
project(pc_remote_server LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

add_executable(pc_remote_server
    src/main.cpp
    src/capture/dda.cpp
    src/capture/cursor_shape.cpp
    src/convert/nv12.cpp
    src/encode/mft_encoder.cpp
    src/net/tcp_server.cpp
    src/net/frame_codec.cpp
    src/net/host_link.cpp
    src/input/injector.cpp
    src/sys/task_list.cpp
    src/util/log.cpp
)

target_include_directories(pc_remote_server PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

set(PC_LIBS d3d11 dxgi mfplat mfuuid ole32 uuid ws2_32 user32 gdi32 winmm advapi32 mmdevapi powrprof)

if(MSVC)
    target_compile_options(pc_remote_server PRIVATE /W3 /permissive- /EHsc /utf-8)
    target_compile_definitions(pc_remote_server PRIVATE UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
    target_link_options(pc_remote_server PRIVATE /SUBSYSTEM:CONSOLE)
else()
    target_compile_options(pc_remote_server PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable -Wno-misleading-indentation)
    target_compile_definitions(pc_remote_server PRIVATE UNICODE _UNICODE)
    target_link_options(pc_remote_server PRIVATE -static -static-libgcc -static-libstdc++)
endif()

target_link_libraries(pc_remote_server PRIVATE ${PC_LIBS})
