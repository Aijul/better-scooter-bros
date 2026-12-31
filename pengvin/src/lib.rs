//! Native Linux PengVIn ABI v1.6 edition of Better Scooter Bros (`v0.8.1`).
//!
//! Keeps the player inside their vehicle when calling Scooter Bros to repair a car (Option 1), and
//! optionally places them straight into the driver's seat when calling Scooter Bros to deliver a
//! new vehicle (Option 2), while leaving normal exits and Scooter Bros' own NPC scooter untouched.
//!
//! Hooks all 8 native handlers directly through PengVIn's ABI v1.6 chained `DetoursApi` (matching
//! `BetterScooterBros.asi` / `BetterScooterBros.dll` 1:1 while composing cleanly with other mods).

use std::ffi::c_void;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Mutex, OnceLock};
use std::time::Instant;

use pengvin_mod::actions::{ActionId, KeyChord};
use pengvin_mod::config::ConfigId;
use pengvin_mod::detours::{DetourDesc, HOOK_OK};
use pengvin_mod::gate::is_title_code;
use pengvin_mod::hooks::Natives;
use pengvin_mod::input::{MOD_CTRL, VK_F8};
use pengvin_mod::{Host, LogLevel, NativeMod, declare_mod, native_hook};

// --- GTA VI 1.0.2.1 PE image fingerprint ---
const EXPECTED_IMAGE_SIZE: u32 = 0x0b06_d000; // 184995840
const EXPECTED_TIMESTAMP: u32 = 0x6af7_83d4;

// --- Verified 1.0.2.1 hooked native handler RVAs & prologues ---
const RVA_SET_PETROL_LEVEL_FRACTION: usize = 0x04A9_0D90; // VEHICLE::_SET_PETROL_LEVEL_FRACTION
const RVA_SET_VEHICLE_HOTWIRED: usize = 0x02B7_9190; // VEHICLE::SET_VEHICLE_NEEDS_TO_BE_HOTWIRED
const RVA_SET_VEHICLE_TYRE_FIXED: usize = 0x04A9_4CE0; // VEHICLE::SET_VEHICLE_TYRE_FIXED
const RVA_SET_ENTITY_COORDS_NO_OFFSET: usize = 0x03C1_36D0; // ENTITY::SET_ENTITY_COORDS_NO_OFFSET
const RVA_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED: usize = 0x03CD_7220; // ENTITY::_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED
const RVA_SET_PLAYER_CONTROL: usize = 0x0450_7D60; // PLAYER::SET_PLAYER_CONTROL
const RVA_TASK_ENTER_VEHICLE: usize = 0x04BF_A020; // TASK::TASK_ENTER_VEHICLE
const RVA_TASK_VEH_DRIVE_TO_DEST: usize = 0x044C_9250; // TASK::TASK_VEHICLE_DRIVE_TO_DESTINATION

const PROLOGUE_SUB_RSP_38: &[u8] = &[0x56, 0x57, 0x48, 0x83, 0xEC, 0x38];
const PROLOGUE_SUB_RSP_58: &[u8] = &[0x56, 0x57, 0x48, 0x83, 0xEC, 0x58];
const PROLOGUE_SUB_RSP_28: &[u8] = &[0x56, 0x57, 0x48, 0x83, 0xEC, 0x28];
const PROLOGUE_SUB_RSP_88: &[u8] = &[0x56, 0x57, 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00];

// --- Verified 1.0.2.1 invoked native handler RVAs (for direct script-thread calls inside detours) ---
const RVA_PLAYER_PED_ID: usize = 0x0450_4480;
const RVA_GET_VEHICLE_PED_IS_USING: usize = 0x04BF_5050;
const RVA_DOES_ENTITY_EXIST: usize = 0x03C0_7510;
const RVA_GET_PED_IN_VEHICLE_SEAT: usize = 0x04A8_5110;
const RVA_CLEAR_PED_TASKS: usize = 0x044B_D630;
const RVA_TASK_WARP_PED_INTO_VEHICLE: usize = 0x04BF_A240;

// --- Verified 1.0.2.1 invoked native hashes (for `host.natives()` inside `tick()`) ---
const H_PLAYER_PED_ID: u64 = 0x6471_F11F_F69D_8A77;
const H_GET_VEHICLE_PED_IS_USING: u64 = 0xE5D1_5782_9F6B_52FE;
const H_DOES_ENTITY_EXIST: u64 = 0xD1F0_E988_2BD4_2914;
const H_GET_PED_IN_VEHICLE_SEAT: u64 = 0x8F49_AC99_44BF_22DD;
const H_CLEAR_PED_TASKS: u64 = 0xE950_0D32_1E10_C3ED;
const H_TASK_WARP_PED_INTO_VEHICLE: u64 = 0xEE3A_097B_6582_F6EB;

const SCOOTER_WINDOW_MS: u64 = 4_000;
const BASELINE_BUCKET_MS: u64 = 1_500;
const SEAT_CONFIRM_DURATION_S: f64 = 1.2;
const DRIVER_SEAT: u64 = (-1i64) as u64;
const MAX_CANDIDATES: usize = 4;
const BLACKLIST_SIZE: usize = 8;
const PREEXISTING_SIZE: usize = 16;
const HOOK_COUNT: usize = 8;

#[repr(C)]
struct GameNativeCallCtx {
    args: *mut u64,
    result: *mut u64,
    arg_count: i32,
    reserved: i32,
}

#[repr(C, align(16))]
struct AlignedCells<const N: usize>([u64; N]);

type GameNativeHandlerFn = unsafe extern "win64" fn(*mut GameNativeCallCtx);

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
struct Handle {
    lo: u64,
    hi: u64,
}

impl Handle {
    const ZERO: Self = Self { lo: 0, hi: 0 };

    const fn from_cells(cells: [u64; 2]) -> Self {
        Self {
            lo: cells[0],
            hi: cells[1],
        }
    }

    const fn valid(self) -> bool {
        self.lo != 0 || self.hi != 0
    }
}

struct AtomicHandle {
    lo: AtomicU64,
    hi: AtomicU64,
}

impl AtomicHandle {
    const fn new() -> Self {
        Self {
            lo: AtomicU64::new(0),
            hi: AtomicU64::new(0),
        }
    }

    fn load(&self) -> Handle {
        Handle {
            lo: self.lo.load(Ordering::Acquire),
            hi: self.hi.load(Ordering::Acquire),
        }
    }

    fn store(&self, h: Handle) {
        self.lo.store(h.lo, Ordering::Release);
        self.hi.store(h.hi, Ordering::Release);
    }
}

struct TickState {
    logged_first_tick: bool,
    seat_confirm_elapsed: f64,
    logged_warp_this_session: bool,
}

