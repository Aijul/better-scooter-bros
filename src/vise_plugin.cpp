#include <Windows.h>

#include <vise.hpp>
#include <vise_game.hpp>
#include <vise_natives.hpp>
#include <vise_story.hpp>

#include "config.hpp"
#include "logger.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>

namespace {

// Verified 1.0.2.1 RVAs (from live scooter_trace.log + natives.1.0.2.1.json).
constexpr uint64_t kRvaSetPetrolLevelFraction = 0x04A90D90ULL;          // VEHICLE::_SET_PETROL_LEVEL_FRACTION
constexpr uint64_t kRvaSetVehicleHotwired = 0x02B79190ULL;              // VEHICLE::SET_VEHICLE_NEEDS_TO_BE_HOTWIRED
constexpr uint64_t kRvaSetVehicleTyreFixed = 0x04A94CE0ULL;             // VEHICLE::SET_VEHICLE_TYRE_FIXED
constexpr uint64_t kRvaSetEntityCoordsNoOffset = 0x03C136D0ULL;         // ENTITY::SET_ENTITY_COORDS_NO_OFFSET
constexpr uint64_t kRvaSetEntityCoordsNoOffsetDeferred = 0x03CD7220ULL; // ENTITY::_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED
constexpr uint64_t kRvaSetPlayerControl = 0x04507D60ULL;                // PLAYER::SET_PLAYER_CONTROL
constexpr uint64_t kRvaTaskEnterVehicle = 0x04BFA020ULL;                // TASK::TASK_ENTER_VEHICLE (NPC scooter blacklist)
constexpr uint64_t kRvaTaskVehDriveToDest = 0x044C9250ULL;              // TASK::TASK_VEHICLE_DRIVE_TO_DESTINATION (NPC scooter blacklist)

struct GameNativeCallCtx {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
    int32_t reserved;
};

using GameNativeHandlerFn = void(GameNativeCallCtx*);

constexpr uint64_t kScooterWindowMs = 4000ULL;
constexpr uint64_t kBaselineBucketMs = 1500ULL;
constexpr std::size_t kMaxCandidates = 4;
constexpr std::size_t kBlacklistSize = 8;
constexpr std::size_t kPreexistingSize = 16;

vise::Host g_host(nullptr);
vise_handle_t g_tickHandle{};
std::array<vise_handle_t, 8> g_hookHandles{};
std::filesystem::path g_pluginsDir;

GameNativeHandlerFn* g_origSetPetrolLevelFraction = nullptr;
GameNativeHandlerFn* g_origSetVehicleHotwired = nullptr;
GameNativeHandlerFn* g_origSetVehicleTyreFixed = nullptr;
GameNativeHandlerFn* g_origSetEntityCoordsNoOffset = nullptr;
GameNativeHandlerFn* g_origSetEntityCoordsNoOffsetDeferred = nullptr;
GameNativeHandlerFn* g_origSetPlayerControl = nullptr;
GameNativeHandlerFn* g_origTaskEnterVehicle = nullptr;
GameNativeHandlerFn* g_origTaskVehDriveToDest = nullptr;

// Lock-free config & player state.
std::atomic<bool> g_pluginActive{false};
std::atomic<bool> g_stayInVehicleEnabled{true};
std::atomic<bool> g_onlyWhenInsideVehicle{true};
std::atomic<bool> g_autoEnterEnabled{false};
std::atomic<bool> g_debugLogEnabled{false};
std::atomic<bool> g_isMissionActive{false};

std::atomic<uint64_t> g_playerPedLo{0};
std::atomic<uint64_t> g_playerPedHi{0};
std::atomic<uint64_t> g_playerVehLo{0};
std::atomic<uint64_t> g_playerVehHi{0};
std::atomic<uint64_t> g_lastPlayerVehLo{0};
std::atomic<uint64_t> g_lastPlayerVehHi{0};

// Snapshot of the player's vehicle before Scooter Bros triggered, plus prepared candidates.
std::atomic<uint64_t> g_vehBeforeScooterLo{0};
std::atomic<uint64_t> g_vehBeforeScooterHi{0};
std::atomic<uint64_t> g_lastVehBeforeScooterLo{0};
std::atomic<uint64_t> g_lastVehBeforeScooterHi{0};
std::atomic<bool> g_wasInVehicleAtScooter{false};
std::atomic<uint64_t> g_scooterWindowUntilMs{0};
std::atomic<bool> g_windowIsRepair{false};

std::array<std::atomic<uint64_t>, kMaxCandidates> g_candLo{};
std::array<std::atomic<uint64_t>, kMaxCandidates> g_candHi{};
std::array<std::atomic<bool>, kMaxCandidates> g_candIsRepair{};
std::atomic<uint32_t> g_candCount{0};

// Ring buffer of NPC-owned vehicles (e.g. Scooter Bros' own scooter) that the player must NEVER be warped onto.
std::array<std::atomic<uint64_t>, kBlacklistSize> g_npcVehLo{};
std::array<std::atomic<uint64_t>, kBlacklistSize> g_npcVehHi{};
std::atomic<uint32_t> g_npcVehWriteIdx{0};

// Ring buffer of vehicles known to have existed before the current Scooter Bros window.
std::array<std::atomic<uint64_t>, kPreexistingSize> g_preexistingVehLo{};
std::array<std::atomic<uint64_t>, kPreexistingSize> g_preexistingVehHi{};
std::atomic<uint32_t> g_preexistingWriteIdx{0};

// 1.5s-3.0s lagged high-water mark of the 32-bit creation counter in entity handle `hi`.
std::atomic<uint32_t> g_seqHandleTag{0};
std::atomic<uint64_t> g_seqBucketStartMs{0};
std::atomic<uint32_t> g_seqCurrentMax{0};
std::atomic<uint32_t> g_seqStagedMax{0};
std::atomic<uint32_t> g_seqLaggedBaseline{0};
std::atomic<uint32_t> g_windowBaselineSeq{0};

std::atomic<bool> g_pendingSeatConfirm{false};
std::atomic<uint32_t> g_blockedTeleportCount{0};

double g_missionPollAccum = 0.0;
double g_seatConfirmElapsed = 0.0;
bool g_loggedWarpThisSession = false;

std::filesystem::path ResolvePluginsDirectory() {
    std::error_code ec;
    const auto cwdPlugins = std::filesystem::current_path(ec) / "plugins";
    if (!ec && std::filesystem::exists(cwdPlugins, ec) && std::filesystem::is_directory(cwdPlugins, ec)) {
        return cwdPlugins;
    }

    HMODULE selfModule = nullptr;
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(&ResolvePluginsDirectory),
            &selfModule)) {
        char modulePath[MAX_PATH]{};
        if (GetModuleFileNameA(selfModule, modulePath, MAX_PATH) > 0) {
            return std::filesystem::path(modulePath).parent_path();
        }
    }
    return std::filesystem::current_path(ec);
}

