# Better Scooter Bros — Development Roadmap

**Goal:** A lightweight, highly customizable C++20 VISE `.asi` quality-of-life mod for the sixth title (`1.0.2.1`) that keeps Jason inside his vehicle when calling Scooter Bros to repair his car and optionally puts him into the newly delivered vehicle when calling a new car, while keeping Scooter Bros interactions intact.

**Platform Priority:** Windows (x64) primary focus. Linux (Proton / Wine) support is **on hold** until needed.

---

## Phase 1: Project Scaffolding & Windows Build Setup — *Done*
- C++20 CMake project producing `BetterScooterBros.asi` via the **VISE C++20 SDK**.
- Lightweight `.ini` parser (`BetterScooterBros.ini`) and thread-safe file logger (`BetterScooterBros.log`).
- Automated GitHub Actions CI for Windows x64 builds.

## Phase 2: Reverse Engineering & Target Discovery — *Done*
- Used VISE's live native call tracer bridge (`vise_core_get_native_tracer_bridge`) to capture the exact `1.0.2.1` Scooter Bros sequence (documented in [docs/REVERSE_ENGINEERING.md](docs/REVERSE_ENGINEERING.md)).
- Discovered that Scooter Bros teleports Jason onto the sidewalk via `ENTITY::SET_ENTITY_COORDS_NO_OFFSET` (`0x03C136D0`) and `ENTITY::_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED` (`0x03CD7220`) right after vehicle prep (`_SET_PETROL_LEVEL_FRACTION`, `SET_VEHICLE_NEEDS_TO_BE_HOTWIRED`, `SET_VEHICLE_TYRE_FIXED`).

## Phase 3: Core Mod Implementation (Windows) — *Done (`v0.5.0`)*
- **Stay in Vehicle During Repair (`StayInVehicleDuringRepair`):** Blocks both forced-exit teleports on Jason and keeps him seated in his repaired car across every vehicle class.
- **Auto-Enter Delivered Vehicle (`AutoEnterVehicleOnCall`):** Warps Jason straight into the driver's seat of newly delivered Scooter Bros vehicles.
- **NPC Scooter Blacklist & Mission Safety:** Blacklists NPC-assigned vehicles (`TASK_ENTER_VEHICLE` / `TASK_VEHICLE_DRIVE_TO_DESTINATION`) so Scooter Bros' scooter is never stolen, and automatically disables hooks during story missions (`vise::story::is_mission_active`).

## Phase 4: Configuration, Stability & Packaging (Windows) — *Done (`v0.5.0`)*
- Native two-click Win32 GUI `BetterScooterBrosInstaller.exe` with live checkboxes, VISE detection, install/uninstall, and **Build ASI** option.
- GitHub Releases workflow publishing both:
  - **2-Click Installer Package** (`BetterScooterBros-vX.Y.Z-Windows-x64-Installer.zip`)
  - **Standalone ASI-Only Package** (`BetterScooterBros-vX.Y.Z-Windows-x64-ASI-Only.zip` + standalone `BetterScooterBros.asi`)

## Phase 5: Linux Support (Proton / Wine) — *On Hold*
- Manual MinGW-w64 cross-build workflow retained in `.github/workflows/build.yml` for future Linux/Proton testing when prioritized.