impl TickState {
    const fn new() -> Self {
        Self {
            logged_first_tick: false,
            seat_confirm_elapsed: 0.0,
            logged_warp_this_session: false,
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
struct PrepOutcome {
    opened_new_window: bool,
    is_repair: bool,
    became_repair: bool,
}

struct ScooterTracker {
    active: AtomicBool,
    enabled: AtomicBool,
    stay_in_vehicle: AtomicBool,
    only_when_inside: AtomicBool,
    auto_enter: AtomicBool,
    debug_log: AtomicBool,

    player_ped: AtomicHandle,
    player_veh: AtomicHandle,
    last_player_veh: AtomicHandle,

    veh_before_scooter: AtomicHandle,
    last_veh_before_scooter: AtomicHandle,
    was_in_vehicle_at_scooter: AtomicBool,
    scooter_window_until_ms: AtomicU64,
    window_is_repair: AtomicBool,

    cand: [AtomicHandle; MAX_CANDIDATES],
    cand_is_repair: [AtomicBool; MAX_CANDIDATES],
    cand_count: AtomicU32,

    npc_veh: [AtomicHandle; BLACKLIST_SIZE],
    npc_veh_write_idx: AtomicU32,

    known_preexisting_veh: [AtomicHandle; PREEXISTING_SIZE],
    known_preexisting_write_idx: AtomicU32,

    seq_handle_tag: AtomicU32,
    seq_bucket_start_ms: AtomicU64,
    seq_current_max: AtomicU32,
    seq_staged_max: AtomicU32,
    seq_lagged_baseline: AtomicU32,
    window_baseline_seq: AtomicU32,

    pending_seat_confirm: AtomicBool,
    blocked_teleport_count: AtomicU32,
}

impl ScooterTracker {
    const fn new() -> Self {
        Self {
            active: AtomicBool::new(false),
            enabled: AtomicBool::new(true),
            stay_in_vehicle: AtomicBool::new(true),
            only_when_inside: AtomicBool::new(true),
            auto_enter: AtomicBool::new(true),
            debug_log: AtomicBool::new(false),

            player_ped: AtomicHandle::new(),
            player_veh: AtomicHandle::new(),
            last_player_veh: AtomicHandle::new(),

            veh_before_scooter: AtomicHandle::new(),
            last_veh_before_scooter: AtomicHandle::new(),
            was_in_vehicle_at_scooter: AtomicBool::new(false),
            scooter_window_until_ms: AtomicU64::new(0),
            window_is_repair: AtomicBool::new(false),

            cand: [const { AtomicHandle::new() }; MAX_CANDIDATES],
            cand_is_repair: [const { AtomicBool::new(false) }; MAX_CANDIDATES],
            cand_count: AtomicU32::new(0),

            npc_veh: [const { AtomicHandle::new() }; BLACKLIST_SIZE],
            npc_veh_write_idx: AtomicU32::new(0),

            known_preexisting_veh: [const { AtomicHandle::new() }; PREEXISTING_SIZE],
            known_preexisting_write_idx: AtomicU32::new(0),

            seq_handle_tag: AtomicU32::new(0),
            seq_bucket_start_ms: AtomicU64::new(0),
            seq_current_max: AtomicU32::new(0),
            seq_staged_max: AtomicU32::new(0),
            seq_lagged_baseline: AtomicU32::new(0),
            window_baseline_seq: AtomicU32::new(0),

            pending_seat_confirm: AtomicBool::new(false),
            blocked_teleport_count: AtomicU32::new(0),
        }
    }

    #[inline]
    const fn handle_tag(h: Handle) -> u32 {
        (h.hi >> 48) as u32
    }

    #[inline]
    const fn handle_seq(h: Handle) -> u32 {
        (h.hi & 0xFFFF_FFFF) as u32
    }

    #[inline]
    const fn seq_gt(a: u32, b: u32) -> bool {
        b == 0 || (a.wrapping_sub(b) as i32) > 0
    }

    #[inline]
    const fn seq_le(a: u32, b: u32) -> bool {
        b != 0 && (a.wrapping_sub(b) as i32) <= 0
    }

    fn matches_player_ped(&self, handle: Handle) -> bool {
        let ped = self.player_ped.load();
        ped.valid() && ped == handle
    }

    fn observe_player_ped(&self, ped: Handle, now_ms: u64) {
        if !ped.valid() {
            return;
        }
        self.player_ped.store(ped);
        let tag = Self::handle_tag(ped);
        if tag != 0 {
            let _ = self
                .seq_handle_tag
                .compare_exchange(0, tag, Ordering::AcqRel, Ordering::Acquire);
        }
        self.observe_world_handle(ped, now_ms);
    }

    fn observe_player_vehicle(&self, veh: Handle, now_ms: u64) {
        self.player_veh.store(veh);
        if veh.valid() {
            self.last_player_veh.store(veh);
            if now_ms > self.scooter_window_until_ms.load(Ordering::Acquire) {
                self.record_preexisting_vehicle(veh);
            }
            self.observe_world_handle(veh, now_ms);
        }
    }

    fn observe_world_handle(&self, h: Handle, now_ms: u64) {
        if !h.valid() {
            return;
        }
        let tag = self.seq_handle_tag.load(Ordering::Acquire);
        if tag == 0 || Self::handle_tag(h) != tag {
            return;
        }
        let seq = Self::handle_seq(h);
        if seq == 0 {
            return;
        }
        // Keep the lagged baseline frozen while a Scooter Bros window is active so freshly
        // spawned delivery vehicles are never folded into the pre-window baseline.
        if now_ms <= self.scooter_window_until_ms.load(Ordering::Acquire) {
            return;
        }

        let mut cur = self.seq_current_max.load(Ordering::Acquire);
        while Self::seq_gt(seq, cur) {
            match self.seq_current_max.compare_exchange_weak(
                cur,
                seq,
                Ordering::AcqRel,
                Ordering::Acquire,
            ) {
                Ok(_) => break,
                Err(actual) => cur = actual,
            }
        }

        let start = self.seq_bucket_start_ms.load(Ordering::Acquire);
        if start == 0 {
            let _ = self.seq_bucket_start_ms.compare_exchange(
                0,
                now_ms,
                Ordering::AcqRel,
                Ordering::Acquire,
            );
            return;
        }

        if now_ms.saturating_sub(start) >= BASELINE_BUCKET_MS
            && self
                .seq_bucket_start_ms
                .compare_exchange(start, now_ms, Ordering::AcqRel, Ordering::Acquire)
                .is_ok()
        {
            let staged = self.seq_staged_max.load(Ordering::Acquire);
            if staged != 0 {
                self.seq_lagged_baseline.store(staged, Ordering::Release);
            }
            let latest = self.seq_current_max.load(Ordering::Acquire);
            if latest != 0 {
                self.seq_staged_max.store(latest, Ordering::Release);
            }
        }
    }

    fn record_preexisting_vehicle(&self, veh: Handle) {
        if !veh.valid() || self.is_preexisting_vehicle(veh) {
            return;
        }
        let slot = (self
            .known_preexisting_write_idx
            .fetch_add(1, Ordering::AcqRel) as usize)
            % PREEXISTING_SIZE;
        self.known_preexisting_veh[slot].store(veh);
    }

    fn is_preexisting_vehicle(&self, veh: Handle) -> bool {
        veh.valid()
            && self
                .known_preexisting_veh
                .iter()
                .any(|slot| slot.load() == veh)
    }

    fn blacklist_npc_vehicle(&self, veh: Handle) {
        if !veh.valid() {
            return;
        }
        let slot = (self.npc_veh_write_idx.fetch_add(1, Ordering::AcqRel) as usize) % BLACKLIST_SIZE;
        self.npc_veh[slot].store(veh);

        let count = (self.cand_count.load(Ordering::Acquire) as usize).min(MAX_CANDIDATES);
        let mut any_repair = false;
        let mut matched_cand = false;
        for i in 0..count {
            if self.cand[i].load() == veh {
                self.cand_is_repair[i].store(false, Ordering::Release);
                matched_cand = true;
            }
            if self.cand_is_repair[i].load(Ordering::Acquire) {
                any_repair = true;
            }
        }
        if matched_cand {
            self.window_is_repair.store(any_repair, Ordering::Release);
        }
    }

    fn is_vehicle_blacklisted_as_npc(&self, veh: Handle) -> bool {
        self.npc_veh.iter().any(|slot| slot.load() == veh)
    }

    fn is_existing_repair_candidate(&self, veh: Handle) -> bool {
        if !veh.valid() {
            return false;
        }
        let prev_veh = self.veh_before_scooter.load();
        if prev_veh.valid() && veh == prev_veh {
            return true;
        }
        let last_veh = self.last_veh_before_scooter.load();
        if last_veh.valid() && veh == last_veh {
            return true;
        }
        if self.is_preexisting_vehicle(veh) {
            return true;
        }
        let tag = self.seq_handle_tag.load(Ordering::Acquire);
        let baseline = self.window_baseline_seq.load(Ordering::Acquire);
        if tag != 0 && baseline != 0 && Self::handle_tag(veh) == tag {
            return Self::seq_le(Self::handle_seq(veh), baseline);
        }
        false
    }

    /// Records a Scooter Bros vehicle preparation call.
    fn on_scooter_vehicle_prepared(
        &self,
        veh: Handle,
        now_ms: u64,
        live_cur_veh: Option<Handle>,
    ) -> PrepOutcome {
        if !self.active.load(Ordering::Acquire) || !self.enabled.load(Ordering::Relaxed) {
            return PrepOutcome::default();
        }
        if !veh.valid() {
            return PrepOutcome::default();
        }

        let prev_until = self.scooter_window_until_ms.load(Ordering::Acquire);
        let opened_new_window = now_ms > prev_until;
        if opened_new_window {
            // Promote non-NPC candidates from the prior window so repairing a previously
            // delivered or initialized vehicle in a later call is recognized as a repair.
            let old_count = (self.cand_count.load(Ordering::Acquire) as usize).min(MAX_CANDIDATES);
            for i in 0..old_count {
                let prev_cand = self.cand[i].load();
                if prev_cand.valid() && !self.is_vehicle_blacklisted_as_npc(prev_cand) {
                    self.record_preexisting_vehicle(prev_cand);
                }
                self.cand_is_repair[i].store(false, Ordering::Release);
            }

            let cur_veh = live_cur_veh.unwrap_or_else(|| self.player_veh.load());
            let last_veh = if cur_veh.valid() {
                cur_veh
            } else {
                self.last_player_veh.load()
            };
            self.veh_before_scooter.store(cur_veh);
            self.last_veh_before_scooter.store(last_veh);
            self.was_in_vehicle_at_scooter
                .store(cur_veh.valid(), Ordering::Release);
            self.window_baseline_seq.store(
                self.seq_lagged_baseline.load(Ordering::Acquire),
                Ordering::Release,
            );
            self.window_is_repair.store(false, Ordering::Release);
            self.cand_count.store(0, Ordering::Release);
        }

        let is_repair =
            !self.is_vehicle_blacklisted_as_npc(veh) && self.is_existing_repair_candidate(veh);
        let mut became_repair = false;

        let count = (self.cand_count.load(Ordering::Acquire) as usize).min(MAX_CANDIDATES);
        let mut found_idx = None;
        for (i, slot) in self.cand[..count].iter().enumerate() {
            if slot.load() == veh {
                found_idx = Some(i);
                break;
            }
        }

        if let Some(i) = found_idx {
            if is_repair {
                self.cand_is_repair[i].store(true, Ordering::Release);
            }
        } else if count < MAX_CANDIDATES {
            self.cand[count].store(veh);
            self.cand_is_repair[count].store(is_repair, Ordering::Release);
            self.cand_count.store((count + 1) as u32, Ordering::Release);
        }

        self.scooter_window_until_ms
            .store(now_ms.saturating_add(SCOOTER_WINDOW_MS), Ordering::Release);

        if is_repair {
            became_repair = !self.window_is_repair.swap(true, Ordering::AcqRel);
            // If an early teleport armed seat confirmation before the repaired vehicle was seen,
            // disarm it immediately when Option 3 / Option 1 says we should stay outside.
            if !self.should_intercept_scooter_exit(now_ms) {
                self.pending_seat_confirm.store(false, Ordering::Release);
            }
        }

        PrepOutcome {
            opened_new_window,
            is_repair,
            became_repair,
        }
    }

    fn should_intercept_scooter_exit(&self, now_ms: u64) -> bool {
        if !self.active.load(Ordering::Acquire) || !self.enabled.load(Ordering::Relaxed) {
            return false;
        }
        if now_ms > self.scooter_window_until_ms.load(Ordering::Acquire) {
            return false;
        }

        // Option 3: When enabled, never intercept or warp if the player was on foot
        // when calling Scooter Bros (applies to both repairs and vehicle deliveries).
        if self.only_when_inside.load(Ordering::Relaxed)
            && !self.was_in_vehicle_at_scooter.load(Ordering::Acquire)
        {
            return false;
        }

        let stay_in_car = self.stay_in_vehicle.load(Ordering::Relaxed);
        if self.window_is_repair.load(Ordering::Acquire) {
            return stay_in_car;
        }

        stay_in_car || self.auto_enter.load(Ordering::Relaxed)
    }

    fn choose_best_target_vehicle(
        &self,
        player_ped: Handle,
        mut does_exist: impl FnMut(Handle) -> bool,
        mut driver_of: impl FnMut(Handle) -> Handle,
    ) -> Handle {
        let prev_veh = self.veh_before_scooter.load();
        let auto_enter = self.auto_enter.load(Ordering::Relaxed);
        let stay_in_car = self.stay_in_vehicle.load(Ordering::Relaxed);
        let only_when_inside = self.only_when_inside.load(Ordering::Relaxed);
        let was_in_veh = self.was_in_vehicle_at_scooter.load(Ordering::Acquire);

        // Option 3 hard gate: never warp the player into any vehicle when they called
        // Scooter Bros from on foot.
        if only_when_inside && !was_in_veh {
            return Handle::ZERO;
        }

        let mut is_free_of_npc = |veh: Handle| -> bool {
            if self.is_vehicle_blacklisted_as_npc(veh) {
                return false;
            }
            let driver = driver_of(veh);
            !driver.valid() || driver == player_ped
        };

        let count = (self.cand_count.load(Ordering::Acquire) as usize).min(MAX_CANDIDATES);
        let mut repaired_current_veh = Handle::ZERO;
        let mut repaired_existing_veh = Handle::ZERO;
        let mut new_delivered_veh = Handle::ZERO;

        for i in 0..count {
            let cand = self.cand[i].load();
            if !cand.valid() || !does_exist(cand) {
                continue;
            }
            if !is_free_of_npc(cand) {
                continue;
            }

            if prev_veh.valid() && cand == prev_veh {
                repaired_current_veh = cand;
            } else if self.cand_is_repair[i].load(Ordering::Acquire)
                || self.is_existing_repair_candidate(cand)
            {
                if !repaired_existing_veh.valid() {
                    repaired_existing_veh = cand;
                }
            } else if !new_delivered_veh.valid() {
                new_delivered_veh = cand;
            }
        }

        // 1. Repair of an existing vehicle (currently seated or previously existing car):
        //    governed by Option 1 (`stay_in_vehicle`).
        let repaired_veh = if repaired_current_veh.valid() {
            repaired_current_veh
        } else {
            repaired_existing_veh
        };
        if repaired_veh.valid() || self.window_is_repair.load(Ordering::Acquire) {
            if stay_in_car {
                if repaired_veh.valid() {
                    return repaired_veh;
                }
                if prev_veh.valid() && does_exist(prev_veh) && is_free_of_npc(prev_veh) {
                    return prev_veh;
                }
            }
            return Handle::ZERO;
        }

        // 2. Option 2: New vehicle delivered by Scooter Bros (not an NPC scooter).
        if auto_enter && new_delivered_veh.valid() {
            return new_delivered_veh;
        }

        // 3. Fallback: keep the player in their previous vehicle if seated and no new car replaced it.
        if stay_in_car
            && !new_delivered_veh.valid()
            && prev_veh.valid()
            && does_exist(prev_veh)
            && is_free_of_npc(prev_veh)
        {
            return prev_veh;
        }

        Handle::ZERO
    }
}

// --- Process-wide detour state (detour trampolines are bare Win64 functions without a user arg) ---
static HOST: OnceLock<Host> = OnceLock::new();
static TITLE_BASE: AtomicUsize = AtomicUsize::new(0);
static TRACKER: ScooterTracker = ScooterTracker::new();
static IN_DETOUR_NATIVE: AtomicBool = AtomicBool::new(false);

static ORIG_SET_PETROL: AtomicUsize = AtomicUsize::new(0);
static ORIG_SET_HOTWIRED: AtomicUsize = AtomicUsize::new(0);
static ORIG_SET_TYRE_FIXED: AtomicUsize = AtomicUsize::new(0);
static ORIG_SET_COORDS: AtomicUsize = AtomicUsize::new(0);
static ORIG_SET_COORDS_DEFERRED: AtomicUsize = AtomicUsize::new(0);
static ORIG_SET_PLAYER_CONTROL: AtomicUsize = AtomicUsize::new(0);
static ORIG_TASK_ENTER_VEH: AtomicUsize = AtomicUsize::new(0);
static ORIG_TASK_VEH_DRIVE: AtomicUsize = AtomicUsize::new(0);

fn now_ms() -> u64 {
    static EPOCH: OnceLock<Instant> = OnceLock::new();
    EPOCH.get_or_init(Instant::now).elapsed().as_millis() as u64 + 1
}

#[inline]
unsafe fn call_original(slot: &AtomicUsize, ctx: *mut GameNativeCallCtx) {
    let addr = slot.load(Ordering::Acquire);
    if addr != 0 {
        let orig: GameNativeHandlerFn = unsafe { std::mem::transmute(addr) };
        unsafe { orig(ctx) };
    }
}

#[inline]
unsafe fn direct_handler(rva: usize) -> Option<GameNativeHandlerFn> {
    let base = TITLE_BASE.load(Ordering::Acquire);
    if base == 0 {
        return None;
    }
    Some(unsafe { std::mem::transmute::<usize, GameNativeHandlerFn>(base + rva) })
}

// --- Direct script-thread native helpers (safe inside title-originating detours) ---

fn direct_player_ped_id() -> Handle {
    let Some(f) = (unsafe { direct_handler(RVA_PLAYER_PED_ID) }) else {
        return Handle::ZERO;
    };
    let mut res = AlignedCells([0u64; 4]);
    let mut ctx = GameNativeCallCtx {
        args: std::ptr::null_mut(),
        result: res.0.as_mut_ptr(),
        arg_count: 0,
        reserved: 0,
    };
    unsafe { f(&raw mut ctx) };
    Handle::from_cells([res.0[0], res.0[1]])
}

fn direct_get_vehicle_ped_is_using(ped: Handle) -> Handle {
    if !ped.valid() {
        return Handle::ZERO;
    }
    let Some(f) = (unsafe { direct_handler(RVA_GET_VEHICLE_PED_IS_USING) }) else {
        return Handle::ZERO;
    };
    let mut args = AlignedCells([ped.lo, ped.hi, 0, 0]);
    let mut res = AlignedCells([0u64; 4]);
    let mut ctx = GameNativeCallCtx {
        args: args.0.as_mut_ptr(),
        result: res.0.as_mut_ptr(),
        arg_count: 3,
        reserved: 0,
    };
    unsafe { f(&raw mut ctx) };
    Handle::from_cells([res.0[0], res.0[1]])
}

fn direct_does_entity_exist(entity: Handle) -> bool {
    if !entity.valid() {
        return false;
    }
    let Some(f) = (unsafe { direct_handler(RVA_DOES_ENTITY_EXIST) }) else {
        return false;
    };
    let mut args = AlignedCells([entity.lo, entity.hi, 0, 0]);
    let mut res = AlignedCells([0u64; 4]);
    let mut ctx = GameNativeCallCtx {
        args: args.0.as_mut_ptr(),
        result: res.0.as_mut_ptr(),
        arg_count: 2,
        reserved: 0,
    };
    unsafe { f(&raw mut ctx) };
    (res.0[0] & 0xFF) != 0
}

fn direct_get_ped_in_driver_seat(veh: Handle) -> Handle {
    if !veh.valid() {
        return Handle::ZERO;
    }
    let Some(f) = (unsafe { direct_handler(RVA_GET_PED_IN_VEHICLE_SEAT) }) else {
        return Handle::ZERO;
    };
    let mut args = AlignedCells([veh.lo, veh.hi, DRIVER_SEAT, 0]);
    let mut res = AlignedCells([0u64; 4]);
    let mut ctx = GameNativeCallCtx {
        args: args.0.as_mut_ptr(),
        result: res.0.as_mut_ptr(),
        arg_count: 3,
        reserved: 0,
    };
    unsafe { f(&raw mut ctx) };
    Handle::from_cells([res.0[0], res.0[1]])
}

fn direct_clear_ped_tasks(ped: Handle) {
    if !ped.valid() {
        return;
    }
    let Some(f) = (unsafe { direct_handler(RVA_CLEAR_PED_TASKS) }) else {
        return;
    };
    let mut args = AlignedCells([ped.lo, ped.hi, 0, 0]);
    let mut res = AlignedCells([0u64; 4]);
    let mut ctx = GameNativeCallCtx {
        args: args.0.as_mut_ptr(),
        result: res.0.as_mut_ptr(),
        arg_count: 3,
        reserved: 0,
    };
    unsafe { f(&raw mut ctx) };
}

fn direct_task_warp_ped_into_vehicle(ped: Handle, veh: Handle) {
    if !ped.valid() || !veh.valid() {
        return;
    }
    let Some(f) = (unsafe { direct_handler(RVA_TASK_WARP_PED_INTO_VEHICLE) }) else {
        return;
    };
    let mut args = AlignedCells([ped.lo, ped.hi, veh.lo, veh.hi, DRIVER_SEAT, 0, 0, 0]);
    let mut res = AlignedCells([0u64; 4]);
    let mut ctx = GameNativeCallCtx {
        args: args.0.as_mut_ptr(),
        result: res.0.as_mut_ptr(),
        arg_count: 5,
        reserved: 0,
    };
    unsafe { f(&raw mut ctx) };
}

// --- Host-managed native helpers (for `tick()`) ---

fn tick_player_ped_id(natives: Natives) -> Handle {
    unsafe { natives.call::<2>(H_PLAYER_PED_ID, &[]) }
        .map(Handle::from_cells)
        .unwrap_or(Handle::ZERO)
}

fn tick_get_vehicle_ped_is_using(natives: Natives, ped: Handle) -> Handle {
    if !ped.valid() {
        return Handle::ZERO;
    }
    unsafe { natives.call::<2>(H_GET_VEHICLE_PED_IS_USING, &[ped.lo, ped.hi, 0]) }
        .map(Handle::from_cells)
        .unwrap_or(Handle::ZERO)
}

fn tick_does_entity_exist(natives: Natives, entity: Handle) -> bool {
    if !entity.valid() {
        return false;
    }
    unsafe { natives.call::<1>(H_DOES_ENTITY_EXIST, &[entity.lo, entity.hi]) }
        .is_some_and(|[r]| (r & 0xFF) != 0)
}

fn tick_get_ped_in_driver_seat(natives: Natives, veh: Handle) -> Handle {
    if !veh.valid() {
        return Handle::ZERO;
    }
    unsafe { natives.call::<2>(H_GET_PED_IN_VEHICLE_SEAT, &[veh.lo, veh.hi, DRIVER_SEAT]) }
        .map(Handle::from_cells)
        .unwrap_or(Handle::ZERO)
}

fn tick_clear_ped_tasks(natives: Natives, ped: Handle) {
    if !ped.valid() {
        return;
    }
    unsafe {
        let _ = natives.call_void(H_CLEAR_PED_TASKS, &[ped.lo, ped.hi, 0]);
    }
}

fn tick_task_warp_ped_into_vehicle(natives: Natives, ped: Handle, veh: Handle) {
    if !ped.valid() || !veh.valid() {
        return;
    }
    unsafe {
        let _ = natives.call_void(
            H_TASK_WARP_PED_INTO_VEHICLE,
            &[ped.lo, ped.hi, veh.lo, veh.hi, DRIVER_SEAT],
        );
    }
}

struct ReentrancyGuard;
impl ReentrancyGuard {
    fn try_enter() -> Option<Self> {
        (!IN_DETOUR_NATIVE.swap(true, Ordering::AcqRel)).then_some(Self)
    }
}
impl Drop for ReentrancyGuard {
    fn drop(&mut self) {
        IN_DETOUR_NATIVE.store(false, Ordering::Release);
    }
}

fn handle_scooter_prep(veh: Handle, caller: usize, source: &'static str) {
    if !is_title_code(caller) {
        return;
    }
    let now = now_ms();
    let mut live_cur_veh = None;
    if let Some(_guard) = ReentrancyGuard::try_enter() {
        let ped = direct_player_ped_id();
        if ped.valid() {
            TRACKER.observe_player_ped(ped, now);
            let cur = direct_get_vehicle_ped_is_using(ped);
            TRACKER.observe_player_vehicle(cur, now);
            live_cur_veh = Some(cur);
        }
    }
    let outcome = TRACKER.on_scooter_vehicle_prepared(veh, now, live_cur_veh);
    if (outcome.opened_new_window
        || outcome.became_repair
        || TRACKER.debug_log.load(Ordering::Relaxed))
        && let Some(host) = HOST.get()
    {
        let prev = TRACKER.veh_before_scooter.load();
        let last = TRACKER.last_veh_before_scooter.load();
        host.log(
            LogLevel::Info,
            &format!(
                "Scooter prep ({source}): cand={:#018X} prevVeh={:#018X} lastVeh={:#018X} wasInVeh={} isRepair={} newWin={}",
                veh.hi,
                prev.hi,
                last.hi,
                TRACKER.was_in_vehicle_at_scooter.load(Ordering::Acquire),
                outcome.is_repair,
                outcome.opened_new_window,
            ),
        );
    }
}

// --- Chained Win64 detour bodies ---

extern "win64" fn body_set_petrol(raw: *mut c_void, caller: usize) {
    let ctx = raw.cast::<GameNativeCallCtx>();
    let _ = catch_unwind(AssertUnwindSafe(|| {
        if !ctx.is_null() {
            let c = unsafe { &*ctx };
            if !c.args.is_null() && c.arg_count >= 2 {
                let args = unsafe { std::slice::from_raw_parts(c.args, c.arg_count as usize) };
                handle_scooter_prep(Handle::from_cells([args[0], args[1]]), caller, "petrol");
            }
        }
    }));
    unsafe { call_original(&ORIG_SET_PETROL, ctx) };
}

extern "win64" fn body_set_hotwired(raw: *mut c_void, caller: usize) {
    let ctx = raw.cast::<GameNativeCallCtx>();
    let _ = catch_unwind(AssertUnwindSafe(|| {
        if !ctx.is_null() {
            let c = unsafe { &*ctx };
            if !c.args.is_null() && c.arg_count >= 3 {
                let args = unsafe { std::slice::from_raw_parts(c.args, c.arg_count as usize) };
                if args[2] == 0 {
                    handle_scooter_prep(Handle::from_cells([args[0], args[1]]), caller, "hotwire");
                }
            }
        }
    }));
    unsafe { call_original(&ORIG_SET_HOTWIRED, ctx) };
}

extern "win64" fn body_set_tyre_fixed(raw: *mut c_void, caller: usize) {
    let ctx = raw.cast::<GameNativeCallCtx>();
    let _ = catch_unwind(AssertUnwindSafe(|| {
        if !ctx.is_null() {
            let c = unsafe { &*ctx };
            if !c.args.is_null() && c.arg_count >= 2 {
                let args = unsafe { std::slice::from_raw_parts(c.args, c.arg_count as usize) };
                handle_scooter_prep(Handle::from_cells([args[0], args[1]]), caller, "tyre");
            }
        }
    }));
    unsafe { call_original(&ORIG_SET_TYRE_FIXED, ctx) };
}

extern "win64" fn body_task_enter_veh(raw: *mut c_void, caller: usize) {
    let ctx = raw.cast::<GameNativeCallCtx>();
    let _ = catch_unwind(AssertUnwindSafe(|| {
        if is_title_code(caller) && !ctx.is_null() {
            let c = unsafe { &*ctx };
            if !c.args.is_null() && c.arg_count >= 4 {
                let args = unsafe { std::slice::from_raw_parts(c.args, c.arg_count as usize) };
                let ped = Handle::from_cells([args[0], args[1]]);
                let veh = Handle::from_cells([args[2], args[3]]);
                let now = now_ms();
                if TRACKER.matches_player_ped(ped) {
                    TRACKER.observe_player_vehicle(veh, now);
                } else {
                    TRACKER.observe_world_handle(ped, now);
                    TRACKER.observe_world_handle(veh, now);
                    TRACKER.blacklist_npc_vehicle(veh);
                }
            }
        }
    }));
    unsafe { call_original(&ORIG_TASK_ENTER_VEH, ctx) };
}

extern "win64" fn body_task_veh_drive(raw: *mut c_void, caller: usize) {
    let ctx = raw.cast::<GameNativeCallCtx>();
    let _ = catch_unwind(AssertUnwindSafe(|| {
        if is_title_code(caller) && !ctx.is_null() {
            let c = unsafe { &*ctx };
            if !c.args.is_null() && c.arg_count >= 4 {
                let args = unsafe { std::slice::from_raw_parts(c.args, c.arg_count as usize) };
                let ped = Handle::from_cells([args[0], args[1]]);
                let veh = Handle::from_cells([args[2], args[3]]);
                let now = now_ms();
                if !TRACKER.matches_player_ped(ped) {
                    TRACKER.observe_world_handle(ped, now);
                    TRACKER.observe_world_handle(veh, now);
                    TRACKER.blacklist_npc_vehicle(veh);
                }
            }
        }
    }));
    unsafe { call_original(&ORIG_TASK_VEH_DRIVE, ctx) };
}

fn should_block_player_teleport(ctx: *mut GameNativeCallCtx, caller: usize) -> bool {
    if !is_title_code(caller) || ctx.is_null() {
        return false;
    }
    let c = unsafe { &*ctx };
    if c.args.is_null() || c.arg_count < 2 {
        return false;
    }
    let args = unsafe { std::slice::from_raw_parts(c.args, c.arg_count as usize) };
    let entity = Handle::from_cells([args[0], args[1]]);
    if TRACKER.matches_player_ped(entity) && TRACKER.should_intercept_scooter_exit(now_ms()) {
        TRACKER
            .blocked_teleport_count
            .fetch_add(1, Ordering::Relaxed);
        TRACKER.pending_seat_confirm.store(true, Ordering::Release);
        return true;
    }
    false
}

extern "win64" fn body_set_coords(raw: *mut c_void, caller: usize) {
    let ctx = raw.cast::<GameNativeCallCtx>();
    let blocked =
        catch_unwind(AssertUnwindSafe(|| should_block_player_teleport(ctx, caller))).unwrap_or(false);
    if blocked {
        return;
    }
    unsafe { call_original(&ORIG_SET_COORDS, ctx) };
}

extern "win64" fn body_set_coords_deferred(raw: *mut c_void, caller: usize) {
    let ctx = raw.cast::<GameNativeCallCtx>();
    let blocked =
        catch_unwind(AssertUnwindSafe(|| should_block_player_teleport(ctx, caller))).unwrap_or(false);
    if blocked {
        return;
    }
    unsafe { call_original(&ORIG_SET_COORDS_DEFERRED, ctx) };
}

extern "win64" fn body_set_player_control(raw: *mut c_void, caller: usize) {
    let ctx = raw.cast::<GameNativeCallCtx>();
    unsafe { call_original(&ORIG_SET_PLAYER_CONTROL, ctx) };

    let _ = catch_unwind(AssertUnwindSafe(|| {
        if !is_title_code(caller) || ctx.is_null() {
            return;
        }
        let c = unsafe { &*ctx };
        if c.args.is_null() || c.arg_count < 2 {
            return;
        }
        let args = unsafe { std::slice::from_raw_parts(c.args, c.arg_count as usize) };
        if (args[1] & 1) == 0 || !TRACKER.should_intercept_scooter_exit(now_ms()) {
            return;
        }

        TRACKER.pending_seat_confirm.store(true, Ordering::Release);

        // Immediately warp on control restore (matching standalone_dll.cpp), while `tick()`
        // also reinforces the seat for 1.2s (matching vise_plugin.cpp).
        let Some(_guard) = ReentrancyGuard::try_enter() else {
            return;
        };
        let ped = direct_player_ped_id();
        if !ped.valid() {
            return;
        }
        TRACKER.player_ped.store(ped);
        let target = TRACKER.choose_best_target_vehicle(
            ped,
            direct_does_entity_exist,
            direct_get_ped_in_driver_seat,
        );
        if !target.valid() {
            return;
        }
        let cur_veh = direct_get_vehicle_ped_is_using(ped);
        if !(cur_veh.valid() && cur_veh == target) {
            direct_clear_ped_tasks(ped);
            direct_task_warp_ped_into_vehicle(ped, target);
            if let Some(host) = HOST.get() {
                let prev = TRACKER.veh_before_scooter.load();
                host.log(
                    LogLevel::Info,
                    &format!(
                        "Warped player into vehicle hi={:#018X} on SET_PLAYER_CONTROL (prevVeh={:#018X}, stay={}, autoEnter={})",
                        target.hi,
                        prev.hi,
                        TRACKER.stay_in_vehicle.load(Ordering::Relaxed),
                        TRACKER.auto_enter.load(Ordering::Relaxed),
                    ),
                );
            }
        }
    }));
}

native_hook!(fn detour_set_petrol => body_set_petrol);
native_hook!(fn detour_set_hotwired => body_set_hotwired);
native_hook!(fn detour_set_tyre_fixed => body_set_tyre_fixed);
native_hook!(fn detour_set_coords => body_set_coords);
native_hook!(fn detour_set_coords_deferred => body_set_coords_deferred);
native_hook!(fn detour_set_player_control => body_set_player_control);
native_hook!(fn detour_task_enter_veh => body_task_enter_veh);
native_hook!(fn detour_task_veh_drive => body_task_veh_drive);

// --- Live config & action callbacks ---

struct BetterScooterBros {
    host: Host,
    auto_enter_cfg: AtomicU32,
    hook_handles: [AtomicU64; HOOK_COUNT],
    tick_state: Mutex<TickState>,
}

impl BetterScooterBros {
    fn from_user<'a>(user: usize) -> Option<&'a Self> {
        if user == 0 {
            return None;
        }
        Some(unsafe { &*(user as *const Self) })
    }

    fn install_detour_slot(
        &self,
        slot: usize,
        name: &str,
        rva: usize,
        expected: &[u8],
        detour_fn: extern "win64" fn(*mut c_void),
        orig_slot: &'static AtomicUsize,
    ) -> Result<(), String> {
        let base = self.host.title_base();
        let api = self.host.raw().detours;
        let desc = DetourDesc {
            size: DetourDesc::SIZE_V1_6,
            flags: 0,
            target: base + rva,
            expected: expected.as_ptr(),
            expected_len: expected.len(),
            detour: detour_fn as *const () as usize,
            out_original: orig_slot.as_ptr(),
        };
        let mut handle = 0u64;
        let status = unsafe { (api.install)(api.ctx, &desc, &raw mut handle) };
        if status != HOOK_OK || handle == 0 {
            return Err(format!(
                "failed to install chained detour on {name} (rva={rva:#x}, status={status})"
            ));
        }
        self.hook_handles[slot].store(handle, Ordering::Release);
        Ok(())
    }

    fn remove_all_detours(&self) {
        let api = self.host.raw().detours;
        for slot in &self.hook_handles {
            let handle = slot.swap(0, Ordering::AcqRel);
            if handle != 0 {
                unsafe { (api.remove)(api.ctx, handle) };
            }
        }
    }
}

unsafe extern "C" fn on_enabled_change(_user: usize, _id: ConfigId, value: bool) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        TRACKER.enabled.store(value, Ordering::Relaxed);
        if let Some(host) = HOST.get() {
            host.log(
                LogLevel::Info,
                if value {
                    "Better Scooter Bros enabled"
                } else {
                    "Better Scooter Bros paused"
                },
            );
        }
    }));
}

