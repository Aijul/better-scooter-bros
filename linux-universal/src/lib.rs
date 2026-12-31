//! Universal standalone Linux x86-64 edition of Better Scooter Bros (`v0.8.1`).
//!
//! Zero launcher or ABI dependency: load via `LD_PRELOAD=/path/to/libbetter_scooter_bros_universal.so`
//! or any generic Linux `.so` loader. Automatically detects the mapped `1.0.2.1` title image in
//! `/proc/self/maps`, verifies all 8 native handler prologues, and installs self-contained inline
//! x86-64 detours with live `BetterScooterBros.ini` hot-reload and environment variable overrides.

mod config;
mod detour;

use std::ffi::c_void;
use std::fs::{self, OpenOptions};
use std::io::Write;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Mutex, OnceLock};
use std::time::{Duration, Instant, SystemTime};

use config::Config;
use detour::DetourArena;

// --- GTA VI 1.0.2.1 PE image fingerprint ---
const EXPECTED_IMAGE_SIZE: u32 = 0x0B06_D000; // 184995840
const EXPECTED_TIMESTAMP: u32 = 0x6AF7_83D4;

// --- Verified 1.0.2.1 hooked native handler RVAs & prologues ---
const RVA_SET_PETROL_LEVEL_FRACTION: usize = 0x04A9_0D90;
const RVA_SET_VEHICLE_HOTWIRED: usize = 0x02B7_9190;
const RVA_SET_VEHICLE_TYRE_FIXED: usize = 0x04A9_4CE0;
const RVA_SET_ENTITY_COORDS_NO_OFFSET: usize = 0x03C1_36D0;
const RVA_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED: usize = 0x03CD_7220;
const RVA_SET_PLAYER_CONTROL: usize = 0x0450_7D60;
const RVA_TASK_ENTER_VEHICLE: usize = 0x04BF_A020;
const RVA_TASK_VEH_DRIVE_TO_DEST: usize = 0x044C_9250;

const PROLOGUE_SUB_RSP_38: &[u8] = &[0x56, 0x57, 0x48, 0x83, 0xEC, 0x38];
const PROLOGUE_SUB_RSP_58: &[u8] = &[0x56, 0x57, 0x48, 0x83, 0xEC, 0x58];
const PROLOGUE_SUB_RSP_28: &[u8] = &[0x56, 0x57, 0x48, 0x83, 0xEC, 0x28];
const PROLOGUE_SUB_RSP_88: &[u8] = &[0x56, 0x57, 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00, 0x00];

// --- Verified 1.0.2.1 invoked native handler RVAs ---
const RVA_PLAYER_PED_ID: usize = 0x0450_4480;
const RVA_GET_VEHICLE_PED_IS_USING: usize = 0x04BF_5050;
const RVA_DOES_ENTITY_EXIST: usize = 0x03C0_7510;
const RVA_GET_PED_IN_VEHICLE_SEAT: usize = 0x04A8_5110;
const RVA_CLEAR_PED_TASKS: usize = 0x044B_D630;
const RVA_TASK_WARP_PED_INTO_VEHICLE: usize = 0x04BF_A240;

