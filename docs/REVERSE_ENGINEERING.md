# Phase 2: Reverse Engineering & Signature Discovery Guide

This guide outlines how to locate the four AOB targets in the sixth title PC binary and plug them into `signatures.ini` without recompiling the `.asi`.

## Targets to Locate

| Section in `signatures.ini` | Purpose | What to Look For |
| :--- | :--- | :--- |
| `[ScooterBrosCall]` | Detects when the player calls Scooter Bros and captures the target vehicle. | Phone/contact service dispatch or script handler triggered when selecting Scooter Bros. |
| `[ForceExitVehicle]` | Intercepts the scripted forced exit when Scooter Bros arrives or begins repair. | Task creation / native handler for `TaskLeaveVehicle` / `CTaskExitVehicle` invoked from script (not direct player exit key). |
| `[ScooterBrosOnFootGate]` | Keeps the interaction prompt and repair sequence active while seated. | Script/native predicate checking `IsPedInAnyVehicle` / on-foot status right before showing the Scooter Bros interaction prompt or starting repair. |
| `[EnterVehicleTask]` | Powers `AutoEnterVehicleOnCall=true`. | Task creation / native handler for `TaskEnterVehicle` targeting the driver seat. |

## Recommended Workflow
1. **Enable Debug Logging:** Set `DebugLog=true` in `BetterScooterBros.ini` so `BetterScooterBros.log` records signature resolution and state transitions.
2. **Isolate Forced Exit vs. Manual Exit:**
   - Trigger a Scooter Bros repair while seated in a vehicle with a debugger/tracer attached (x64dbg, Cheat Engine, IDA, or Ghidra).
   - Compare the call stack of the scripted exit during Scooter Bros arrival against pressing the normal exit-vehicle key.
   - Prefer hooking the script-side wrapper or task-dispatch entry point so `AllowManualExit=true` stays clean.
3. **Create Patch-Resilient AOBs:**
   - Wildcard (`?`) relative call/jump displacements and volatile stack offsets.
   - Verify the pattern matches uniquely (1 hit) across executable sections.
4. **Test Without Recompiling:**
   - Paste each pattern (and optional byte `Offset`) into `signatures.ini` next to `BetterScooterBros.asi`.
   - Launch the sixth title and check `BetterScooterBros.log` to confirm all hooks install cleanly.