unsafe extern "C" fn on_stay_in_vehicle_change(_user: usize, _id: ConfigId, value: bool) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        TRACKER.stay_in_vehicle.store(value, Ordering::Relaxed);
        if let Some(host) = HOST.get() {
            host.log(
                LogLevel::Info,
                &format!("Option 1 (Stay in vehicle during repair) = {value}"),
            );
        }
    }));
}

unsafe extern "C" fn on_auto_enter_change(_user: usize, _id: ConfigId, value: bool) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        TRACKER.auto_enter.store(value, Ordering::Relaxed);
        if let Some(host) = HOST.get() {
            host.log(
                LogLevel::Info,
                &format!("Option 2 (Auto-enter delivered vehicle) = {value}"),
            );
        }
    }));
}

unsafe extern "C" fn on_only_when_inside_change(_user: usize, _id: ConfigId, value: bool) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        TRACKER.only_when_inside.store(value, Ordering::Relaxed);
        if let Some(host) = HOST.get() {
            host.log(
                LogLevel::Info,
                &format!("Option 3 (Only when inside vehicle) = {value}"),
            );
        }
    }));
}

unsafe extern "C" fn on_debug_log_change(_user: usize, _id: ConfigId, value: bool) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        TRACKER.debug_log.store(value, Ordering::Relaxed);
    }));
}