std::string FormatHex64(uint64_t value) {
    std::ostringstream oss;
    oss << "0x" << std::uppercase << std::hex << std::setw(16) << std::setfill('0') << value;
    return oss.str();
}

constexpr uint32_t HandleTag(uint64_t hi) noexcept {
    return static_cast<uint32_t>(hi >> 48);
}

constexpr uint32_t HandleSeq(uint64_t hi) noexcept {
    return static_cast<uint32_t>(hi & 0xFFFFFFFFULL);
}

constexpr bool SeqGt(uint32_t a, uint32_t b) noexcept {
    return b == 0u || static_cast<int32_t>(a - b) > 0;
}

constexpr bool SeqLe(uint32_t a, uint32_t b) noexcept {
    return b != 0u && static_cast<int32_t>(a - b) <= 0;
}

bool MatchesPlayerPed(uint64_t lo, uint64_t hi) noexcept {
    const uint64_t pLo = g_playerPedLo.load(std::memory_order_acquire);
    const uint64_t pHi = g_playerPedHi.load(std::memory_order_acquire);
    return (pLo != 0 || pHi != 0) && lo == pLo && hi == pHi;
}

bool IsPreexistingVehicle(uint64_t vehLo, uint64_t vehHi) noexcept {
    if (vehLo == 0 && vehHi == 0) return false;
    for (std::size_t i = 0; i < kPreexistingSize; ++i) {
        if (g_preexistingVehLo[i].load(std::memory_order_acquire) == vehLo &&
            g_preexistingVehHi[i].load(std::memory_order_acquire) == vehHi) {
            return true;
        }
    }
    return false;
}

