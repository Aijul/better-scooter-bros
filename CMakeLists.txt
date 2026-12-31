cmake_minimum_required(VERSION 3.20)
project(BetterScooterBros VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()

# Fetch VISE (VI Script Extender) header-only C++20 SDK
FetchContent_Declare(
    vise_sdk_repo
    GIT_REPOSITORY https://github.com/letilav0/VISE.git
    GIT_TAG        main
    GIT_SHALLOW    TRUE
)
FetchContent_Populate(vise_sdk_repo)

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

# Output as BetterScooterBros.asi
set_target_properties(BetterScooterBros PROPERTIES
    OUTPUT_NAME "BetterScooterBros"
    PREFIX ""
    SUFFIX ".asi"
)

if (MSVC)
    target_compile_options(BetterScooterBros PRIVATE /W4 /permissive- /Zc:__cplusplus)
    set_property(TARGET BetterScooterBros PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
elseif (MINGW)
    target_compile_options(BetterScooterBros PRIVATE -Wall -Wextra)
    target_link_options(BetterScooterBros PRIVATE -static -static-libgcc -static-libstdc++)
endif()

target_compile_definitions(BetterScooterBros PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

# Two-click native Windows GUI Installer & Uninstaller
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

if (MSVC)
    target_compile_options(BetterScooterBrosInstaller PRIVATE /W4 /permissive- /Zc:__cplusplus)
    set_property(TARGET BetterScooterBrosInstaller PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
elseif (MINGW)
    target_compile_options(BetterScooterBrosInstaller PRIVATE -Wall -Wextra)
    target_link_options(BetterScooterBrosInstaller PRIVATE -static -static-libgcc -static-libstdc++)
endif()
