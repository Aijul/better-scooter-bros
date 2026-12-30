# Better Scooter Bros — Development Roadmap

**Goal:** A lightweight C++ ASI/DLL quality-of-life mod for GTA 6 that keeps Jason inside his vehicle when calling and interacting with the Scooter Bros (e.g., for vehicle repairs/service), while keeping the full Scooter Bros interaction and service flow intact.

**Platform Priority:** Windows (x64) first, followed by Linux (Proton / Wine compatibility).

---

## Phase 1: Project Scaffolding & Windows Build Setup
- Initialize a C++20/23 CMake project producing a Windows x64 `.asi` (DLL) binary.
- Integrate core libraries:
  - **Hooking:** SafetyHook or MinHook for x64 function detours.
  - **Pattern Scanning:** Signature/AOB scanner so hooks survive GTA 6 title updates.
  - **Config & Logging:** Lightweight `.ini` parser (`BetterScooterBros.ini`) and file logger (`BetterScooterBros.log`).
- Set up clean DLL entry point (`DllMain`) with background initialization thread to avoid loader lock issues.

## Phase 2: Reverse Engineering & State Discovery
- Locate the Scooter Bros service call and arrival state machine in memory/scripts.
- Identify the exact call path that forces Jason to exit his vehicle (e.g., forced exit task or script native triggered on call or arrival).
- Map any script conditions that block or stall the Scooter Bros interaction if the player is still seated in the vehicle (e.g., `IsPedInVehicle` checks, interaction prompt triggers, repair animations, and camera/control locks).

## Phase 3: Core Mod Implementation (Windows)
- **Suppress Forced Exit:** Intercept and block the scripted vehicle-exit call only when Jason is already seated in a vehicle and a Scooter Bros request is active.
- **Preserve Interaction Flow:** Spoof or bypass any "must be on foot" gate strictly for the Scooter Bros interaction prompt and repair/service completion so scripts never soft-lock.
- **Edge-Case Handling:**
  - Allow the player to manually exit the vehicle at any time.
  - Cleanly reset state if the player drives away, switches vehicles, cancels the call, or the vehicle is destroyed.
  - Test across vehicle classes (cars, trucks, motorcycles) and free-roam vs. mission contexts.

## Phase 4: Configuration, Stability & Packaging (Windows)
- Add user-configurable options in `BetterScooterBros.ini`:
  - Toggle mod on/off, debug logging, and optional behavior tweaks (e.g., allow rolling down window / camera lock preference).
- Add graceful signature-miss handling (log a clear warning and disable affected hooks instead of crashing after a game patch).
- Package release zip with `.asi`, default `.ini`, and installation instructions for standard ASI loaders (`dinput8.dll` / `version.dll`).

## Phase 5: Linux Support (Proton / Wine)
- **Runtime Compatibility Audit:**
  - Avoid fragile Windows-only internals (e.g., unstable VEH/SEH hacks, undocumented NTDLL calls).
  - Normalize file paths and INI/log loading for Wine/Proton prefixes.
- **Build & CI:** Add automated builds (MSVC / clang-cl / MinGW-w64) and verify ABI/runtime behavior under Proton.
- **Linux Testing & Docs:**
  - Validate ASI loader DLL override (`WINEDLLOVERRIDES="dinput8=n,b" %command%`) on Linux / SteamOS.
  - Verify hook stability, input handling, and repair interactions match Windows behavior.
  - Document Linux/Proton install steps and troubleshooting.