unsafe extern "C" fn on_toggle_auto_enter(user: usize, _id: ActionId) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        let Some(m) = BetterScooterBros::from_user(user) else {
            return;
        };
        let next = !TRACKER.auto_enter.load(Ordering::Relaxed);
        TRACKER.auto_enter.store(next, Ordering::Relaxed);
        let cfg_id = m.auto_enter_cfg.load(Ordering::Acquire);
        if cfg_id != 0 {
            let _ = m.host.config().set_bool(cfg_id, next);
        }
        let msg = if next {
            "Better Scooter Bros: Auto-enter delivered car ON"
        } else {
            "Better Scooter Bros: Auto-enter delivered car OFF"
        };
        m.host.log(LogLevel::Info, msg);
        m.host.toast(msg, 2_500);
    }));
}

impl NativeMod for BetterScooterBros {
    const HAS_OVERLAY: bool = false;

    fn init(host: Host) -> Result<Self, String> {
        let base = host.title_base();
        let size = host.title_image_size();
        let timestamp = host.title_timestamp();
        if base == 0 || size != EXPECTED_IMAGE_SIZE || timestamp != EXPECTED_TIMESTAMP {
            return Err(format!(
                "unsupported game image (base={base:#x}, size={size:#x}, ts={timestamp:#x}); expected 1.0.2.1"
            ));
        }

        TITLE_BASE.store(base, Ordering::Release);
        let _ = HOST.set(host);
        host.log(
            LogLevel::Info,
            &format!(
                "Better Scooter Bros v0.8.1 initializing (base={base:#x}, size={size:#x}, ts={timestamp:#x})"
            ),
        );

        Ok(Self {
            host,
            auto_enter_cfg: AtomicU32::new(0),
            hook_handles: [const { AtomicU64::new(0) }; HOOK_COUNT],
            tick_state: Mutex::new(TickState::new()),
        })
    }

