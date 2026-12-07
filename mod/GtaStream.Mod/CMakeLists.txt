# GtaStream.asi, the GTA V side of the studio protocol. Built on Windows with MSVC (GitHub Actions, .github/workflows/mod.yml):
#   cmake -S mod/GtaStream.Mod -B build -A x64 && cmake --build build --config Release
cmake_minimum_required(VERSION 3.21)
project(GtaStreamMod CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static C++ runtime: the Proton prefix needs no extra Visual C++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

# Loader: stays in the game, (re)loads the core when GtaStreamCore.dll changes.
add_library(GtaStream SHARED src/loader.cpp)
set_target_properties(GtaStream PROPERTIES SUFFIX ".asi" PREFIX "")
target_compile_options(GtaStream PRIVATE /utf-8 /W4 /permissive- /wd4100)
target_compile_definitions(GtaStream PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)

# Core: game logic and WebSocket server, swapped at runtime.
add_library(GtaStreamCore SHARED src/core.cpp src/game.cpp src/recorder.cpp src/server.cpp)
set_target_properties(GtaStreamCore PROPERTIES PREFIX "")
target_compile_options(GtaStreamCore PRIVATE /utf-8 /W4 /permissive- /wd4100)
target_compile_definitions(GtaStreamCore PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN GTASTREAM_CORE)
target_link_libraries(GtaStreamCore PRIVATE ws2_32)