void RecordPreexistingVehicle(uint64_t vehLo, uint64_t vehHi) noexcept {
    if ((vehLo == 0 && vehHi == 0) || IsPreexistingVehicle(vehLo, vehHi)) return;
    const uint32_t slot = g_preexistingWriteIdx.fetch_add(1, std::memory_order_acq_rel) % kPreexistingSize;
    g_preexistingVehLo[slot].store(vehLo, std::memory_order_release);
    g_preexistingVehHi[slot].store(vehHi, std::memory_order_release);
}

void ObserveWorldHandle(uint64_t lo, uint64_t hi, uint64_t now) noexcept {
    if (lo == 0 && hi == 0) return;
    const uint32_t tag = g_seqHandleTag.load(std::memory_order_acquire);
    if (tag == 0u || HandleTag(hi) != tag) return;
    const uint32_t seq = HandleSeq(hi);
    if (seq == 0u) return;
    if (now <= g_scooterWindowUntilMs.load(std::memory_order_acquire)) return;

    uint32_t cur = g_seqCurrentMax.load(std::memory_order_acquire);
    while (SeqGt(seq, cur)) {
        if (g_seqCurrentMax.compare_exchange_weak(cur, seq, std::memory_order_acq_rel, std::memory_order_acquire)) {
            break;
        }
    }

    uint64_t start = g_seqBucketStartMs.load(std::memory_order_acquire);
    if (start == 0ULL) {
        uint64_t expected = 0ULL;
        g_seqBucketStartMs.compare_exchange_strong(expected, now, std::memory_order_acq_rel, std::memory_order_acquire);
        return;
    }

    if (now >= start && (now - start) >= kBaselineBucketMs) {
        if (g_seqBucketStartMs.compare_exchange_strong(start, now, std::memory_order_acq_rel, std::memory_order_acquire)) {
            const uint32_t staged = g_seqStagedMax.load(std::memory_order_acquire);
            if (staged != 0u) {
                g_seqLaggedBaseline.store(staged, std::memory_order_release);
            }
            const uint32_t latest = g_seqCurrentMax.load(std::memory_order_acquire);
            if (latest != 0u) {
                g_seqStagedMax.store(latest, std::memory_order_release);
            }
        }
    }
}

void ObservePlayerPed(uint64_t lo, uint64_t hi, uint64_t now) noexcept {
    if (lo == 0 && hi == 0) return;
    g_playerPedLo.store(lo, std::memory_order_release);
    g_playerPedHi.store(hi, std::memory_order_release);
    const uint32_t tag = HandleTag(hi);
    if (tag != 0u) {
        uint32_t expected = 0u;
        g_seqHandleTag.compare_exchange_strong(expected, tag, std::memory_order_acq_rel, std::memory_order_acquire);
    }
    ObserveWorldHandle(lo, hi, now);
}

void ObservePlayerVehicle(uint64_t lo, uint64_t hi, uint64_t now) noexcept {
    g_playerVehLo.store(lo, std::memory_order_release);
    g_playerVehHi.store(hi, std::memory_order_release);
    if (lo != 0 || hi != 0) {
        g_lastPlayerVehLo.store(lo, std::memory_order_release);
        g_lastPlayerVehHi.store(hi, std::memory_order_release);
        if (now > g_scooterWindowUntilMs.load(std::memory_order_acquire)) {
            RecordPreexistingVehicle(lo, hi);
        }
        ObserveWorldHandle(lo, hi, now);
    }
}

void BlacklistNpcVehicle(uint64_t vehLo, uint64_t vehHi) noexcept {
    if (vehLo == 0 && vehHi == 0) return;
    const uint32_t slot = g_npcVehWriteIdx.fetch_add(1, std::memory_order_acq_rel) % kBlacklistSize;
    g_npcVehLo[slot].store(vehLo, std::memory_order_release);
    g_npcVehHi[slot].store(vehHi, std::memory_order_release);

    const uint32_t count = g_candCount.load(std::memory_order_acquire);
    bool anyRepair = false;
    bool matchedCand = false;
    for (uint32_t i = 0; i < count && i < kMaxCandidates; ++i) {
        if (g_candLo[i].load(std::memory_order_acquire) == vehLo &&
            g_candHi[i].load(std::memory_order_acquire) == vehHi) {
            g_candIsRepair[i].store(false, std::memory_order_release);
            matchedCand = true;
        }
        if (g_candIsRepair[i].load(std::memory_order_acquire)) {
            anyRepair = true;
        }
    }
    if (matchedCand) {
        g_windowIsRepair.store(anyRepair, std::memory_order_release);
    }
}