    fn register(&self, host: Host) -> Result<(), String> {
        let user = std::ptr::from_ref(self) as usize;
        let cfg = host.config();

        let enabled_id = cfg
            .register_bool(
                "enabled",
                "Enable Better Scooter Bros",
                "Master toggle for all Scooter Bros vehicle seat behaviors.",
                true,
                Some(on_enabled_change),
                user,
            )
            .ok_or_else(|| "failed to register 'enabled' setting".to_owned())?;
        TRACKER
            .enabled
            .store(cfg.get_bool(enabled_id), Ordering::Relaxed);

        let stay_id = cfg
            .register_bool(
                "stay_in_vehicle_during_repair",
                "Option 1: Stay in vehicle during repair",
                "Prevents Scooter Bros from forcing you out when repairing your current vehicle.",
                true,
                Some(on_stay_in_vehicle_change),
                user,
            )
            .ok_or_else(|| "failed to register 'stay_in_vehicle_during_repair' setting".to_owned())?;
        TRACKER
            .stay_in_vehicle
            .store(cfg.get_bool(stay_id), Ordering::Relaxed);

        let auto_enter_id = cfg
            .register_bool(
                "auto_enter_vehicle_on_call",
                "Option 2: Auto-enter delivered vehicle",
                "Automatically warps you into the driver's seat when calling Scooter Bros for a new vehicle.",
                true,
                Some(on_auto_enter_change),
                user,
            )
            .ok_or_else(|| "failed to register 'auto_enter_vehicle_on_call' setting".to_owned())?;
        self.auto_enter_cfg.store(auto_enter_id, Ordering::Release);
        TRACKER
            .auto_enter
            .store(cfg.get_bool(auto_enter_id), Ordering::Relaxed);

        let only_inside_id = cfg
            .register_bool(
                "only_when_inside_vehicle",
                "Option 3: Only when inside vehicle",
                "Only keep or warp you into a vehicle when you were already inside one when calling Scooter Bros (stays on foot otherwise).",
                true,
                Some(on_only_when_inside_change),
                user,
            )
            .ok_or_else(|| "failed to register 'only_when_inside_vehicle' setting".to_owned())?;
        TRACKER
            .only_when_inside
            .store(cfg.get_bool(only_inside_id), Ordering::Relaxed);

        let debug_id = cfg
            .register_bool(
                "debug_log",
                "Debug logging",
                "Write extra diagnostic details to the mod log.",
                false,
                Some(on_debug_log_change),
                user,
            )
            .ok_or_else(|| "failed to register 'debug_log' setting".to_owned())?;
        TRACKER
            .debug_log
            .store(cfg.get_bool(debug_id), Ordering::Relaxed);

        host.actions()
            .action(
                "toggle_auto_enter",
                "Toggle Option 2: Auto-enter delivered car",
            )
            .description("Enables or disables automatically entering newly delivered Scooter Bros vehicles.")
            .default_key(KeyChord::new(VK_F8, MOD_CTRL))
            .on_trigger(on_toggle_auto_enter, user)
            .ok_or_else(|| "failed to register 'toggle_auto_enter' action".to_owned())?;

        let hooks: [(
            &str,
            usize,
            &[u8],
            extern "win64" fn(*mut c_void),
            &'static AtomicUsize,
        ); HOOK_COUNT] = [
            (
                "VEHICLE::_SET_PETROL_LEVEL_FRACTION",
                RVA_SET_PETROL_LEVEL_FRACTION,
                PROLOGUE_SUB_RSP_38,
                detour_set_petrol,
                &ORIG_SET_PETROL,
            ),
            (
                "VEHICLE::SET_VEHICLE_NEEDS_TO_BE_HOTWIRED",
                RVA_SET_VEHICLE_HOTWIRED,
                PROLOGUE_SUB_RSP_38,
                detour_set_hotwired,
                &ORIG_SET_HOTWIRED,
            ),
            (
                "VEHICLE::SET_VEHICLE_TYRE_FIXED",
                RVA_SET_VEHICLE_TYRE_FIXED,
                PROLOGUE_SUB_RSP_38,
                detour_set_tyre_fixed,
                &ORIG_SET_TYRE_FIXED,
            ),
            (
                "ENTITY::SET_ENTITY_COORDS_NO_OFFSET",
                RVA_SET_ENTITY_COORDS_NO_OFFSET,
                PROLOGUE_SUB_RSP_58,
                detour_set_coords,
                &ORIG_SET_COORDS,
            ),
            (
                "ENTITY::_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED",
                RVA_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED,
                PROLOGUE_SUB_RSP_58,
                detour_set_coords_deferred,
                &ORIG_SET_COORDS_DEFERRED,
            ),
            (
                "PLAYER::SET_PLAYER_CONTROL",
                RVA_SET_PLAYER_CONTROL,
                PROLOGUE_SUB_RSP_28,
                detour_set_player_control,
                &ORIG_SET_PLAYER_CONTROL,
            ),
            (
                "TASK::TASK_ENTER_VEHICLE",
                RVA_TASK_ENTER_VEHICLE,
                PROLOGUE_SUB_RSP_58,
                detour_task_enter_veh,
                &ORIG_TASK_ENTER_VEH,
            ),
            (
                "TASK::TASK_VEHICLE_DRIVE_TO_DESTINATION",
                RVA_TASK_VEH_DRIVE_TO_DEST,
                PROLOGUE_SUB_RSP_88,
                detour_task_veh_drive,
                &ORIG_TASK_VEH_DRIVE,
            ),
        ];

        for (slot, (name, rva, expected, detour, orig)) in hooks.into_iter().enumerate() {
            if let Err(err) = self.install_detour_slot(slot, name, rva, expected, detour, orig) {
                self.remove_all_detours();
                return Err(err);
            }
        }

        TRACKER.active.store(true, Ordering::Release);
        host.log(
            LogLevel::Info,
            &format!(
                "Better Scooter Bros v0.8.1 loaded (8 chained detours active; stay={}, autoEnter={}, onlyWhenInside={})",
                TRACKER.stay_in_vehicle.load(Ordering::Relaxed),
                TRACKER.auto_enter.load(Ordering::Relaxed),
                TRACKER.only_when_inside.load(Ordering::Relaxed),
            ),
        );
        Ok(())
    }

