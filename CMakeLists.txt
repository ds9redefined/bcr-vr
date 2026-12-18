cmake_minimum_required(VERSION 3.20)
project(bcrvr LANGUAGES C CXX)

# bcr.exe is a 32-bit process, so the proxy DLL must be 32-bit too.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "Configure for 32-bit: cmake -A Win32 ...")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Static OpenXR loader so the mod ships as a single d3d9.dll.
include(FetchContent)
set(DYNAMIC_LOADER OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
set(BUILD_CONFORMANCE_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(openxr
    GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
    GIT_TAG release-1.1.65
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(openxr)

add_library(bcrvr SHARED
    src/dllmain.cpp
    src/log.cpp
    src/config.cpp
    src/d3d9_hooks.cpp
    src/render_hooks.cpp
    src/frame_share.cpp
    src/vr_runtime.cpp
    src/vr_input.cpp
    src/xinput_hook.cpp
    src/lua_bridge.cpp
    src/head_pose.cpp
    src/vtable_indices.c
    src/exports.def)

set_target_properties(bcrvr PROPERTIES OUTPUT_NAME d3d9)
target_compile_definitions(bcrvr PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
target_compile_options(bcrvr PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4 /permissive->)
# Never link d3d9.lib: this DLL *is* d3d9.dll; the real one is loaded from System32 at runtime.
target_link_libraries(bcrvr PRIVATE openxr_loader d3d11 dxgi)

# Optional: cmake --build build --target install_game copies the DLL and ini into the game folder.
# Pass -DBCR_GAME_DIR=... when configuring if the game is installed elsewhere.
set(BCR_GAME_DIR "C:/Program Files (x86)/Steam/steamapps/common/Bionic Commando Rearmed" CACHE PATH "Game install folder")
add_custom_target(install_game
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:bcrvr> "${BCR_GAME_DIR}/d3d9.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/bcrvr.ini" "${BCR_GAME_DIR}/bcrvr.ini"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/lua/bcrvr.lua" "${BCR_GAME_DIR}/bcrvr.lua"
    DEPENDS bcrvr
    COMMENT "Installing d3d9.dll, bcrvr.ini, bcrvr.lua into ${BCR_GAME_DIR}")
