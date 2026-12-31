# Better Scooter Bros (Sixth Title Quality-of-Life Mod)

A lightweight, customizable quality-of-life mod for the sixth title (`1.0.2.1`) on **Linux** and **Windows** that keeps the player inside their vehicle when calling Scooter Bros to fix a car, and optionally puts them straight into the driver's seat when calling Scooter Bros to deliver a new car — while leaving normal exits and Scooter Bros' own scooter completely intact.

Available in **four editions**:
- **`libbetter_scooter_bros.so`** — **Linux (PengVIn Native)** edition (`ABI 1.6+`, live in-game settings menu & `Ctrl+F8` Option 2 toggle hotkey).
- **`libbetter_scooter_bros_universal.so`** — **Linux (Universal Standalone)** edition (**zero launcher/ABI dependency** — works on any native Linux x64 runner via `LD_PRELOAD` or any `.so` loader, with live-reloading `BetterScooterBros.ini` and env overrides).
- **`BetterScooterBros.asi`** — **Windows (VISE)** plugin edition (requires **VISE** `ABI 1.6+`).
- **`BetterScooterBros.dll`** — **Windows (Standalone)** DLL edition (**no VISE dependency**, self-contained with MinHook; also works under Wine / Proton / SteamOS).

## Features
- **Option 1 — `StayInVehicleDuringRepair`** (`true`): Fixing a car with Scooter Bros does not force the player out onto the sidewalk — works on every vehicle type.
- **Option 2 — `AutoEnterVehicleOnCall`** (`true`): Calling Scooter Bros to deliver a new car automatically puts the player into the newly delivered vehicle's driver seat (without touching Scooter Bros' scooter).
  - **Linux (PengVIn):** Toggle live anytime in **Pause → Settings → PengVIn → Mods → Better Scooter Bros**, or press **`Ctrl+F8`** (rebindable, with corner toast feedback).
  - **Linux (Universal):** Edit `AutoEnterVehicleOnCall=false` in `BetterScooterBros.ini` (hot-reloads automatically without restarting) or launch with `BSB_AUTO_ENTER=0`.
  - **Windows:** Configurable via `BetterScooterBros.ini` or the Installer GUI.
- **`OnlyWhenInsideVehicle`** (`true`): Controls whether Option 1 stay-in-vehicle behavior applies only when the player is already seated in a vehicle.

---

## Download & Installation (Linux — Universal x64)

Works on **any native Linux x86-64 runner** that maps the `1.0.2.1` title image into process memory — **no PengVIn, no VISE, no ABI dependency**.

1. Download `BetterScooterBros-vX.Y.Z-Linux-Universal-x64.tar.gz` (or standalone `libbetter_scooter_bros_universal.so`) from [GitHub Releases](https://github.com/Aijul/better-scooter-bros/releases) and extract it anywhere (e.g. `~/mods/better-scooter-bros/`).
2. Preload the `.so` when launching your Linux runner (or load it via any generic `.so` loader):
   ```sh
   LD_PRELOAD=/path/to/libbetter_scooter_bros_universal.so <your-linux-runner-command>
   ```
3. Configure via `BetterScooterBros.ini` placed next to the `.so` (or `~/.config/better-scooter-bros/BetterScooterBros.ini`, or `BETTER_SCOOTER_BROS_INI=/path/to/file.ini`). Edits reload automatically on the next Scooter Bros call.
   - Optional environment overrides: `BSB_ENABLED=0|1`, `BSB_STAY_IN_VEHICLE=0|1`, `BSB_AUTO_ENTER=0|1`, `BSB_ONLY_WHEN_INSIDE=0|1`, `BSB_DEBUG=0|1`.
   - Safe for wrapper scripts: does not write logs or config files until the `1.0.2.1` title image is actually detected in `/proc/self/maps`.

> **Running the Windows build on Linux via Wine / Proton / SteamOS?** Use the **Windows x64** (`BetterScooterBros.dll` or `BetterScooterBros.asi`) instructions below instead.

### Building Linux Universal from Source
Requires Rust (`1.98+`):

```sh
cargo build --release --manifest-path linux-universal/Cargo.toml
```

Produces `linux-universal/target/release/libbetter_scooter_bros_universal.so`.

---

## Download & Installation (Linux — PengVIn)

Requires **PengVIn** with native mod `ABI 1.6+`. Adds native **Pause → Settings → PengVIn → Mods** live toggles and a rebindable **`Ctrl+F8`** Option 2 hotkey.

### Option A: Prebuilt PengVIn Package (Recommended)
1. Download `BetterScooterBros-vX.Y.Z-Linux-PengVIn-x64.tar.gz` from [GitHub Releases](https://github.com/Aijul/better-scooter-bros/releases).
2. Extract the `better-scooter-bros/` folder into your PengVIn mods directory (default: `~/.local/share/PengVIn/mods/`):
   ```sh
   tar -xzf BetterScooterBros-vX.Y.Z-Linux-PengVIn-x64.tar.gz -C ~/.local/share/PengVIn/mods/
   ```
3. Open **PengVIn Launcher → Mods** and enable **Better Scooter Bros**.
4. Configure live settings or rebind the **Option 2** toggle hotkey (`Ctrl+F8`) in **Pause → Settings → PengVIn → Mods → Better Scooter Bros**.

### Option B: Build via PengVIn Launcher Sources
1. Open **PengVIn Launcher → Mods → Sources** and add:
   ```text
   https://github.com/Aijul/better-scooter-bros/tree/main/pengvin
   ```
2. Install and enable **Better Scooter Bros** directly from the Mod Browser (requires Rustup).

### Building PengVIn Edition from Source
Requires Rust (`1.98+`):

```sh
cargo build --release --manifest-path pengvin/Cargo.toml
```

Copy `pengvin/target/release/libbetter_scooter_bros.so`, `pengvin/mod.toml`, `pengvin/icon.svg`, and `pengvin/README.md` into `<your-pengvin-mods-dir>/better-scooter-bros/`.

---

## Download & Installation (Windows x64 / Wine / Proton)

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