    fn tick(&self, _frame: u32, dt_seconds: f64, player_ready: bool) {
        if !player_ready || !TRACKER.active.load(Ordering::Acquire) {
            return;
        }

        let dt = if dt_seconds > 0.0 && dt_seconds < 1.0 {
            dt_seconds
        } else {
            0.016
        };

        let natives = self.host.natives();
        let ped = tick_player_ped_id(natives);
        if !ped.valid() {
            return;
        }

        let current_veh = tick_get_vehicle_ped_is_using(natives, ped);
        let now = now_ms();
        TRACKER.observe_player_ped(ped, now);
        TRACKER.observe_player_vehicle(current_veh, now);

        let Ok(mut state) = self.tick_state.try_lock() else {
            return;
        };

        if !state.logged_first_tick {
            state.logged_first_tick = true;
            self.host.log(
                LogLevel::Info,
                &format!("Script tick active (player ped hi={:#018X})", ped.hi),
            );
        }

        if TRACKER.pending_seat_confirm.load(Ordering::Acquire) {
            state.seat_confirm_elapsed += dt;

            let target = TRACKER.choose_best_target_vehicle(
                ped,
                |h| tick_does_entity_exist(natives, h),
                |h| tick_get_ped_in_driver_seat(natives, h),
            );
            if target.valid() && !(current_veh.valid() && current_veh == target) {
                tick_clear_ped_tasks(natives, ped);
                tick_task_warp_ped_into_vehicle(natives, ped, target);
                if !state.logged_warp_this_session {
                    state.logged_warp_this_session = true;
                    let prev_hi = TRACKER.veh_before_scooter.load().hi;
                    let cands = TRACKER.cand_count.load(Ordering::Acquire);
                    self.host.log(
                        LogLevel::Info,
                        &format!(
                            "Confirmed player in vehicle hi={:#018X} (prevVeh={:#018X}, cands={cands})",
                            target.hi, prev_hi
                        ),
                    );
                }
            }

            if state.seat_confirm_elapsed >= SEAT_CONFIRM_DURATION_S {
                TRACKER.pending_seat_confirm.store(false, Ordering::Release);
                state.seat_confirm_elapsed = 0.0;
                state.logged_warp_this_session = false;
            }
        }

        let blocked = TRACKER.blocked_teleport_count.swap(0, Ordering::Relaxed);
        if blocked > 0 {
            self.host.log(
                LogLevel::Info,
                &format!("Blocked {blocked} Scooter Bros forced-exit teleport(s) on player"),
            );
        }
    }