bool IsVehicleBlacklistedAsNpc(uint64_t vehLo, uint64_t vehHi) noexcept {
    for (std::size_t i = 0; i < kBlacklistSize; ++i) {
        if (g_npcVehLo[i].load(std::memory_order_acquire) == vehLo &&
            g_npcVehHi[i].load(std::memory_order_acquire) == vehHi) {
            return true;
        }
    }
    return false;
}

bool IsExistingRepairCandidate(uint64_t vehLo, uint64_t vehHi) noexcept {
    if (vehLo == 0 && vehHi == 0) return false;
    const uint64_t prevLo = g_vehBeforeScooterLo.load(std::memory_order_acquire);
    const uint64_t prevHi = g_vehBeforeScooterHi.load(std::memory_order_acquire);
    if ((prevLo != 0 || prevHi != 0) && vehLo == prevLo && vehHi == prevHi) {
        return true;
    }
    const uint64_t lastLo = g_lastVehBeforeScooterLo.load(std::memory_order_acquire);
    const uint64_t lastHi = g_lastVehBeforeScooterHi.load(std::memory_order_acquire);
    if ((lastLo != 0 || lastHi != 0) && vehLo == lastLo && vehHi == lastHi) {
        return true;
    }
    if (IsPreexistingVehicle(vehLo, vehHi)) {
        return true;
    }
    const uint32_t tag = g_seqHandleTag.load(std::memory_order_acquire);
    const uint32_t baseline = g_windowBaselineSeq.load(std::memory_order_acquire);
    if (tag != 0u && baseline != 0u && HandleTag(vehHi) == tag) {
        return SeqLe(HandleSeq(vehHi), baseline);
    }
    return false;
}

bool ShouldInterceptScooterExit() noexcept {
    if (!g_pluginActive.load(std::memory_order_acquire)) return false;
    if (g_isMissionActive.load(std::memory_order_relaxed)) return false;
    if (GetTickCount64() > g_scooterWindowUntilMs.load(std::memory_order_acquire)) return false;

    // Option 3: When enabled, never intercept or warp if the player was on foot
    // when calling Scooter Bros (applies to both repairs and vehicle deliveries).
    if (g_onlyWhenInsideVehicle.load(std::memory_order_relaxed) &&
        !g_wasInVehicleAtScooter.load(std::memory_order_acquire)) {
        return false;
    }

    const bool stayInCar = g_stayInVehicleEnabled.load(std::memory_order_relaxed);
    if (g_windowIsRepair.load(std::memory_order_acquire)) {
        return stayInCar;
    }

    return stayInCar || g_autoEnterEnabled.load(std::memory_order_relaxed);
}

