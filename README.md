# Better Scooter Bros (GTA 6 ASI Mod)

A lightweight C++ ASI/DLL quality-of-life mod for GTA 6 that keeps Jason inside his vehicle when calling and interacting with the Scooter Bros (such as for vehicle repairs), while keeping the full Scooter Bros interaction available.

## Status
Currently at **Phase 1 (Project Scaffolding)** — see [ROADMAP.md](ROADMAP.md) for the full Windows-first and Linux/Proton development plan.

## Building (Windows x64)
Requires CMake 3.20+ and a C++20 compiler (Visual Studio 2022 / MSVC, clang-cl, or MinGW-w64).

```powershell
cmake -B build -A x64
cmake --build build --config Release
```

This produces `build/Release/BetterScooterBros.asi`.

## Installation
1. Install a compatible GTA 6 ASI Loader (`dinput8.dll` or `version.dll`) into your GTA 6 game directory.
2. Copy `BetterScooterBros.asi` and `BetterScooterBros.ini` into the game directory (or your ASI loader's `plugins/` folder).

### Linux (Proton / SteamOS — Planned Phase 5)
Set your Steam launch options so Proton loads the ASI loader DLL:
```bash
WINEDLLOVERRIDES="dinput8=n,b" %command%
```
