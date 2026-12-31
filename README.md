# Better Scooter Bros (Sixth Title Quality-of-Life Mod)

A lightweight, customizable quality-of-life mod for the sixth title (`1.0.2.1`) on **Windows** and **Linux** that keeps the player inside their vehicle when calling Scooter Bros to fix a car, and optionally puts them straight into the driver's seat when calling Scooter Bros to deliver a new car — while leaving normal exits and Scooter Bros' own scooter completely intact.

Available in **three editions**:
- **`libbetter_scooter_bros.so`** — Native **Linux x64** edition (ABI `1.6+`, live in-game settings & toggle hotkey).
- **`BetterScooterBros.asi`** — Windows **VISE** plugin edition (requires **VISE** `ABI 1.6+`).
- **`BetterScooterBros.dll`** — Windows standalone DLL edition (**no VISE dependency**, self-contained with MinHook).

## Features
- **Option 1 — `StayInVehicleDuringRepair`** (`true`): Fixing a car with Scooter Bros does not force the player out onto the sidewalk — works on every vehicle type.
- **Option 2 — `AutoEnterVehicleOnCall`** (`true`): Calling Scooter Bros to deliver a new car automatically puts the player into the newly delivered vehicle's driver seat (without touching Scooter Bros' scooter).
  - **Linux (Native `.so`):** Can be toggled live anytime in your in-game **Mods** settings menu, or via the rebindable **`Ctrl+F8`** hotkey (with on-screen toast feedback).
  - **Windows:** Configurable via `BetterScooterBros.ini` or the Installer GUI.
- **`OnlyWhenInsideVehicle`** (`true`): Controls whether Option 1 stay-in-vehicle behavior applies only when the player is already seated in a vehicle.

---

## Download & Installation (Linux x64)

Download the latest release from [GitHub Releases](https://github.com/Aijul/better-scooter-bros/releases).

### Option 1: Native Linux Mod Package (Recommended)
Compatible with Linux x64 runners supporting native ABI `1.6+` `.so` mods.
1. Download the Linux x64 release archive (`.tar.gz`) from [GitHub Releases](https://github.com/Aijul/better-scooter-bros/releases).
2. Extract the `better-scooter-bros/` folder into your runner's `mods/` directory:
   ```sh
   tar -xzf BetterScooterBros-vX.Y.Z-Linux-*.tar.gz -C /path/to/your/mods/
   ```
3. Enable **Better Scooter Bros** in your launcher or mod manager and start the game.
4. Configure options live in-game under **Pause → Settings → Mods → Better Scooter Bros**, or press **`Ctrl+F8`** anytime to toggle **Option 2** (*Auto-enter delivered vehicle*).

### Option 2: Standalone `.so` Library
1. Download `libbetter_scooter_bros.so` directly from [GitHub Releases](https://github.com/Aijul/better-scooter-bros/releases).
2. Drop `libbetter_scooter_bros.so` into your Linux runner's `mods/` folder and enable it in your launcher.

### Option 3: Linux via Wine / Proton
If you are running the Windows build through **Wine**, **Proton**, or **SteamOS**, follow the **Windows x64** instructions below using either the **VISE `.asi`** or **Standalone `.dll`** edition.

### Building Native Linux Edition from Source
Requires Rust (`1.98+`):

```sh
cargo build --release --manifest-path <native-linux-crate>/Cargo.toml
```

Copy the compiled `libbetter_scooter_bros.so` (along with `mod.toml`, `icon.svg`, and `README.md`) into `<your-mods-dir>/better-scooter-bros/`.

---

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

### Building Windows from Source (Windows x64)
Requires CMake 3.20+ and a C++20 compiler (MSVC / Visual Studio Build Tools or MinGW-w64):

```powershell
cmake -B build -A x64
cmake --build build --config Release
```

Produces `BetterScooterBros.asi`, `BetterScooterBros.dll`, and `BetterScooterBrosInstaller.exe`.
