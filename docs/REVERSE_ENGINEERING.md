# Reverse Engineering Scooter Bros (Sixth Title `1.0.2.1`)

This document explains how we reverse-engineered the Scooter Bros repair and vehicle-delivery flow in the sixth title (`1.0.2.1`) to build **Better Scooter Bros** using the **VISE (VI Script Extender)** C++20 SDK.

---

## 1. Initial Hypotheses & Dead Ends

Before tracing the live game scripts, we tested two classic RAGE modding assumptions — both turned out to be false for Scooter Bros:

1. **Dedicated Script Thread Hash (`SCRIPT_THREAD_ITERATOR`):**
   - Logging every runtime script thread hash during repeated Scooter Bros calls showed that Scooter Bros does **not** spawn one dedicated script thread hash every time; its logic runs inside existing world/service script threads.
2. **Classic RAGE Vehicle-Exit Natives (`TASK::TASK_LEAVE_VEHICLE` & friends):**
   - We hooked all 6 standard vehicle-exit natives directly via VISE's `register_hook` (using RVAs from `natives.1.0.2.1.json`):
     - `TASK::TASK_LEAVE_VEHICLE` (`0x044C74A0`)
     - `TASK::TASK_LEAVE_ANY_VEHICLE` (`0x044C7440`)
     - `TASK::TASK_EVERYONE_LEAVE_VEHICLE` (`0x044C4DD0`)
     - `PED::_WARP_PED_OUT_OF_VEHICLE` (`0x04BFAA50`)
     - `TASK::_TASK_CLIMB_OUT_OF_VEHICLE` (`0x04BF9D30`)
     - `TASK::CLEAR_PED_TASKS_IMMEDIATELY` (`0x044BD5C0`)
   - Every hook registered with `VISE_OK` (`status=0`) and verified firing on normal calls, yet **none of them fired when Scooter Bros pulled Jason out of his car**.

---

## 2. Live Native Tracing (`vise_core_get_native_tracer_bridge`)

Instead of guessing further, we resolved VISE Core's built-in native tracer bridge (`vise_core_get_native_tracer_bridge` exported by `vise_core.dll`) inside a local hot-reloading build (`enable_plugin_watch = true` in `vise.ini`).

- The tracer stayed **off** during normal play (zero FPS overhead).
- Pressing an on-demand hotkey (`F7`) right before calling Scooter Bros recorded 15 seconds of game-script native calls (`trace_game=1`, `trace_mods=0`, `deduplicate_ms=100`) and dumped 4,096 live calls to `scooter_trace.log`.

---

## 3. Exact Scooter Bros Call Sequence Discovered

Analyzing the timestamped native trace around Jason's ped handle revealed the exact mechanism Scooter Bros uses for **both** repairing an existing vehicle and delivering a new one:

### Step A — Preparing the Repaired / Delivered Vehicle
Scooter Bros executes a tight burst of natives on the player's target vehicle handle `veh`:

| Order | Native | Hash | `1.0.2.1` RVA | Role |
| :--- | :--- | :--- | :--- | :--- |
| 1 | `VEHICLE::SET_VEHICLE_DOORS_SHUT` | `0xA4EE0DA55B00329B` | `0x04A93040` | Shuts vehicle doors (`closeInstantly = 1`) |
| 2 | `ENTITY::_SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET` | `0xA3DF0FC3F6E71CA9` | `0x03C135B0` | Positions the repaired/delivered car |
| 3 | `VEHICLE::_SET_PETROL_LEVEL_FRACTION` | `0x27AF2B2CB362AC7B` | `0x04A90D90` | Refills / sets fuel level |
| 4 | `VEHICLE::SET_VEHICLE_NEEDS_TO_BE_HOTWIRED` | `0xE645C63385285F13` | `0x02B79190` | Clears hotwire flag (`0`) |
| 5 | `VEHICLE::SET_VEHICLE_TYRE_FIXED` | `0xE96DF8FD94B93678` | `0x04A94CE0` | Fixes tyres |

### Step B — Forcing Jason Out of the Vehicle (The Smoking Gun)
Scooter Bros **never** asks Jason to play a leave-vehicle task. Instead, during a brief camera/switch fade, it **teleports Jason's ped directly onto the sidewalk twice**:

