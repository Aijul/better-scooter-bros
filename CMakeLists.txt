cmake_minimum_required(VERSION 3.20)
project(BetterScooterBros VERSION 0.6.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()

# 1. Fetch VISE (VI Script Extender) header-only C++20 SDK for BetterScooterBros.asi
FetchContent_Declare(
    vise_sdk_repo
    GIT_REPOSITORY https://github.com/letilav0/VISE.git
    GIT_TAG        main
    GIT_SHALLOW    TRUE
)
FetchContent_Populate(vise_sdk_repo)

# 2. Fetch MinHook for the zero-VISE standalone BetterScooterBros.dll
FetchContent_Declare(
    minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG        v1.3.4
)
FetchContent_MakeAvailable(minhook)

# --- Target 1: BetterScooterBros.asi (VISE Plugin) ---
add_library(BetterScooterBros MODULE
    src/vise_plugin.cpp
    src/config.cpp
    src/config.hpp
    src/logger.cpp
    src/logger.hpp
)

target_include_directories(BetterScooterBros PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${vise_sdk_repo_SOURCE_DIR}/sdk/include
)

set_target_properties(BetterScooterBros PROPERTIES
    OUTPUT_NAME "BetterScooterBros"
    PREFIX ""
    SUFFIX ".asi"
)

target_compile_definitions(BetterScooterBros PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

# --- Target 2: BetterScooterBros.dll (Standalone, No VISE Dependency) ---
add_library(BetterScooterBrosStandalone SHARED
    src/standalone_dll.cpp
    src/config.cpp
    src/config.hpp
    src/logger.cpp
    src/logger.hpp
)

target_include_directories(BetterScooterBrosStandalone PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(BetterScooterBrosStandalone PRIVATE
    minhook
)

set_target_properties(BetterScooterBrosStandalone PROPERTIES
    OUTPUT_NAME "BetterScooterBros"
    PREFIX ""
    SUFFIX ".dll"
)

target_compile_definitions(BetterScooterBrosStandalone PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

# --- Target 3: BetterScooterBrosInstaller.exe (Two-Click Native GUI Installer) ---
add_executable(BetterScooterBrosInstaller WIN32
    installer/main.cpp
    installer/installer.rc
)

target_link_libraries(BetterScooterBrosInstaller PRIVATE
    shell32
    ole32
)

target_compile_definitions(BetterScooterBrosInstaller PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

foreach(tgt IN ITEMS BetterScooterBros BetterScooterBrosStandalone BetterScooterBrosInstaller)
    if (MSVC)
        target_compile_options(${tgt} PRIVATE /W4 /permissive- /Zc:__cplusplus)
        set_property(TARGET ${tgt} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    elseif (MINGW)
        target_compile_options(${tgt} PRIVATE -Wall -Wextra)
        target_link_options(${tgt} PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endforeach()

if (MSVC)
    set_property(TARGET minhook PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
