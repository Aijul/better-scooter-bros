# Better Scooter Bros (Sixth Title ASI Mod)

A lightweight, highly customizable C++ ASI/DLL quality-of-life mod for the sixth title that gives players control over vehicle behavior when calling and interacting with the Scooter Bros — such as staying inside the car during repairs and optionally auto-entering the vehicle on call — while keeping the full Scooter Bros interaction available.

## Features (Configurable via `BetterScooterBros.ini`)
- **`AutoEnterVehicleOnCall`**: Automatically get inside your vehicle whenever you call Scooter Bros.
- **`StayInVehicleDuringRepair`**: Fixing a car while inside it does not force your character out of the vehicle (while keeping Scooter Bros interactions working).
- **`OnlyWhenInsideVehicle`**: Choose whether the stay-in-vehicle behavior applies only when you are already inside the vehicle.

## Status
Currently at **Phase 1 (Project Scaffolding)** — see [ROADMAP.md](ROADMAP.md) for the full Windows-first and Linux/Proton development plan.

## Building (Windows x64)
Requires CMake 3.20+ and a C++20 compiler (Visual Studio 2022 / MSVC, clang-cl, or MinGW-w64).

```powershell
cmake -B build -A x64
cmake --build build --config Release
```

This produces `build/Release/BetterScooterBros.asi`.

## Download & Installation (Windows x64)
Each release provides two options:

### Option 1: 2-Click Installer (`.exe` Package)
1. Download and extract `BetterScooterBros-vX.Y.Z-Windows-x64-Installer.zip`.
2. Run `BetterScooterBrosInstaller.exe`, click **Browse...** to select your sixth title game directory, toggle your preferred options (`OnlyWhenInsideVehicle`, `AutoEnterVehicleOnCall`, `StayInVehicleDuringRepair`, `DebugLog`), and click **Install** (or **Uninstall** to remove all mod files cleanly).
   - Automatically detects a `plugins/` subfolder if present, checks for **VISE** (`xinput1_4.dll`) or another ASI loader, and includes a **Build ASI** button if you want to recompile `BetterScooterBros.asi` from a cloned repo with CMake + MSVC.

### Option 2: Standalone ASI/DLL Only (Manual)
1. Install **VISE** (VI Script Extender) or another compatible ASI loader into your sixth title game directory.
2. Download `BetterScooterBros-vX.Y.Z-Windows-x64-ASI-Only.zip` (or standalone `BetterScooterBros.asi`) and copy the files into your game directory (or `plugins/`).

### Linux (Proton / SteamOS — On Hold)
Linux support is currently on hold while focusing on Windows. Steam launch override for future testing:
```bash
WINEDLLOVERRIDES="dinput8=n,b" %command%
```