1. **~30 ms after vehicle prep:**
   - `ENTITY::SET_ENTITY_COORDS_NO_OFFSET` (`0x53E25C7ADC65CCAE`, RVA `0x03C136D0`) called on Jason's 16-byte ped handle.
2. **~637 ms later:**
   - `ENTITY::_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED` (`0x8A3BB2FCB3507760`, RVA `0x03CD7220`) called on Jason's ped handle a second time.
3. **~246 ms later:**
   - `PLAYER::SET_PLAYER_CONTROL` (`0xD9EE36D7A7D55161`, RVA `0x04507D60`) restores player control as the transition ends.

### Step C — Avoiding Scooter Bros' Own Scooter
The trace also exposed a subtle trap: right after prepping Jason's car, the script spawns/configures the mechanic NPC and his scooter (`VEHICLE::SET_VEHICLE_ENGINE_ON`, `TASK::TASK_VEHICLE_DRIVE_TO_DESTINATION`, `TASK::TASK_ENTER_VEHICLE`). Because the scooter's seat is briefly empty when spawned, an early prototype mistakenly treated the scooter as a "newly delivered vehicle" and warped Jason straight onto Scooter Bros' scooter!

---

## 4. Final Hook Architecture (`src/vise_plugin.cpp`)

Using the verified `1.0.2.1` native call context layout (`GameNativeCallCtx { uint64_t* args; uint64_t* result; int32_t arg_count; int32_t reserved; }`), **Better Scooter Bros** installs 8 lightweight hooks via VISE's `register_hook`:

1. **Player-Vehicle Fingerprint Hooks (read-only):**
   - `VEHICLE::_SET_PETROL_LEVEL_FRACTION` (`0x04A90D90`)
   - `VEHICLE::SET_VEHICLE_NEEDS_TO_BE_HOTWIRED` (`0x02B79190`, `flag == 0`)
   - `VEHICLE::SET_VEHICLE_TYRE_FIXED` (`0x04A94CE0`)
   - Captures the exact vehicle handle being repaired or delivered (ignoring `SET_VEHICLE_DOORS_SHUT`), snapshots Jason's current vehicle, and arms a 4-second Scooter Bros transition window.
2. **NPC Scooter Blacklist Hooks (read-only):**
   - `TASK::TASK_ENTER_VEHICLE` (`0x04BFA020`)
   - `TASK::TASK_VEHICLE_DRIVE_TO_DESTINATION` (`0x044C9250`)
   - Any vehicle assigned to a non-player ped is blacklisted, and `VEHICLE::GET_PED_IN_VEHICLE_SEAT(veh, -1)` double-checks that no NPC sits in the driver's seat.
3. **Forced-Exit Teleport Blockers:**
   - `ENTITY::SET_ENTITY_COORDS_NO_OFFSET` (`0x03C136D0`)
   - `ENTITY::_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED` (`0x03CD7220`)
   - When called on Jason's ped handle during the armed Scooter Bros window (and outside story missions via `vise::story::is_mission_active`), the detour returns immediately without calling the original handler.
4. **Seat Confirmation on Control Restore:**
   - `PLAYER::SET_PLAYER_CONTROL` (`0x04507D60`) triggers a short 1.2s confirmation pass on `OnScriptTick`:
     - **Fixing your current car (`StayInVehicleDuringRepair=true`):** Always prioritizes Jason's current vehicle first so he stays seated in his own car on every vehicle type.
     - **Calling a new car (`AutoEnterVehicleOnCall=true`):** Warps Jason straight into the newly delivered vehicle's driver seat (`player.warp_into_vehicle(targetVeh, -1)`).
   - Scooter Bros' interaction registration (`PLAYER::_REGISTER_INTERACTION_GROUP`) is never blocked, so all Scooter Bros interactions remain available.

---

## 5. Compatibility & Performance Notes

- **VISE ABI `1.6+` Compatibility:** Instead of strictly requiring the bleeding-edge header minor version (`1.11`), `VISE_PLUGIN_ENTRY` verifies `abi_major == 1` and checks that `host->size` covers `unregister_hook`, allowing the same binary to load cleanly across VISE `0.9.0` (ABI `1.10`) and newer builds.
- **Zero-Overhead Detours:** All detours only read/write lock-free `std::atomic` state — no native calls, locks, heap allocations, or file I/O occur inside game hooks. Mission-active polling is throttled to 2 Hz.