    fn shutdown(&self) {
        TRACKER.active.store(false, Ordering::Release);
        self.remove_all_detours();
        self.host
            .log(LogLevel::Info, "Better Scooter Bros shut down cleanly");
    }
}

declare_mod!(BetterScooterBros);

#[cfg(test)]
mod tests {
    use super::*;

    const PLAYER: Handle = Handle { lo: 1, hi: 0x100 };
    const NPC: Handle = Handle { lo: 2, hi: 0x200 };
    const MY_CAR: Handle = Handle { lo: 10, hi: 0xA00 };
    const NEW_CAR: Handle = Handle { lo: 11, hi: 0xB00 };
    const SCOOTER: Handle = Handle { lo: 12, hi: 0xC00 };

    fn active_tracker() -> ScooterTracker {
        let t = ScooterTracker::new();
        t.active.store(true, Ordering::Release);
        t.player_ped.store(PLAYER);
        t
    }

    #[test]
    fn keeps_player_in_repaired_current_car() {
        let t = active_tracker();
        t.observe_player_vehicle(MY_CAR, 500);
        let outcome = t.on_scooter_vehicle_prepared(MY_CAR, 1_000, Some(MY_CAR));
        assert!(outcome.opened_new_window);
        assert!(outcome.is_repair);

        assert!(t.should_intercept_scooter_exit(1_500));
        assert!(!t.should_intercept_scooter_exit(5_500));

        let chosen = t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO);
        assert_eq!(chosen, MY_CAR);
    }

    #[test]
    fn option_3_on_keeps_player_outside_when_fixing_from_on_foot() {
        // Exact reproduction of the reported bug:
        // Option 1=true, Option 2=true, Option 3 (only_when_inside)=true.
        // Lucia drove MY_CAR, stepped outside, and called Scooter Bros for a fix.
        let t = active_tracker();
        t.observe_player_vehicle(MY_CAR, 500);
        t.observe_player_vehicle(Handle::ZERO, 800); // stepped out of car

        // Scooter Bros spawns NPC scooter first, then repairs MY_CAR.
        t.on_scooter_vehicle_prepared(SCOOTER, 5_000, Some(Handle::ZERO));
        t.blacklist_npc_vehicle(SCOOTER);
        let repair = t.on_scooter_vehicle_prepared(MY_CAR, 5_010, Some(Handle::ZERO));
        assert!(repair.is_repair);
        assert!(repair.became_repair);

        assert!(!t.should_intercept_scooter_exit(5_050));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            Handle::ZERO
        );
    }

    #[test]
    fn option_3_on_keeps_player_outside_even_if_scooter_not_yet_blacklisted() {
        // Even if the NPC scooter wasn't blacklisted yet during a repair call on foot,
        // recognizing MY_CAR as a repair must never warp the player onto the scooter or car.
        let t = active_tracker();
        t.observe_player_vehicle(MY_CAR, 500);
        t.observe_player_vehicle(Handle::ZERO, 800);

        t.on_scooter_vehicle_prepared(SCOOTER, 5_000, Some(Handle::ZERO));
        t.pending_seat_confirm.store(true, Ordering::Release);
        t.on_scooter_vehicle_prepared(MY_CAR, 5_010, Some(Handle::ZERO));

        assert!(!t.pending_seat_confirm.load(Ordering::Acquire));
        assert!(!t.should_intercept_scooter_exit(5_050));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            Handle::ZERO
        );
    }

    #[test]
    fn option_3_on_keeps_player_outside_when_fixing_never_entered_car_via_seq_baseline() {
        // Realistic GTA VI 1.0.2.1 handles from live PengVIn log:
        // player never sat in car during this session, but car existed well before the call.
        let real_player = Handle {
            lo: 1,
            hi: 0x0002_0003_6B36_6BCC,
        };
        let ambient_npc_veh = Handle {
            lo: 2,
            hi: 0x0002_0150_6B36_7340,
        };
        let existing_car = Handle {
            lo: 3,
            hi: 0x0002_0087_6B36_732B,
        };
        let repair_scooter = Handle {
            lo: 4,
            hi: 0x0002_02C0_6B36_7354,
        };

        let t = ScooterTracker::new();
        t.active.store(true, Ordering::Release);
        t.observe_player_ped(real_player, 1_000);
        t.observe_world_handle(ambient_npc_veh, 1_500);
        t.observe_world_handle(ambient_npc_veh, 3_500); // stages ambient_npc_veh
        t.observe_world_handle(ambient_npc_veh, 5_500); // promotes to lagged baseline

        t.on_scooter_vehicle_prepared(repair_scooter, 10_000, Some(Handle::ZERO));
        t.blacklist_npc_vehicle(repair_scooter);
        let outcome = t.on_scooter_vehicle_prepared(existing_car, 10_010, Some(Handle::ZERO));
        assert!(outcome.is_repair);
        assert!(!t.should_intercept_scooter_exit(10_050));
        assert_eq!(
            t.choose_best_target_vehicle(real_player, |_| true, |_| Handle::ZERO),
            Handle::ZERO
        );
    }

    #[test]
    fn option_3_on_keeps_player_on_foot_for_newly_delivered_car() {
        // When Option 3 (only_when_inside) is ON, calling Scooter Bros while on foot
        // must NEVER put the player inside the car — neither for fixes nor deliveries.
        let real_player = Handle {
            lo: 1,
            hi: 0x0002_0003_6B36_8073,
        };
        let old_car = Handle {
            lo: 2,
            hi: 0x0002_01BA_6B36_8074,
        };
        let delivery_scooter = Handle {
            lo: 3,
            hi: 0x0002_007D_6B36_80B2,
        };
        let delivered_car = Handle {
            lo: 4,
            hi: 0x0002_0090_6B36_80B4,
        };

        let t = ScooterTracker::new();
        t.active.store(true, Ordering::Release);
        t.observe_player_ped(real_player, 1_000);
        t.observe_player_vehicle(old_car, 1_500);
        t.observe_player_vehicle(Handle::ZERO, 3_500);

        t.on_scooter_vehicle_prepared(delivery_scooter, 10_000, Some(Handle::ZERO));
        t.blacklist_npc_vehicle(delivery_scooter);
        t.on_scooter_vehicle_prepared(delivered_car, 10_020, Some(Handle::ZERO));

        assert!(!t.should_intercept_scooter_exit(10_050));
        assert_eq!(
            t.choose_best_target_vehicle(real_player, |_| true, |_| Handle::ZERO),
            Handle::ZERO
        );
    }

    #[test]
    fn option_3_on_auto_enters_newly_delivered_car_when_already_inside_vehicle() {
        // When already seated in a vehicle, Option 3 allows Option 2 to warp straight into
        // the newly delivered vehicle.
        let t = active_tracker();
        t.observe_player_vehicle(MY_CAR, 500);
        t.blacklist_npc_vehicle(SCOOTER);
        t.on_scooter_vehicle_prepared(SCOOTER, 10_000, Some(MY_CAR));
        t.on_scooter_vehicle_prepared(NEW_CAR, 10_020, Some(MY_CAR));

        assert!(t.should_intercept_scooter_exit(10_050));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            NEW_CAR
        );
    }

    #[test]
    fn option_3_off_auto_enters_newly_delivered_car_from_on_foot() {
        let t = active_tracker();
        t.only_when_inside.store(false, Ordering::Relaxed);
        t.blacklist_npc_vehicle(SCOOTER);
        t.on_scooter_vehicle_prepared(SCOOTER, 10_000, Some(Handle::ZERO));
        t.on_scooter_vehicle_prepared(NEW_CAR, 10_020, Some(Handle::ZERO));

        assert!(t.should_intercept_scooter_exit(10_050));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            NEW_CAR
        );
    }

    #[test]
    fn option_3_off_warps_into_repaired_car_from_on_foot() {
        let t = active_tracker();
        t.auto_enter.store(false, Ordering::Relaxed);
        t.only_when_inside.store(false, Ordering::Relaxed);
        t.observe_player_vehicle(MY_CAR, 500);
        t.observe_player_vehicle(Handle::ZERO, 800);

        t.on_scooter_vehicle_prepared(SCOOTER, 5_000, Some(Handle::ZERO));
        t.blacklist_npc_vehicle(SCOOTER);
        let repair = t.on_scooter_vehicle_prepared(MY_CAR, 5_010, Some(Handle::ZERO));
        assert!(repair.is_repair);
        assert!(t.should_intercept_scooter_exit(5_050));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            MY_CAR
        );
    }

    #[test]
    fn repairing_previously_delivered_car_on_foot_respects_option_3() {
        let t = active_tracker();
        t.only_when_inside.store(false, Ordering::Relaxed);
        // Window 1: deliver NEW_CAR while on foot with Option 3 OFF -> Option 2 enters it.
        t.blacklist_npc_vehicle(SCOOTER);
        t.on_scooter_vehicle_prepared(SCOOTER, 1_000, Some(Handle::ZERO));
        let deliver = t.on_scooter_vehicle_prepared(NEW_CAR, 1_020, Some(Handle::ZERO));
        assert!(!deliver.is_repair);
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            NEW_CAR
        );

        // Window 2: enable Option 3 and call Scooter Bros on foot to repair NEW_CAR.
        t.only_when_inside.store(true, Ordering::Relaxed);
        t.on_scooter_vehicle_prepared(SCOOTER, 10_000, Some(Handle::ZERO));
        let repair = t.on_scooter_vehicle_prepared(NEW_CAR, 10_020, Some(Handle::ZERO));
        assert!(repair.is_repair);
        assert!(!t.should_intercept_scooter_exit(10_050));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            Handle::ZERO
        );
    }

    #[test]
    fn option_1_off_does_not_keep_player_in_repaired_car_even_with_option_2_on() {
        let t = active_tracker();
        t.stay_in_vehicle.store(false, Ordering::Relaxed);
        t.auto_enter.store(true, Ordering::Relaxed);
        t.observe_player_vehicle(MY_CAR, 500);

        t.on_scooter_vehicle_prepared(SCOOTER, 5_000, Some(MY_CAR));
        t.blacklist_npc_vehicle(SCOOTER);
        let repair = t.on_scooter_vehicle_prepared(MY_CAR, 5_010, Some(MY_CAR));
        assert!(repair.is_repair);
        assert!(!t.should_intercept_scooter_exit(5_050));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            Handle::ZERO
        );
    }

    #[test]
    fn auto_enters_newly_delivered_car_and_skips_blacklisted_scooter() {
        let t = active_tracker();
        t.only_when_inside.store(false, Ordering::Relaxed);
        t.blacklist_npc_vehicle(SCOOTER);
        t.on_scooter_vehicle_prepared(SCOOTER, 1_000, Some(Handle::ZERO));
        t.on_scooter_vehicle_prepared(NEW_CAR, 1_050, Some(Handle::ZERO));

        assert!(t.should_intercept_scooter_exit(2_000));
        let chosen = t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO);
        assert_eq!(chosen, NEW_CAR);
    }

    #[test]
    fn option_2_off_does_not_auto_enter_new_car_on_foot() {
        let t = active_tracker();
        t.auto_enter.store(false, Ordering::Relaxed);
        t.only_when_inside.store(true, Ordering::Relaxed);
        t.on_scooter_vehicle_prepared(NEW_CAR, 1_000, Some(Handle::ZERO));

        assert!(!t.should_intercept_scooter_exit(1_500));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            Handle::ZERO
        );
    }

    #[test]
    fn option_2_off_still_keeps_player_in_repaired_car() {
        let t = active_tracker();
        t.auto_enter.store(false, Ordering::Relaxed);
        t.on_scooter_vehicle_prepared(MY_CAR, 1_000, Some(MY_CAR));

        assert!(t.should_intercept_scooter_exit(1_500));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            MY_CAR
        );
    }

    #[test]
    fn skips_vehicle_driven_by_npc() {
        let t = active_tracker();
        t.only_when_inside.store(false, Ordering::Relaxed);
        t.on_scooter_vehicle_prepared(SCOOTER, 1_000, Some(Handle::ZERO));
        t.on_scooter_vehicle_prepared(NEW_CAR, 1_050, Some(Handle::ZERO));

        let chosen = t.choose_best_target_vehicle(
            PLAYER,
            |_| true,
            |veh| if veh == SCOOTER { NPC } else { Handle::ZERO },
        );
        assert_eq!(chosen, NEW_CAR);
    }

    #[test]
    fn npc_blacklist_ring_buffer_wraps_cleanly() {
        let t = active_tracker();
        for i in 1..=12u64 {
            t.blacklist_npc_vehicle(Handle { lo: i, hi: i });
        }
        assert!(!t.is_vehicle_blacklisted_as_npc(Handle { lo: 1, hi: 1 }));
        assert!(t.is_vehicle_blacklisted_as_npc(Handle { lo: 5, hi: 5 }));
        assert!(t.is_vehicle_blacklisted_as_npc(Handle { lo: 12, hi: 12 }));
    }

    #[test]
    fn repaired_current_car_takes_priority_over_other_candidates() {
        let t = active_tracker();
        t.on_scooter_vehicle_prepared(NEW_CAR, 1_000, Some(MY_CAR));
        t.on_scooter_vehicle_prepared(MY_CAR, 1_020, Some(MY_CAR));

        let chosen = t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO);
        assert_eq!(chosen, MY_CAR);
    }
}