void OnScooterVehiclePrepared(uint64_t vehLo, uint64_t vehHi) noexcept {
    if (!g_pluginActive.load(std::memory_order_acquire)) return;
    if (g_isMissionActive.load(std::memory_order_relaxed)) return;
    if (vehLo == 0 && vehHi == 0) return;

    const uint64_t now = GetTickCount64();
    const uint64_t prevUntil = g_scooterWindowUntilMs.load(std::memory_order_acquire);

    if (now > prevUntil) {
        const uint32_t oldCount = g_candCount.load(std::memory_order_acquire);
        for (uint32_t i = 0; i < oldCount && i < kMaxCandidates; ++i) {
            const uint64_t oldLo = g_candLo[i].load(std::memory_order_acquire);
            const uint64_t oldHi = g_candHi[i].load(std::memory_order_acquire);
            if ((oldLo != 0 || oldHi != 0) && !IsVehicleBlacklistedAsNpc(oldLo, oldHi)) {
                RecordPreexistingVehicle(oldLo, oldHi);
            }
            g_candIsRepair[i].store(false, std::memory_order_release);
        }

        const uint64_t pVehLo = g_playerVehLo.load(std::memory_order_acquire);
        const uint64_t pVehHi = g_playerVehHi.load(std::memory_order_acquire);
        const bool inVeh = (pVehLo != 0 || pVehHi != 0);
        const uint64_t lastLo = inVeh ? pVehLo : g_lastPlayerVehLo.load(std::memory_order_acquire);
        const uint64_t lastHi = inVeh ? pVehHi : g_lastPlayerVehHi.load(std::memory_order_acquire);
        g_vehBeforeScooterLo.store(pVehLo, std::memory_order_release);
        g_vehBeforeScooterHi.store(pVehHi, std::memory_order_release);
        g_lastVehBeforeScooterLo.store(lastLo, std::memory_order_release);
        g_lastVehBeforeScooterHi.store(lastHi, std::memory_order_release);
        g_wasInVehicleAtScooter.store(inVeh, std::memory_order_release);
        g_windowBaselineSeq.store(g_seqLaggedBaseline.load(std::memory_order_acquire), std::memory_order_release);
        g_windowIsRepair.store(false, std::memory_order_release);
        g_candCount.store(0, std::memory_order_release);
    }

    const bool isRepair = !IsVehicleBlacklistedAsNpc(vehLo, vehHi) && IsExistingRepairCandidate(vehLo, vehHi);

    const uint32_t count = g_candCount.load(std::memory_order_acquire);
    bool found = false;
    for (uint32_t i = 0; i < count && i < kMaxCandidates; ++i) {
        if (g_candLo[i].load(std::memory_order_acquire) == vehLo &&
            g_candHi[i].load(std::memory_order_acquire) == vehHi) {
            if (isRepair) {
                g_candIsRepair[i].store(true, std::memory_order_release);
            }
            found = true;
            break;
        }
    }

    if (!found && count < kMaxCandidates) {
        g_candLo[count].store(vehLo, std::memory_order_release);
        g_candHi[count].store(vehHi, std::memory_order_release);
        g_candIsRepair[count].store(isRepair, std::memory_order_release);
        g_candCount.store(count + 1, std::memory_order_release);
    }

    g_scooterWindowUntilMs.store(now + kScooterWindowMs, std::memory_order_release);

    if (isRepair) {
        g_windowIsRepair.store(true, std::memory_order_release);
        if (!ShouldInterceptScooterExit()) {
            g_pendingSeatConfirm.store(false, std::memory_order_release);
        }
    }
}

// --- Read-only Scooter Bros player-vehicle prep hooks (never fired on Scooter Bros' own scooter) ---

void DetourSetPetrolLevelFraction(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2) {
        OnScooterVehiclePrepared(ctx->args[0], ctx->args[1]);
    }
    if (g_origSetPetrolLevelFraction) g_origSetPetrolLevelFraction(ctx);
}

void DetourSetVehicleHotwired(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 3 && ctx->args[2] == 0) {
        OnScooterVehiclePrepared(ctx->args[0], ctx->args[1]);
    }
    if (g_origSetVehicleHotwired) g_origSetVehicleHotwired(ctx);
}

void DetourSetVehicleTyreFixed(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2) {
        OnScooterVehiclePrepared(ctx->args[0], ctx->args[1]);
    }
    if (g_origSetVehicleTyreFixed) g_origSetVehicleTyreFixed(ctx);
}

// --- NPC scooter blacklist hooks ---

void DetourTaskEnterVehicle(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 4) {
        const uint64_t now = GetTickCount64();
        if (MatchesPlayerPed(ctx->args[0], ctx->args[1])) {
            ObservePlayerVehicle(ctx->args[2], ctx->args[3], now);
        } else {
            ObserveWorldHandle(ctx->args[0], ctx->args[1], now);
            ObserveWorldHandle(ctx->args[2], ctx->args[3], now);
            BlacklistNpcVehicle(ctx->args[2], ctx->args[3]);
        }
    }
    if (g_origTaskEnterVehicle) g_origTaskEnterVehicle(ctx);
}

void DetourTaskVehDriveToDest(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 4 && !MatchesPlayerPed(ctx->args[0], ctx->args[1])) {
        const uint64_t now = GetTickCount64();
        ObserveWorldHandle(ctx->args[0], ctx->args[1], now);
        ObserveWorldHandle(ctx->args[2], ctx->args[3], now);
        BlacklistNpcVehicle(ctx->args[2], ctx->args[3]);
    }
    if (g_origTaskVehDriveToDest) g_origTaskVehDriveToDest(ctx);
}

// --- Forced-exit teleport blockers ---

void DetourSetEntityCoordsNoOffset(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2 &&
        MatchesPlayerPed(ctx->args[0], ctx->args[1]) &&
        ShouldInterceptScooterExit()) {
        g_blockedTeleportCount.fetch_add(1, std::memory_order_relaxed);
        g_pendingSeatConfirm.store(true, std::memory_order_release);
        return;
    }
    if (g_origSetEntityCoordsNoOffset) g_origSetEntityCoordsNoOffset(ctx);
}