const SCOOTER_WINDOW_MS: u64 = 4_000;
const BASELINE_BUCKET_MS: u64 = 1_500;
const DRIVER_SEAT: u64 = (-1i64) as u64;
const MAX_CANDIDATES: usize = 4;
const BLACKLIST_SIZE: usize = 8;
const PREEXISTING_SIZE: usize = 16;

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

    fn apply_config(&self, cfg: &Config) {
        self.enabled.store(cfg.enabled, Ordering::Relaxed);
        self.stay_in_vehicle
            .store(cfg.stay_in_vehicle_during_repair, Ordering::Relaxed);
        self.only_when_inside
            .store(cfg.only_when_inside_vehicle, Ordering::Relaxed);
        self.auto_enter
            .store(cfg.auto_enter_vehicle_on_call, Ordering::Relaxed);
        self.debug_log.store(cfg.debug_log, Ordering::Relaxed);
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

    fn on_scooter_vehicle_prepared(
        &self,
        veh: Handle,
        now_ms: u64,
        cur_veh: Handle,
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
            let old_count = (self.cand_count.load(Ordering::Acquire) as usize).min(MAX_CANDIDATES);
            for i in 0..old_count {
                let prev_cand = self.cand[i].load();
                if prev_cand.valid() && !self.is_vehicle_blacklisted_as_npc(prev_cand) {
                    self.record_preexisting_vehicle(prev_cand);
                }
                self.cand_is_repair[i].store(false, Ordering::Release);
            }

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

        if auto_enter && new_delivered_veh.valid() {
            return new_delivered_veh;
        }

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

struct HotReloadState {
    ini_path: PathBuf,
    last_mtime: Option<SystemTime>,
    log_path: PathBuf,
}

static GAME_BASE: AtomicUsize = AtomicUsize::new(0);
static SHUTDOWN: AtomicBool = AtomicBool::new(false);
static IN_DETOUR_NATIVE: AtomicBool = AtomicBool::new(false);
static TRACKER: ScooterTracker = ScooterTracker::new();
static RUNTIME_FILES: OnceLock<Mutex<HotReloadState>> = OnceLock::new();
static ARENA: OnceLock<Mutex<DetourArena>> = OnceLock::new();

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

fn log_line(level: &str, msg: &str) {
    let Some(lock) = RUNTIME_FILES.get() else {
        return;
    };
    let Ok(state) = lock.try_lock() else {
        return;
    };
    if let Ok(mut f) = OpenOptions::new()
        .create(true)
        .append(true)
        .open(&state.log_path)
    {
        let _ = writeln!(f, "[{level}] {msg}");
    }
}

fn maybe_reload_ini() {
    let Some(lock) = RUNTIME_FILES.get() else {
        return;
    };
    let Ok(mut state) = lock.try_lock() else {
        return;
    };
    let mtime = fs::metadata(&state.ini_path)
        .ok()
        .and_then(|m| m.modified().ok());
    if mtime != state.last_mtime {
        state.last_mtime = mtime;
        if let Ok(text) = fs::read_to_string(&state.ini_path) {
            let mut cfg = Config::parse_ini(&text);
            cfg.apply_env_overrides();
            TRACKER.apply_config(&cfg);
            if let Ok(mut f) = OpenOptions::new()
                .create(true)
                .append(true)
                .open(&state.log_path)
            {
                let _ = writeln!(
                    f,
                    "[INFO] Reloaded {} (enabled={}, stay={}, autoEnter={}, onlyWhenInside={})",
                    state.ini_path.display(),
                    cfg.enabled,
                    cfg.stay_in_vehicle_during_repair,
                    cfg.auto_enter_vehicle_on_call,
                    cfg.only_when_inside_vehicle,
                );
            }
        }
    }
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
    let base = GAME_BASE.load(Ordering::Acquire);
    if base == 0 {
        return None;
    }
    Some(unsafe { std::mem::transmute::<usize, GameNativeHandlerFn>(base + rva) })
}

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

fn handle_scooter_prep(veh: Handle, source: &'static str) {
    maybe_reload_ini();
    let now = now_ms();
    let cur_veh = if let Some(_guard) = ReentrancyGuard::try_enter() {
        let ped = direct_player_ped_id();
        if ped.valid() {
            TRACKER.observe_player_ped(ped, now);
            let cur = direct_get_vehicle_ped_is_using(ped);
            TRACKER.observe_player_vehicle(cur, now);
            cur
        } else {
            Handle::ZERO
        }
    } else {
        Handle::ZERO
    };

    let outcome = TRACKER.on_scooter_vehicle_prepared(veh, now, cur_veh);
    if outcome.opened_new_window
        || outcome.became_repair
        || TRACKER.debug_log.load(Ordering::Relaxed)
    {
        let prev = TRACKER.veh_before_scooter.load();
        let last = TRACKER.last_veh_before_scooter.load();
        log_line(
            "INFO",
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

extern "win64" fn detour_set_petrol(ctx: *mut GameNativeCallCtx) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        if !ctx.is_null() {
            let c = unsafe { &*ctx };
            if !c.args.is_null() && c.arg_count >= 2 {
                let args = unsafe { std::slice::from_raw_parts(c.args, c.arg_count as usize) };
                handle_scooter_prep(Handle::from_cells([args[0], args[1]]), "petrol");
            }
        }
    }));
    unsafe { call_original(&ORIG_SET_PETROL, ctx) };
}

extern "win64" fn detour_set_hotwired(ctx: *mut GameNativeCallCtx) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        if !ctx.is_null() {
            let c = unsafe { &*ctx };
            if !c.args.is_null() && c.arg_count >= 3 {
                let args = unsafe { std::slice::from_raw_parts(c.args, c.arg_count as usize) };
                if args[2] == 0 {
                    handle_scooter_prep(Handle::from_cells([args[0], args[1]]), "hotwire");
                }
            }
        }
    }));
    unsafe { call_original(&ORIG_SET_HOTWIRED, ctx) };
}

