# Better Scooter Bros (PengVIn Native Linux Edition)

Native Linux ABI v1.6 edition of [Better Scooter Bros](https://github.com/Aijul/better-scooter-bros) for **PengVIn**.

Keeps your character inside their vehicle when calling Scooter Bros to repair a car (**Option 1**), and optionally puts you straight into the driver's seat when calling Scooter Bros to deliver a new vehicle (**Option 2**) — while leaving normal exits and Scooter Bros' own scooter untouched.

## Live Settings & Hotkey

Configure live in **Pause → Settings → PengVIn → Mods → Better Scooter Bros**:

- **Enable Better Scooter Bros** (`true`): Master switch for the mod.
- **Option 1: Stay in vehicle during repair** (`true`): Prevents Scooter Bros from forcing you out onto the sidewalk when repairing your current vehicle.
- **Option 2: Auto-enter delivered vehicle** (`true`): Automatically places you into the driver's seat of a newly delivered Scooter Bros vehicle (never Scooter Bros' own NPC scooter).
- **Option 3: Only when inside vehicle** (`true`): Only keeps or warps you into a vehicle when you were already seated inside one when calling Scooter Bros (stays on foot otherwise).
- **Debug logging** (`false`): Writes extra diagnostic detail to `.pengvin/logs/better-scooter-bros.log`.
- **Hotkey — Toggle Option 2: Auto-enter delivered car** (`Ctrl+F8`, rebindable): Live-toggles Option 2 on/off anytime with a corner toast confirmation.

## Technical Notes

- Hooks all 8 Scooter Bros / vehicle / teleport / control native handlers directly via PengVIn's **ABI v1.6 chained `detours`** API, composing cleanly with other PengVIn mods.
- Warps immediately when `PLAYER::SET_PLAYER_CONTROL` restores control and reinforces the seat for 1.2 s on the script tick thread.