void DetourSetEntityCoordsNoOffsetDeferred(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2 &&
        MatchesPlayerPed(ctx->args[0], ctx->args[1]) &&
        ShouldInterceptScooterExit()) {
        g_blockedTeleportCount.fetch_add(1, std::memory_order_relaxed);
        g_pendingSeatConfirm.store(true, std::memory_order_release);
        return;
    }
    if (g_origSetEntityCoordsNoOffsetDeferred) g_origSetEntityCoordsNoOffsetDeferred(ctx);
}

// --- Control-restore trigger ---

void DetourSetPlayerControl(GameNativeCallCtx* ctx) {
    if (g_origSetPlayerControl) g_origSetPlayerControl(ctx);

    if (ctx && ctx->args && ctx->arg_count >= 2 && (ctx->args[1] & 1ULL) != 0 &&
        ShouldInterceptScooterExit()) {
        g_pendingSeatConfirm.store(true, std::memory_order_release);
    }
}

bool IsVehicleFreeOfNpcDriver(vise::game::NativeInvoker inv, vise::NativeHandle vehHandle, vise::NativeHandle playerPed) {
    if (IsVehicleBlacklistedAsNpc(vehHandle.lo, vehHandle.hi)) {
        return false;
    }
    const auto driver = inv.call<vise::NativeHandle>(vise::natives::VEHICLE::GET_PED_IN_VEHICLE_SEAT, vehHandle, -1);
    return !driver.valid() || driver == playerPed;
}

vise::NativeHandle ChooseBestTargetVehicle(vise::game::NativeInvoker inv, vise::NativeHandle playerPed) {
    const vise::NativeHandle prevVeh{
        g_vehBeforeScooterLo.load(std::memory_order_acquire),
        g_vehBeforeScooterHi.load(std::memory_order_acquire)
    };
    const bool autoEnter = g_autoEnterEnabled.load(std::memory_order_relaxed);
    const bool stayInCar = g_stayInVehicleEnabled.load(std::memory_order_relaxed);
    const bool onlyWhenInside = g_onlyWhenInsideVehicle.load(std::memory_order_relaxed);
    const bool wasInVeh = g_wasInVehicleAtScooter.load(std::memory_order_acquire);

    // Option 3 hard gate: never warp the player into any vehicle when calling Scooter Bros from on foot.
    if (onlyWhenInside && !wasInVeh) {
        return {};
    }

    const uint32_t count = g_candCount.load(std::memory_order_acquire);
    vise::NativeHandle repairedCurrentVeh{};
    vise::NativeHandle repairedExistingVeh{};
    vise::NativeHandle newDeliveredVeh{};

    for (uint32_t i = 0; i < count && i < kMaxCandidates; ++i) {
        const vise::NativeHandle cand{
            g_candLo[i].load(std::memory_order_acquire),
            g_candHi[i].load(std::memory_order_acquire)
        };
        if (!cand.valid()) continue;

        const vise::game::Vehicle veh(inv, cand);
        if (!veh.exists()) continue;
        if (!IsVehicleFreeOfNpcDriver(inv, cand, playerPed)) continue;

        if (prevVeh.valid() && cand == prevVeh) {
            repairedCurrentVeh = cand;
        } else if (g_candIsRepair[i].load(std::memory_order_acquire) ||
                   IsExistingRepairCandidate(cand.lo, cand.hi)) {
            if (!repairedExistingVeh.valid()) {
                repairedExistingVeh = cand;
            }
        } else if (!newDeliveredVeh.valid()) {
            newDeliveredVeh = cand;
        }
    }

    // 1. Repair of an existing vehicle: governed by Option 1 (StayInVehicleDuringRepair).
    const vise::NativeHandle repairedVeh = repairedCurrentVeh.valid() ? repairedCurrentVeh : repairedExistingVeh;
    if (repairedVeh.valid() || g_windowIsRepair.load(std::memory_order_acquire)) {
        if (stayInCar) {
            if (repairedVeh.valid()) {
                return repairedVeh;
            }
            if (prevVeh.valid()) {
                const vise::game::Vehicle v(inv, prevVeh);
                if (v.exists() && IsVehicleFreeOfNpcDriver(inv, prevVeh, playerPed)) {
                    return prevVeh;
                }
            }
        }
        return {};
    }

    // 2. Otherwise, if a new vehicle was delivered (not an NPC scooter) and AutoEnterVehicleOnCall is on -> enter it.
    if (autoEnter && newDeliveredVeh.valid()) {
        return newDeliveredVeh;
    }

    // 3. Fallback: keep the player in their previous vehicle if seated and no new car replaced it.
    if (stayInCar && !newDeliveredVeh.valid() && prevVeh.valid()) {
        const vise::game::Vehicle v(inv, prevVeh);
        if (v.exists() && IsVehicleFreeOfNpcDriver(inv, prevVeh, playerPed)) {
            return prevVeh;
        }
    }

    return {};
}

