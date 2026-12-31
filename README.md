# Better Scooter Bros (Sixth Title Quality-of-Life Mod)

A lightweight, customizable C++20 quality-of-life mod for the sixth title (`1.0.2.1`) that keeps player inside his vehicle when calling Scooter Bros to fix his car, and optionally puts him straight into the driver's seat when calling Scooter Bros to deliver a new car — while leaving normal exits, story missions, and Scooter Bros interactions completely intact.

Available in **two editions**:
- **`BetterScooterBros.asi`** — VISE plugin edition (requires **VISE** `ABI 1.6+`).
- **`BetterScooterBros.dll`** — Standalone DLL edition (**no VISE dependency**, self-contained with MinHook).

## Features (Configurable via `BetterScooterBros.ini` or the Installer GUI)
- **`StayInVehicleDuringRepair`** (`true`): Fixing a car with Scooter Bros does not force player out onto the sidewalk — works on every vehicle type.
- **`AutoEnterVehicleOnCall`** (`true`): Calling Scooter Bros to deliver a new car automatically puts player into the newly delivered vehicle's driver seat (without touching Scooter Bros' scooter).
- **`OnlyWhenInsideVehicle`** (`true`): Controls whether stay-in-vehicle behavior applies only when player is already seated in a vehicle.

## Download & Installation (Windows x64)
Download the latest release from [GitHub Releases](https://github.com/Aijul/better-scooter-bros/releases):

### Option 1: 2-Click Installer (VISE `.asi` Edition)
Requires **VISE (VI Script Extender)** (`ABI 1.6+`).
1. Download and extract `BetterScooterBros-vX.Y.Z-Windows-x64-Installer.zip`.
2. Run `BetterScooterBrosInstaller.exe`, click **Browse...** to select your runner/VISE directory (the folder containing `plugins/` and `xinput1_4.dll`), toggle your preferred options, and click **Install** (or **Uninstall** to remove cleanly).

### Option 2: Manual VISE `.asi` Only (Requires VISE)
1. Download `BetterScooterBros-vX.Y.Z-Windows-x64-ASI-VISE.zip` (or standalone `BetterScooterBros.asi`).
2. Copy `BetterScooterBros.asi` and `BetterScooterBros.ini` into your VISE `plugins/` folder.

### Option 3: Standalone `.dll` (No VISE Dependency)
1. Download `BetterScooterBros-vX.Y.Z-Windows-x64-DLL-Standalone.zip` (or standalone `BetterScooterBros.dll`).
2. Load `BetterScooterBros.dll` (with `BetterScooterBros.ini` next to it) via any DLL injector or loader — **no VISE required**. It automatically detects the `1.0.2.1` game image in memory and installs its own MinHook detours.

## Building from Source (Windows x64)
Requires CMake 3.20+ and a C++20 compiler (MSVC / Visual Studio Build Tools or MinGW-w64):

```powershell
cmake -B build -A x64
cmake --build build --config Release
```

Produces `BetterScooterBros.asi`, `BetterScooterBros.dll`, and `BetterScooterBrosInstaller.exe`.

### Linux (Proton / SteamOS — On Hold)
Linux support is currently on hold while focusing on Windows.