extern "win64" fn detour_set_tyre_fixed(ctx: *mut GameNativeCallCtx) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        if !ctx.is_null() {
            let c = unsafe { &*ctx };
            if !c.args.is_null() && c.arg_count >= 2 {
                let args = unsafe { std::slice::from_raw_parts(c.args, c.arg_count as usize) };
                handle_scooter_prep(Handle::from_cells([args[0], args[1]]), "tyre");
            }
        }
    }));
    unsafe { call_original(&ORIG_SET_TYRE_FIXED, ctx) };
}

extern "win64" fn detour_task_enter_veh(ctx: *mut GameNativeCallCtx) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        if !ctx.is_null() {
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

extern "win64" fn detour_task_veh_drive(ctx: *mut GameNativeCallCtx) {
    let _ = catch_unwind(AssertUnwindSafe(|| {
        if !ctx.is_null() {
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

fn should_block_player_teleport(ctx: *mut GameNativeCallCtx, label: &str) -> bool {
    if ctx.is_null() {
        return false;
    }
    let c = unsafe { &*ctx };
    if c.args.is_null() || c.arg_count < 2 {
        return false;
    }
    let args = unsafe { std::slice::from_raw_parts(c.args, c.arg_count as usize) };
    let entity = Handle::from_cells([args[0], args[1]]);
    if TRACKER.matches_player_ped(entity) && TRACKER.should_intercept_scooter_exit(now_ms()) {
        if TRACKER.debug_log.load(Ordering::Relaxed) {
            log_line("DEBUG", &format!("Blocked Scooter Bros {label} on player"));
        }
        return true;
    }
    false
}

extern "win64" fn detour_set_coords(ctx: *mut GameNativeCallCtx) {
    let blocked = catch_unwind(AssertUnwindSafe(|| {
        should_block_player_teleport(ctx, "SET_ENTITY_COORDS_NO_OFFSET")
    }))
    .unwrap_or(false);
    if blocked {
        return;
    }
    unsafe { call_original(&ORIG_SET_COORDS, ctx) };
}

extern "win64" fn detour_set_coords_deferred(ctx: *mut GameNativeCallCtx) {
    let blocked = catch_unwind(AssertUnwindSafe(|| {
        should_block_player_teleport(ctx, "_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED")
    }))
    .unwrap_or(false);
    if blocked {
        return;
    }
    unsafe { call_original(&ORIG_SET_COORDS_DEFERRED, ctx) };
}

extern "win64" fn detour_set_player_control(ctx: *mut GameNativeCallCtx) {
    unsafe { call_original(&ORIG_SET_PLAYER_CONTROL, ctx) };

    let _ = catch_unwind(AssertUnwindSafe(|| {
        if ctx.is_null() {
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
            log_line(
                "INFO",
                &format!(
                    "Placed player into Scooter Bros vehicle hi={:#018X} (stay={}, autoEnter={})",
                    target.hi,
                    TRACKER.stay_in_vehicle.load(Ordering::Relaxed),
                    TRACKER.auto_enter.load(Ordering::Relaxed),
                ),
            );
        }
    }));
}

fn install_all_hooks(base: usize) -> Result<(), String> {
    let hooks: [(
        &str,
        usize,
        &[u8],
        GameNativeHandlerFn,
        &'static AtomicUsize,
    ); 8] = [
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

    let mut arena = DetourArena::new(base, base + EXPECTED_IMAGE_SIZE as usize)
        .ok_or_else(|| "could not allocate near-code detour page within rel32 reach".to_owned())?;

    let mut patches = Vec::with_capacity(hooks.len());
    for (name, rva, expected, detour_fn, orig_slot) in hooks {
        let target = base + rva;
        let relay = arena
            .stage(target, expected, detour_fn as *const () as usize, orig_slot)
            .map_err(|e| format!("{name}: {e}"))?;
        patches.push((target, expected, relay));
    }

    arena.seal_and_activate(&patches)?;
    let _ = ARENA.set(Mutex::new(arena));
    Ok(())
}

fn init_worker() {
    // Wait up to 120s for any Linux runner to map the 1.0.2.1 PE image into process memory.
    // Crucially, do NOT create logs or config files until the title image is actually found,
    // so LD_PRELOAD into wrapper shell processes stays completely silent.
    let mut found_base = None;
    for _ in 0..480 {
        if SHUTDOWN.load(Ordering::Acquire) {
            return;
        }
        if let Some(base) = detour::find_pe_image_base(EXPECTED_TIMESTAMP, EXPECTED_IMAGE_SIZE) {
            found_base = Some(base);
            break;
        }
        std::thread::sleep(Duration::from_millis(250));
    }

    let Some(base) = found_base else {
        return;
    };

    let module_dir = detour::self_module_dir(init_worker as *const () as *const c_void);
    let ini_path = config::resolve_ini_path(module_dir.as_deref());
    let log_path = ini_path
        .parent()
        .unwrap_or_else(|| std::path::Path::new("."))
        .join("BetterScooterBros.log");

    let (cfg, mtime) = Config::load_or_create(&ini_path);
    let _ = RUNTIME_FILES.set(Mutex::new(HotReloadState {
        ini_path: ini_path.clone(),
        last_mtime: mtime,
        log_path,
    }));

    log_line(
        "INFO",
        &format!(
            "Better Scooter Bros v0.8.1 (Universal Linux) matched 1.0.2.1 image at base={base:#x} (ini={})",
            ini_path.display()
        ),
    );

    TRACKER.apply_config(&cfg);
    if !cfg.enabled {
        log_line("INFO", "Mod is disabled in BetterScooterBros.ini.");
        return;
    }

    GAME_BASE.store(base, Ordering::Release);
    match install_all_hooks(base) {
        Ok(()) => {
            TRACKER.active.store(true, Ordering::Release);
            log_line(
                "INFO",
                &format!(
                    "Better Scooter Bros v0.8.1 (Universal Linux) active (stay={}, autoEnter={}, onlyWhenInside={})",
                    cfg.stay_in_vehicle_during_repair,
                    cfg.auto_enter_vehicle_on_call,
                    cfg.only_when_inside_vehicle,
                ),
            );
        }
        Err(err) => {
            log_line("ERROR", &format!("Failed to install hooks: {err}"));
        }
    }
}

extern "C" fn on_load() {
    let _ = catch_unwind(|| {
        let _ = std::thread::Builder::new()
            .name("bsb-init".to_owned())
            .spawn(init_worker);
    });
}

extern "C" fn on_unload() {
    let _ = catch_unwind(|| {
        SHUTDOWN.store(true, Ordering::Release);
        TRACKER.active.store(false, Ordering::Release);
        if let Some(lock) = ARENA.get()
            && let Ok(mut arena) = lock.lock()
        {
            arena.restore_all();
        }
        log_line(
            "INFO",
            "Better Scooter Bros (Universal Linux) shut down cleanly.",
        );
    });
}

#[used]
#[unsafe(link_section = ".init_array")]
static INIT_CTOR: extern "C" fn() = on_load;

#[used]
#[unsafe(link_section = ".fini_array")]
static FINI_DTOR: extern "C" fn() = on_unload;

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
        let outcome = t.on_scooter_vehicle_prepared(MY_CAR, 1_000, MY_CAR);
        assert!(outcome.opened_new_window);
        assert!(outcome.is_repair);
        assert!(t.should_intercept_scooter_exit(1_500));
        assert!(!t.should_intercept_scooter_exit(5_500));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            MY_CAR
        );
    }

    #[test]
    fn option_3_on_keeps_player_outside_when_fixing_from_on_foot() {
        let t = active_tracker();
        t.observe_player_vehicle(MY_CAR, 500);
        t.on_scooter_vehicle_prepared(SCOOTER, 5_000, Handle::ZERO);
        t.blacklist_npc_vehicle(SCOOTER);
        let repair = t.on_scooter_vehicle_prepared(MY_CAR, 5_010, Handle::ZERO);
        assert!(repair.is_repair);
        assert!(!t.should_intercept_scooter_exit(5_050));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            Handle::ZERO
        );
    }

    #[test]
    fn option_3_on_keeps_player_outside_via_seq_baseline_without_tick() {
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
        t.observe_world_handle(ambient_npc_veh, 3_500);
        t.observe_world_handle(ambient_npc_veh, 5_500);

        t.on_scooter_vehicle_prepared(repair_scooter, 10_000, Handle::ZERO);
        t.blacklist_npc_vehicle(repair_scooter);
        let repair = t.on_scooter_vehicle_prepared(existing_car, 10_010, Handle::ZERO);
        assert!(repair.is_repair);
        assert!(!t.should_intercept_scooter_exit(10_050));
        assert_eq!(
            t.choose_best_target_vehicle(real_player, |_| true, |_| Handle::ZERO),
            Handle::ZERO
        );
    }

    #[test]
    fn option_3_off_warps_into_repaired_car_from_on_foot() {
        let t = active_tracker();
        t.auto_enter.store(false, Ordering::Relaxed);
        t.only_when_inside.store(false, Ordering::Relaxed);
        t.observe_player_vehicle(MY_CAR, 500);

        t.on_scooter_vehicle_prepared(SCOOTER, 5_000, Handle::ZERO);
        t.blacklist_npc_vehicle(SCOOTER);
        let repair = t.on_scooter_vehicle_prepared(MY_CAR, 5_010, Handle::ZERO);
        assert!(repair.is_repair);
        assert!(t.should_intercept_scooter_exit(5_050));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            MY_CAR
        );
    }

    #[test]
    fn auto_enters_new_car_and_skips_npc_scooter() {
        let t = active_tracker();
        t.only_when_inside.store(false, Ordering::Relaxed);
        t.blacklist_npc_vehicle(SCOOTER);
        t.on_scooter_vehicle_prepared(SCOOTER, 1_000, Handle::ZERO);
        t.on_scooter_vehicle_prepared(NEW_CAR, 1_050, Handle::ZERO);
        assert_eq!(
            t.choose_best_target_vehicle(
                PLAYER,
                |_| true,
                |v| if v == SCOOTER { NPC } else { Handle::ZERO }
            ),
            NEW_CAR
        );
    }

    #[test]
    fn option_3_on_keeps_player_on_foot_for_delivered_car_too() {
        let t = active_tracker();
        t.blacklist_npc_vehicle(SCOOTER);
        t.on_scooter_vehicle_prepared(SCOOTER, 1_000, Handle::ZERO);
        t.on_scooter_vehicle_prepared(NEW_CAR, 1_050, Handle::ZERO);
        assert!(!t.should_intercept_scooter_exit(1_500));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            Handle::ZERO
        );
    }

    #[test]
    fn option_2_off_only_keeps_repaired_car() {
        let t = active_tracker();
        t.auto_enter.store(false, Ordering::Relaxed);
        t.on_scooter_vehicle_prepared(NEW_CAR, 1_000, Handle::ZERO);
        assert!(!t.should_intercept_scooter_exit(1_500));
        assert_eq!(
            t.choose_best_target_vehicle(PLAYER, |_| true, |_| Handle::ZERO),
            Handle::ZERO
        );
    }
}