void VISE_CALL OnScriptTick(void* /*user*/, double dtSeconds) {
    if (!g_pluginActive.load(std::memory_order_acquire) || !g_host) {
        return;
    }

    const double dt = (dtSeconds > 0.0 && dtSeconds < 1.0) ? dtSeconds : 0.016;
    const vise::game::NativeInvoker inv(g_host);
    const auto player = vise::game::Player::local(inv);
    const auto ped = player.ped_handle();
    if (!ped.valid()) {
        return;
    }

    const auto currentVeh = player.current_vehicle(false);
    const uint64_t now = GetTickCount64();
    ObservePlayerPed(ped.lo, ped.hi, now);
    ObservePlayerVehicle(
        currentVeh.valid() ? currentVeh.handle().lo : 0ULL,
        currentVeh.valid() ? currentVeh.handle().hi : 0ULL,
        now);

    if (g_pendingSeatConfirm.load(std::memory_order_acquire)) {
        g_seatConfirmElapsed += dt;

        const vise::NativeHandle targetHandle = ChooseBestTargetVehicle(inv, ped);
        if (targetHandle.valid()) {
            const bool alreadyInTarget = currentVeh.valid() && (currentVeh.handle() == targetHandle);
            if (!alreadyInTarget) {
                const vise::game::Vehicle targetVeh(inv, targetHandle);
                vise::game::Task::clear_ped_tasks(inv, ped, false);
                player.warp_into_vehicle(targetVeh, -1);
                if (!g_loggedWarpThisSession && g_debugLogEnabled.load(std::memory_order_relaxed)) {
                    g_loggedWarpThisSession = true;
                    const uint64_t prevHi = g_vehBeforeScooterHi.load(std::memory_order_acquire);
                    bsb::Logger::Instance().Info(
                        "Placed Jason into vehicle hi=" + FormatHex64(targetHandle.hi) +
                        " (prevVeh hi=" + FormatHex64(prevHi) +
                        ", cands=" + std::to_string(g_candCount.load(std::memory_order_acquire)) + ").");
                }
            }
        }

        if (g_seatConfirmElapsed >= 1.2) {
            g_pendingSeatConfirm.store(false, std::memory_order_release);
            g_seatConfirmElapsed = 0.0;
            g_loggedWarpThisSession = false;
        }
    }

    g_missionPollAccum += dt;
    if (g_missionPollAccum >= 0.5) {
        g_missionPollAccum = 0.0;
        const bool missionActive = vise::story::is_mission_active(g_host).value_or(false);
        g_isMissionActive.store(missionActive, std::memory_order_relaxed);

        const uint32_t blocked = g_blockedTeleportCount.exchange(0, std::memory_order_relaxed);
        if (blocked > 0 && g_debugLogEnabled.load(std::memory_order_relaxed)) {
            bsb::Logger::Instance().Info(
                "Blocked " + std::to_string(blocked) + " Scooter Bros forced-exit teleport(s) on Jason.");
        }
    }
}

