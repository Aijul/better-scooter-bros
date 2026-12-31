# Better Scooter Bros (Sixth Title VISE ASI Mod)

A lightweight, customizable C++20 VISE `.asi` quality-of-life mod for the sixth title (`1.0.2.1`) that keeps player inside his vehicle when calling Scooter Bros to fix his car, and optionally puts him straight into the driver's seat when calling Scooter Bros to deliver a new car — while leaving normal exits, story missions, and Scooter Bros interactions completely intact.

## Features (Configurable via `BetterScooterBros.ini` or the Installer GUI)
- **`StayInVehicleDuringRepair`** (`true`): Fixing a car with Scooter Bros does not force player out onto the sidewalk — works on every vehicle type.
- **`AutoEnterVehicleOnCall`** (`true`): Calling Scooter Bros to deliver a new car automatically puts player into the newly delivered vehicle's driver seat (without touching Scooter Bros' scooter).
- **`OnlyWhenInsideVehicle`** (`true`): Controls whether stay-in-vehicle behavior applies only when player is already seated in a vehicle.

## Requirements
- **VISE (VI Script Extender)** (`ABI 1.6+`)

## Download & Installation (Windows x64)
Each release on [GitHub Releases](https://github.com/Aijul/better-scooter-bros/releases) provides two options:

### Option 1: 2-Click Installer (`.exe` Package)
1. Download and extract `BetterScooterBros-vX.Y.Z-Windows-x64-Installer.zip`.
2. Run `BetterScooterBrosInstaller.exe`, click **Browse...** to select your runner/VISE directory (the folder containing `plugins/` and `xinput1_4.dll`), toggle your preferred options, and click **Install** (or **Uninstall** to remove cleanly).

### Option 2: Standalone ASI Only (Manual)
1. Download `BetterScooterBros-vX.Y.Z-Windows-x64-ASI-Only.zip` (or standalone `BetterScooterBros.asi`).
2. Copy `BetterScooterBros.asi` and `BetterScooterBros.ini` into your VISE `plugins/` folder.

## How It Works (Reverse Engineering)
See [docs/REVERSE_ENGINEERING.md](docs/REVERSE_ENGINEERING.md) for the full technical breakdown of how Scooter Bros' repair and delivery sequence was traced on `1.0.2.1` (including the exact native RVAs, why `TASK_LEAVE_VEHICLE` wasn't the culprit, and how the `SET_ENTITY_COORDS_NO_OFFSET` hooks and NPC scooter blacklist work).

## Building from Source (Windows x64)
Requires CMake 3.20+ and a C++20 compiler (MSVC / Visual Studio Build Tools or MinGW-w64):

```powershell
cmake -B build -A x64
cmake --build build --config Release
```

### Linux (Proton / SteamOS — On Hold)
Linux support is currently on hold while focusing on Windows.
