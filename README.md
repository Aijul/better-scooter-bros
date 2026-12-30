# Better Scooter Bros (Sixth Title ASI Mod)

A lightweight, highly customizable C++ ASI/DLL quality-of-life mod for the sixth title that gives players control over vehicle behavior when calling and interacting with the Scooter Bros — such as staying inside the car during repairs and optionally auto-entering the vehicle on call — while keeping the full Scooter Bros interaction available.

## Features (Configurable via `BetterScooterBros.ini`)
- **`AutoEnterVehicleOnCall`**: Automatically get inside your vehicle whenever you call Scooter Bros.
- **`StayInVehicleDuringRepair`**: Fixing a car while inside it does not force your character out of the vehicle.
- **`OnlyWhenInsideVehicle`**: Choose whether the stay-in-vehicle behavior applies only when you are already inside the vehicle.
- **`KeepInteractionAvailable`**: Keeps Scooter Bros interaction prompts and repair flow working while seated.
- **`AllowManualExit`**: Lets you manually exit the vehicle at any time during the interaction.

## Status
Currently at **Phase 1 (Project Scaffolding)** — see [ROADMAP.md](ROADMAP.md) for the full Windows-first and Linux/Proton development plan.

## Building (Windows x64)
Requires CMake 3.20+ and a C++20 compiler (Visual Studio 2022 / MSVC, clang-cl, or MinGW-w64).

```powershell
cmake -B build -A x64
cmake --build build --config Release
```

This produces `build/Release/BetterScooterBros.asi`.

## Installation (2-Click Installer)
1. Download and extract the release archive.
2. Run `BetterScooterBrosInstaller.exe`, click **Browse...** to select your sixth title game directory, and click **Install** (or **Uninstall** to remove all mod files cleanly).
   - If your ASI loader uses a `plugins/` subfolder, the installer automatically places files there and preserves any existing `BetterScooterBros.ini` customizations.

### Manual Installation
1. Install a compatible ASI Loader (`dinput8.dll` or `version.dll`) into your sixth title game directory.
2. Copy `BetterScooterBros.asi`, `BetterScooterBros.ini`, and `signatures.ini` into the game directory (or `plugins/`).

### Linux (Proton / SteamOS — Planned Phase 5)
Set your Steam launch options so Proton loads the ASI loader DLL:
```bash
WINEDLLOVERRIDES="dinput8=n,b" %command%
```