void RegisterHookLogged(
    const vise::Host& api,
    const char* name,
    uint64_t rva,
    GameNativeHandlerFn* detour,
    GameNativeHandlerFn** original,
    vise_handle_t* outHandle) {
    const auto st = api.register_hook(rva, detour, original, outHandle);
    bsb::Logger::Instance().Info(std::string("Hook ") + name + " status=" + std::to_string(st));
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    g_pluginsDir = ResolvePluginsDirectory();
    bsb::Logger::Instance().Initialize(g_pluginsDir / "BetterScooterBros.log");
    bsb::Logger::Instance().Info("Better Scooter Bros v0.8.1 initializing...");

    if (!host || !info) return VISE_ERR_INVALID_ARG;
    if (host->abi_major != VISE_ABI_MAJOR) return VISE_ERR_ABI_MISMATCH;

    const vise::Host api(host);
    if (g_host) return VISE_ERR_ALREADY_REGISTERED;

    const std::size_t minRequiredSize =
        offsetof(vise_host_api_v1, unregister_hook) + sizeof(host->unregister_hook);
    if (host->size < minRequiredSize || !host->register_tick || !host->unregister_tick ||
        !host->invoke_native || !host->register_hook || !host->unregister_hook) {
        return VISE_ERR_NOT_SUPPORTED;
    }

    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = host->abi_minor;
    info->name = vise::view("Better Scooter Bros");
    info->version = vise::view("0.8.1");
    info->author = vise::view("Aijul");

    auto& cfg = bsb::Config::Instance();
    cfg.Load(g_pluginsDir / "BetterScooterBros.ini");
    bsb::Logger::Instance().SetDebugEnabled(cfg.debugLog);

    g_stayInVehicleEnabled.store(cfg.enabled && cfg.stayInVehicleDuringRepair, std::memory_order_relaxed);
    g_onlyWhenInsideVehicle.store(cfg.onlyWhenInsideVehicle, std::memory_order_relaxed);
    g_autoEnterEnabled.store(cfg.enabled && cfg.autoEnterVehicleOnCall, std::memory_order_relaxed);
    g_debugLogEnabled.store(cfg.debugLog, std::memory_order_relaxed);

    if (const auto st = api.register_tick(OnScriptTick, nullptr, &g_tickHandle); st != VISE_OK) {
        return st;
    }

    RegisterHookLogged(api, "VEHICLE::_SET_PETROL_LEVEL_FRACTION", kRvaSetPetrolLevelFraction, &DetourSetPetrolLevelFraction, &g_origSetPetrolLevelFraction, &g_hookHandles[0]);
    RegisterHookLogged(api, "VEHICLE::SET_VEHICLE_NEEDS_TO_BE_HOTWIRED", kRvaSetVehicleHotwired, &DetourSetVehicleHotwired, &g_origSetVehicleHotwired, &g_hookHandles[1]);
    RegisterHookLogged(api, "VEHICLE::SET_VEHICLE_TYRE_FIXED", kRvaSetVehicleTyreFixed, &DetourSetVehicleTyreFixed, &g_origSetVehicleTyreFixed, &g_hookHandles[2]);
    RegisterHookLogged(api, "ENTITY::SET_ENTITY_COORDS_NO_OFFSET", kRvaSetEntityCoordsNoOffset, &DetourSetEntityCoordsNoOffset, &g_origSetEntityCoordsNoOffset, &g_hookHandles[3]);
    RegisterHookLogged(api, "ENTITY::_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED", kRvaSetEntityCoordsNoOffsetDeferred, &DetourSetEntityCoordsNoOffsetDeferred, &g_origSetEntityCoordsNoOffsetDeferred, &g_hookHandles[4]);
    RegisterHookLogged(api, "PLAYER::SET_PLAYER_CONTROL", kRvaSetPlayerControl, &DetourSetPlayerControl, &g_origSetPlayerControl, &g_hookHandles[5]);
    RegisterHookLogged(api, "TASK::TASK_ENTER_VEHICLE", kRvaTaskEnterVehicle, &DetourTaskEnterVehicle, &g_origTaskEnterVehicle, &g_hookHandles[6]);
    RegisterHookLogged(api, "TASK::TASK_VEHICLE_DRIVE_TO_DESTINATION", kRvaTaskVehDriveToDest, &DetourTaskVehDriveToDest, &g_origTaskVehDriveToDest, &g_hookHandles[7]);

    g_host = api;
    g_pluginActive.store(true, std::memory_order_release);
    g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.8.1 loaded.");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (g_host.get() != host) return;

    g_pluginActive.store(false, std::memory_order_release);
    for (auto& h : g_hookHandles) {
        if (h.id != 0) {
            (void)g_host.unregister_hook(h);
            h = {};
        }
    }
    (void)g_host.unregister_tick(g_tickHandle);
    g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.8.1 unloaded.");
    g_host = vise::Host(nullptr);

    bsb::Logger::Instance().Info("Better Scooter Bros shut down cleanly.");
    bsb::Logger::Instance().Shutdown();
}
