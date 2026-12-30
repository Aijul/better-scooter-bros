cmake_minimum_required(VERSION 3.20)
project(BetterScooterBros VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

# MinHook: lightweight x64 function hooking library (Windows & Wine/Proton friendly)
FetchContent_Declare(
    minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG        v1.3.4
)
FetchContent_MakeAvailable(minhook)

add_library(BetterScooterBros SHARED
    src/dllmain.cpp
    src/mod.cpp
    src/mod.hpp
    src/config.cpp
    src/config.hpp
    src/logger.cpp
    src/logger.hpp
    src/pattern_scanner.cpp
    src/pattern_scanner.hpp
    src/signatures.cpp
    src/signatures.hpp
    src/state_tracker.cpp
    src/state_tracker.hpp
    src/hooks/scooter_bros_hooks.cpp
    src/hooks/scooter_bros_hooks.hpp
)

target_include_directories(BetterScooterBros PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(BetterScooterBros PRIVATE
    minhook
)

# Output as BetterScooterBros.asi instead of .dll
set_target_properties(BetterScooterBros PROPERTIES
    OUTPUT_NAME "BetterScooterBros"
    PREFIX ""
    SUFFIX ".asi"
)

if (MSVC)
    target_compile_options(BetterScooterBros PRIVATE /W4 /permissive- /Zc:__cplusplus)
    # Static runtime minimizes external redistributable issues on Windows and Proton/Wine
    set_property(TARGET BetterScooterBros PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set_property(TARGET minhook PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
elseif (MINGW)
    target_compile_options(BetterScooterBros PRIVATE -Wall -Wextra)
    target_link_options(BetterScooterBros PRIVATE -static -static-libgcc -static-libstdc++)
endif()

target_compile_definitions(BetterScooterBros PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

# Two-click native Windows / Wine GUI Installer & Uninstaller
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
