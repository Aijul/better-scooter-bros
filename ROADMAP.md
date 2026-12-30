# Better Scooter Bros — Development Roadmap

**Goal:** A lightweight, highly customizable C++ ASI/DLL quality-of-life mod for the sixth title that lets players control vehicle behavior when calling and interacting with the Scooter Bros — including staying inside the vehicle during repairs and optionally auto-entering the vehicle on call — while keeping the full Scooter Bros interaction intact.

**Platform Priority:** Windows (x64) primary focus. Linux (Proton / Wine) support is **on hold** until Windows release is stable.

---

## Phase 1: Project Scaffolding & Windows Build Setup
- Initialize a C++20/23 CMake project producing a Windows x64 `.asi` (DLL) binary.
- Integrate core libraries:
  - **Hooking:** SafetyHook or MinHook for x64 function detours.
  - **Pattern Scanning:** Signature/AOB scanner so hooks survive sixth title updates.
  - **Config & Logging:** Lightweight `.ini` parser (`BetterScooterBros.ini`) and file logger (`BetterScooterBros.log`).
- Set up clean DLL entry point (`DllMain`) with background initialization thread to avoid loader lock issues.

## Phase 2: Reverse Engineering & State Discovery
- Locate the Scooter Bros service call and arrival state machine in memory/scripts.
- Identify the exact call path that forces Jason to exit his vehicle (e.g., forced exit task or script native triggered on call or arrival).
- Map any script conditions that block or stall the Scooter Bros interaction if the player is still seated in the vehicle (e.g., `IsPedInVehicle` checks, interaction prompt triggers, repair animations, and camera/control locks).

## Phase 3: Core Mod Implementation (Windows)
- **Auto-Enter Vehicle on Call (Optional):** Optionally trigger entering the nearby/target vehicle automatically whenever the player calls Scooter Bros.
- **Stay in Vehicle During Repair (Optional):** Intercept and block the scripted vehicle-exit call when fixing/servicing a car from inside, with a toggle for whether this applies only when already seated in the vehicle.
- **Preserve Interaction Flow:** Spoof or bypass any "must be on foot" gate strictly for the Scooter Bros interaction prompt and repair/service completion so scripts never soft-lock.
- **Edge-Case Handling:**
  - Allow the player to manually exit the vehicle at any time.
  - Cleanly reset state if the player drives away, switches vehicles, cancels the call, or the vehicle is destroyed.
  - Expand with additional toggles discovered during testing.

## Phase 4: Configuration, Stability & Packaging (Windows)
- Add user-configurable options in `BetterScooterBros.ini`:
  - Toggle mod on/off, debug logging, and optional behavior tweaks (e.g., allow rolling down window / camera lock preference).
- Add graceful signature-miss handling (log a clear warning and disable affected hooks instead of crashing after a game patch).
- Package two Windows download options on GitHub Releases:
  - **2-Click Installer Package** (`BetterScooterBrosInstaller.exe` + `.asi` + `.ini` + `signatures.ini`).
  - **Standalone ASI/DLL-Only Package** (`BetterScooterBros.asi` + `.ini` + `signatures.ini`, plus direct `.asi` download) for manual installs.

## Phase 5: Linux Support (Proton / Wine) — *On Hold*
- **Runtime Compatibility Audit:**
  - Avoid fragile Windows-only internals (e.g., unstable VEH/SEH hacks, undocumented NTDLL calls).
  - Normalize file paths and INI/log loading for Wine/Proton prefixes.
- **Build & CI:** Add automated builds (MSVC / clang-cl / MinGW-w64) and verify ABI/runtime behavior under Proton.
- **Linux Testing & Docs:**
  - Validate ASI loader DLL override (`WINEDLLOVERRIDES="dinput8=n,b" %command%`) on Linux / SteamOS.
  - Verify hook stability, input handling, and repair interactions match Windows behavior.
  - Document Linux/Proton install steps and troubleshooting.
