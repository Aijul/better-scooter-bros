#include <Windows.h>
#include <MinHook.h>

#include "config.hpp"
#include "logger.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>

namespace {

// Sixth title 1.0.2.1 PE image fingerprint (game_scarlett_master.exe).
constexpr uint32_t kTargetCoffTimestamp = 0x6AF783D4u;
constexpr uint32_t kTargetImageSize = 184995840u;

// Verified 1.0.2.1 native handler RVAs for hooking.
constexpr uint64_t kRvaSetPetrolLevelFraction = 0x04A90D90ULL;          // VEHICLE::_SET_PETROL_LEVEL_FRACTION
constexpr uint64_t kRvaSetVehicleHotwired = 0x02B79190ULL;              // VEHICLE::SET_VEHICLE_NEEDS_TO_BE_HOTWIRED
constexpr uint64_t kRvaSetVehicleTyreFixed = 0x04A94CE0ULL;             // VEHICLE::SET_VEHICLE_TYRE_FIXED
constexpr uint64_t kRvaSetEntityCoordsNoOffset = 0x03C136D0ULL;         // ENTITY::SET_ENTITY_COORDS_NO_OFFSET
constexpr uint64_t kRvaSetEntityCoordsNoOffsetDeferred = 0x03CD7220ULL; // ENTITY::_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED
constexpr uint64_t kRvaSetPlayerControl = 0x04507D60ULL;                // PLAYER::SET_PLAYER_CONTROL
constexpr uint64_t kRvaTaskEnterVehicle = 0x04BFA020ULL;                // TASK::TASK_ENTER_VEHICLE
constexpr uint64_t kRvaTaskVehDriveToDest = 0x044C9250ULL;              // TASK::TASK_VEHICLE_DRIVE_TO_DESTINATION

// Verified 1.0.2.1 native handler RVAs invoked directly on the game's script thread.
constexpr uint64_t kRvaPlayerPedId = 0x04504480ULL;                     // PLAYER::PLAYER_PED_ID
constexpr uint64_t kRvaGetVehiclePedIsUsing = 0x04BF5050ULL;            // PED::GET_VEHICLE_PED_IS_USING
constexpr uint64_t kRvaDoesEntityExist = 0x03C07510ULL;                 // ENTITY::DOES_ENTITY_EXIST
constexpr uint64_t kRvaGetPedInVehicleSeat = 0x04A85110ULL;             // VEHICLE::GET_PED_IN_VEHICLE_SEAT
constexpr uint64_t kRvaClearPedTasks = 0x044BD630ULL;                   // TASK::CLEAR_PED_TASKS
constexpr uint64_t kRvaTaskWarpPedIntoVehicle = 0x04BFA240ULL;          // TASK::TASK_WARP_PED_INTO_VEHICLE

struct NativeHandle {
    uint64_t lo = 0;
    uint64_t hi = 0;

    bool valid() const noexcept { return lo != 0 || hi != 0; }
    bool operator==(const NativeHandle& other) const noexcept = default;
};

struct GameNativeCallCtx {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
    int32_t reserved;
};

using GameNativeHandlerFn = void (*)(GameNativeCallCtx*);

constexpr uint64_t kScooterWindowMs = 4000ULL;
constexpr std::size_t kMaxCandidates = 4;
constexpr std::size_t kBlacklistSize = 8;

HMODULE g_selfModule = nullptr;
HANDLE g_initThread = nullptr;
std::atomic<bool> g_shutdownRequested{false};
std::atomic<bool> g_hooksInstalled{false};
std::atomic<uintptr_t> g_gameBase{0};

GameNativeHandlerFn g_origSetPetrolLevelFraction = nullptr;
GameNativeHandlerFn g_origSetVehicleHotwired = nullptr;
GameNativeHandlerFn g_origSetVehicleTyreFixed = nullptr;
GameNativeHandlerFn g_origSetEntityCoordsNoOffset = nullptr;
GameNativeHandlerFn g_origSetEntityCoordsNoOffsetDeferred = nullptr;
GameNativeHandlerFn g_origSetPlayerControl = nullptr;
GameNativeHandlerFn g_origTaskEnterVehicle = nullptr;
GameNativeHandlerFn g_origTaskVehDriveToDest = nullptr;

std::array<void*, 8> g_hookTargets{};

// Config cache (lock-free).
std::atomic<bool> g_stayInVehicleEnabled{true};
std::atomic<bool> g_onlyWhenInsideVehicle{true};
std::atomic<bool> g_autoEnterEnabled{true};
std::atomic<bool> g_debugLogEnabled{false};

// Player & Scooter Bros session state.
std::atomic<uint64_t> g_playerPedLo{0};
std::atomic<uint64_t> g_playerPedHi{0};
std::atomic<uint64_t> g_vehBeforeScooterLo{0};
std::atomic<uint64_t> g_vehBeforeScooterHi{0};
std::atomic<bool> g_wasInVehicleAtScooter{false};
std::atomic<uint64_t> g_scooterWindowUntilMs{0};

std::array<std::atomic<uint64_t>, kMaxCandidates> g_candLo{};
std::array<std::atomic<uint64_t>, kMaxCandidates> g_candHi{};
std::atomic<uint32_t> g_candCount{0};

std::array<std::atomic<uint64_t>, kBlacklistSize> g_npcVehLo{};
std::array<std::atomic<uint64_t>, kBlacklistSize> g_npcVehHi{};
std::atomic<uint32_t> g_npcVehWriteIdx{0};

std::filesystem::path GetModuleDirectory(HMODULE mod) {
    char path[MAX_PATH]{};
    if (GetModuleFileNameA(mod, path, MAX_PATH) > 0) {
        return std::filesystem::path(path).parent_path();
    }
    return std::filesystem::current_path();
}

std::string FormatHex64(uint64_t value) {
    std::ostringstream oss;
    oss << "0x" << std::uppercase << std::hex << std::setw(16) << std::setfill('0') << value;
    return oss.str();
}

GameNativeHandlerFn ResolveNative(uint64_t rva) noexcept {
    const uintptr_t base = g_gameBase.load(std::memory_order_acquire);
    if (base == 0) return nullptr;
    return reinterpret_cast<GameNativeHandlerFn>(base + static_cast<uintptr_t>(rva));
}

NativeHandle CallPlayerPedId() noexcept {
    auto fn = ResolveNative(kRvaPlayerPedId);
    if (!fn) return {};
    uint64_t result[4]{};
    GameNativeCallCtx ctx{nullptr, result, 0, 0};
    fn(&ctx);
    return {result[0], result[1]};
}

NativeHandle CallGetVehiclePedIsUsing(NativeHandle ped, bool includeLast) noexcept {
    auto fn = ResolveNative(kRvaGetVehiclePedIsUsing);
    if (!fn || !ped.valid()) return {};
    uint64_t args[3]{ped.lo, ped.hi, includeLast ? 1ULL : 0ULL};
    uint64_t result[4]{};
    GameNativeCallCtx ctx{args, result, 3, 0};
    fn(&ctx);
    return {result[0], result[1]};
}

bool CallDoesEntityExist(NativeHandle entity) noexcept {
    auto fn = ResolveNative(kRvaDoesEntityExist);
    if (!fn || !entity.valid()) return false;
    uint64_t args[2]{entity.lo, entity.hi};
    uint64_t result[4]{};
    GameNativeCallCtx ctx{args, result, 2, 0};
    fn(&ctx);
    return (result[0] & 0xFFULL) != 0;
}

NativeHandle CallGetPedInVehicleSeat(NativeHandle veh, int32_t seatIndex) noexcept {
    auto fn = ResolveNative(kRvaGetPedInVehicleSeat);
    if (!fn || !veh.valid()) return {};
    uint64_t args[3]{veh.lo, veh.hi, static_cast<uint64_t>(static_cast<int64_t>(seatIndex))};
    uint64_t result[4]{};
    GameNativeCallCtx ctx{args, result, 3, 0};
    fn(&ctx);
    return {result[0], result[1]};
}

void CallClearPedTasks(NativeHandle ped, bool clearSecondary = false) noexcept {
    auto fn = ResolveNative(kRvaClearPedTasks);
    if (!fn || !ped.valid()) return;
    uint64_t args[3]{ped.lo, ped.hi, clearSecondary ? 1ULL : 0ULL};
    uint64_t result[4]{};
    GameNativeCallCtx ctx{args, result, 3, 0};
    fn(&ctx);
}

void CallTaskWarpPedIntoVehicle(NativeHandle ped, NativeHandle veh, int32_t seatIndex = -1) noexcept {
    auto fn = ResolveNative(kRvaTaskWarpPedIntoVehicle);
    if (!fn || !ped.valid() || !veh.valid()) return;
    uint64_t args[5]{
        ped.lo, ped.hi,
        veh.lo, veh.hi,
        static_cast<uint64_t>(static_cast<int64_t>(seatIndex))
    };
    uint64_t result[4]{};
    GameNativeCallCtx ctx{args, result, 5, 0};
    fn(&ctx);
}

bool MatchesPlayerPed(uint64_t lo, uint64_t hi) noexcept {
    const uint64_t pLo = g_playerPedLo.load(std::memory_order_acquire);
    const uint64_t pHi = g_playerPedHi.load(std::memory_order_acquire);
    return (pLo != 0 || pHi != 0) && lo == pLo && hi == pHi;
}

void BlacklistNpcVehicle(uint64_t vehLo, uint64_t vehHi) noexcept {
    if (vehLo == 0 && vehHi == 0) return;
    const uint32_t slot = g_npcVehWriteIdx.fetch_add(1, std::memory_order_acq_rel) % kBlacklistSize;
    g_npcVehLo[slot].store(vehLo, std::memory_order_release);
    g_npcVehHi[slot].store(vehHi, std::memory_order_release);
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

bool IsVehicleFreeOfNpcDriver(NativeHandle veh, NativeHandle playerPed) noexcept {
    if (IsVehicleBlacklistedAsNpc(veh.lo, veh.hi)) return false;
    const NativeHandle driver = CallGetPedInVehicleSeat(veh, -1);
    return !driver.valid() || driver == playerPed;
}

void OnScooterVehiclePrepared(uint64_t vehLo, uint64_t vehHi) noexcept {
    if (!g_hooksInstalled.load(std::memory_order_acquire)) return;
    if (vehLo == 0 && vehHi == 0) return;

    const uint64_t now = GetTickCount64();
    const uint64_t prevUntil = g_scooterWindowUntilMs.load(std::memory_order_acquire);

    // Refresh player ped & current vehicle directly on the game's script thread.
    const NativeHandle ped = CallPlayerPedId();
    if (ped.valid()) {
        g_playerPedLo.store(ped.lo, std::memory_order_release);
        g_playerPedHi.store(ped.hi, std::memory_order_release);
    }

    if (now > prevUntil) {
        const NativeHandle curVeh = ped.valid() ? CallGetVehiclePedIsUsing(ped, false) : NativeHandle{};
        g_vehBeforeScooterLo.store(curVeh.lo, std::memory_order_release);
        g_vehBeforeScooterHi.store(curVeh.hi, std::memory_order_release);
        g_wasInVehicleAtScooter.store(curVeh.valid(), std::memory_order_release);
        g_candCount.store(0, std::memory_order_release);
    }

    const uint32_t count = g_candCount.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < count && i < kMaxCandidates; ++i) {
        if (g_candLo[i].load(std::memory_order_acquire) == vehLo &&
            g_candHi[i].load(std::memory_order_acquire) == vehHi) {
            g_scooterWindowUntilMs.store(now + kScooterWindowMs, std::memory_order_release);
            return;
        }
    }

    if (count < kMaxCandidates) {
        g_candLo[count].store(vehLo, std::memory_order_release);
        g_candHi[count].store(vehHi, std::memory_order_release);
        g_candCount.store(count + 1, std::memory_order_release);
    }

    g_scooterWindowUntilMs.store(now + kScooterWindowMs, std::memory_order_release);
}

bool ShouldInterceptScooterExit() noexcept {
    if (!g_hooksInstalled.load(std::memory_order_acquire)) return false;
    if (GetTickCount64() > g_scooterWindowUntilMs.load(std::memory_order_acquire)) return false;

    if (g_autoEnterEnabled.load(std::memory_order_relaxed)) return true;

    if (g_stayInVehicleEnabled.load(std::memory_order_relaxed)) {
        if (!g_onlyWhenInsideVehicle.load(std::memory_order_relaxed)) return true;
        return g_wasInVehicleAtScooter.load(std::memory_order_acquire);
    }
    return false;
}

NativeHandle ChooseBestTargetVehicle(NativeHandle playerPed) noexcept {
    const NativeHandle prevVeh{
        g_vehBeforeScooterLo.load(std::memory_order_acquire),
        g_vehBeforeScooterHi.load(std::memory_order_acquire)
    };
    const bool autoEnter = g_autoEnterEnabled.load(std::memory_order_relaxed);
    const bool stayInCar = g_stayInVehicleEnabled.load(std::memory_order_relaxed);
    const bool onlyWhenInside = g_onlyWhenInsideVehicle.load(std::memory_order_relaxed);
    const bool wasInVeh = g_wasInVehicleAtScooter.load(std::memory_order_acquire);

    const uint32_t count = g_candCount.load(std::memory_order_acquire);
    NativeHandle repairedCurrentVeh{};
    NativeHandle newDeliveredVeh{};

    for (uint32_t i = 0; i < count && i < kMaxCandidates; ++i) {
        const NativeHandle cand{
            g_candLo[i].load(std::memory_order_acquire),
            g_candHi[i].load(std::memory_order_acquire)
        };
        if (!cand.valid() || !CallDoesEntityExist(cand)) continue;
        if (!IsVehicleFreeOfNpcDriver(cand, playerPed)) continue;

        if (prevVeh.valid() && cand == prevVeh) {
            repairedCurrentVeh = cand;
        } else if (!newDeliveredVeh.valid()) {
            newDeliveredVeh = cand;
        }
    }

    if (stayInCar && (!onlyWhenInside || wasInVeh) && repairedCurrentVeh.valid()) {
        return repairedCurrentVeh;
    }

    if (autoEnter && newDeliveredVeh.valid()) {
        return newDeliveredVeh;
    }

    if (stayInCar && (!onlyWhenInside || wasInVeh) && prevVeh.valid() &&
        CallDoesEntityExist(prevVeh) && IsVehicleFreeOfNpcDriver(prevVeh, playerPed)) {
        return prevVeh;
    }

    return {};
}

// --- Hook Detours ---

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

void DetourTaskEnterVehicle(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 4 && !MatchesPlayerPed(ctx->args[0], ctx->args[1])) {
        BlacklistNpcVehicle(ctx->args[2], ctx->args[3]);
    }
    if (g_origTaskEnterVehicle) g_origTaskEnterVehicle(ctx);
}

void DetourTaskVehDriveToDest(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 4 && !MatchesPlayerPed(ctx->args[0], ctx->args[1])) {
        BlacklistNpcVehicle(ctx->args[2], ctx->args[3]);
    }
    if (g_origTaskVehDriveToDest) g_origTaskVehDriveToDest(ctx);
}

void DetourSetEntityCoordsNoOffset(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2 &&
        ShouldInterceptScooterExit() &&
        MatchesPlayerPed(ctx->args[0], ctx->args[1])) {
        if (g_debugLogEnabled.load(std::memory_order_relaxed)) {
            bsb::Logger::Instance().Debug("Blocked Scooter Bros SET_ENTITY_COORDS_NO_OFFSET on player.");
        }
        return;
    }
    if (g_origSetEntityCoordsNoOffset) g_origSetEntityCoordsNoOffset(ctx);
}

void DetourSetEntityCoordsNoOffsetDeferred(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2 &&
        ShouldInterceptScooterExit() &&
        MatchesPlayerPed(ctx->args[0], ctx->args[1])) {
        if (g_debugLogEnabled.load(std::memory_order_relaxed)) {
            bsb::Logger::Instance().Debug("Blocked Scooter Bros _SET_ENTITY_COORDS_NO_OFFSET_DEFERRED on player.");
        }
        return;
    }
    if (g_origSetEntityCoordsNoOffsetDeferred) g_origSetEntityCoordsNoOffsetDeferred(ctx);
}

void DetourSetPlayerControl(GameNativeCallCtx* ctx) {
    if (g_origSetPlayerControl) g_origSetPlayerControl(ctx);

    if (ctx && ctx->args && ctx->arg_count >= 2 && (ctx->args[1] & 1ULL) != 0 &&
        ShouldInterceptScooterExit()) {
        const NativeHandle ped = CallPlayerPedId();
        if (!ped.valid()) return;

        const NativeHandle target = ChooseBestTargetVehicle(ped);
        if (!target.valid()) return;

        const NativeHandle curVeh = CallGetVehiclePedIsUsing(ped, false);
        if (!(curVeh.valid() && curVeh == target)) {
            CallClearPedTasks(ped, false);
            CallTaskWarpPedIntoVehicle(ped, target, -1);
            if (g_debugLogEnabled.load(std::memory_order_relaxed)) {
                bsb::Logger::Instance().Info(
                    "Placed player into Scooter Bros vehicle hi=" + FormatHex64(target.hi));
            }
        }
    }
}

// --- Locate 1.0.2.1 game image in process memory (supports both LoadLibrary and custom runner mappings) ---

bool IsReadableProtect(DWORD protect) noexcept {
    if ((protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
    const DWORD p = protect & 0xFFu;
    return p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_WRITECOPY ||
           p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY;
}

bool MatchesTargetGameImage(uintptr_t base, std::size_t regionSize) noexcept {
    if (regionSize < sizeof(IMAGE_DOS_HEADER) + sizeof(IMAGE_NT_HEADERS64)) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    if (dos->e_lfanew < 0 || static_cast<std::size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > regionSize) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + static_cast<std::size_t>(dos->e_lfanew));
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    return nt->FileHeader.TimeDateStamp == kTargetCoffTimestamp &&
           nt->OptionalHeader.SizeOfImage == kTargetImageSize;
}

uintptr_t FindGameImageBase() noexcept {
    uintptr_t cursor = 0x10000ULL;
    constexpr uintptr_t kMaxUserAddr = 0x00007FFFFFFE0000ULL;

    while (cursor < kMaxUserAddr) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &mbi, sizeof(mbi)) == 0 || mbi.RegionSize == 0) {
            break;
        }

        if (mbi.State == MEM_COMMIT && IsReadableProtect(mbi.Protect)) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
            if (MatchesTargetGameImage(base, mbi.RegionSize)) {
                return base;
            }
        }

        const uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (next <= cursor) break;
        cursor = next;
    }
    return 0;
}

bool InstallSingleHook(std::size_t slot, const char* name, uint64_t rva, void* detour, void** original) {
    const uintptr_t base = g_gameBase.load(std::memory_order_acquire);
    void* target = reinterpret_cast<void*>(base + static_cast<uintptr_t>(rva));
    const MH_STATUS cSt = MH_CreateHook(target, detour, original);
    if (cSt != MH_OK) {
        bsb::Logger::Instance().Error(std::string("MH_CreateHook failed for ") + name + " (status=" + std::to_string(cSt) + ").");
        return false;
    }
    const MH_STATUS eSt = MH_EnableHook(target);
    if (eSt != MH_OK) {
        bsb::Logger::Instance().Error(std::string("MH_EnableHook failed for ") + name + " (status=" + std::to_string(eSt) + ").");
        MH_RemoveHook(target);
        return false;
    }
    g_hookTargets[slot] = target;
    bsb::Logger::Instance().Info(std::string("Hook ") + name + " installed.");
    return true;
}

DWORD WINAPI InitThreadProc(LPVOID /*param*/) {
    const auto moduleDir = GetModuleDirectory(g_selfModule);
    bsb::Logger::Instance().Initialize(moduleDir / "BetterScooterBros.log");
    bsb::Logger::Instance().Info("Better Scooter Bros v0.7.0 (Standalone DLL, No VISE) initializing...");

    auto& cfg = bsb::Config::Instance();
    cfg.Load(moduleDir / "BetterScooterBros.ini");
    bsb::Logger::Instance().SetDebugEnabled(cfg.debugLog);

    if (!cfg.enabled) {
        bsb::Logger::Instance().Info("Mod is disabled in BetterScooterBros.ini.");
        return 0;
    }

    g_stayInVehicleEnabled.store(cfg.stayInVehicleDuringRepair, std::memory_order_relaxed);
    g_onlyWhenInsideVehicle.store(cfg.onlyWhenInsideVehicle, std::memory_order_relaxed);
    g_autoEnterEnabled.store(cfg.autoEnterVehicleOnCall, std::memory_order_relaxed);
    g_debugLogEnabled.store(cfg.debugLog, std::memory_order_relaxed);

    // Wait up to 120s for the runner to map game_scarlett_master.exe (1.0.2.1) into memory.
    uintptr_t foundBase = 0;
    for (int attempt = 0; attempt < 480 && !g_shutdownRequested.load(std::memory_order_acquire); ++attempt) {
        foundBase = FindGameImageBase();
        if (foundBase != 0) break;
        Sleep(250);
    }

    if (foundBase == 0) {
        bsb::Logger::Instance().Error("Timed out waiting for sixth title 1.0.2.1 image in process memory.");
        return 0;
    }

    g_gameBase.store(foundBase, std::memory_order_release);
    bsb::Logger::Instance().Info("Matched sixth title 1.0.2.1 image at base=" + FormatHex64(foundBase));

    if (MH_Initialize() != MH_OK) {
        bsb::Logger::Instance().Error("MH_Initialize failed.");
        return 0;
    }

    bool ok = true;
    ok &= InstallSingleHook(0, "VEHICLE::_SET_PETROL_LEVEL_FRACTION", kRvaSetPetrolLevelFraction, reinterpret_cast<void*>(&DetourSetPetrolLevelFraction), reinterpret_cast<void**>(&g_origSetPetrolLevelFraction));
    ok &= InstallSingleHook(1, "VEHICLE::SET_VEHICLE_NEEDS_TO_BE_HOTWIRED", kRvaSetVehicleHotwired, reinterpret_cast<void*>(&DetourSetVehicleHotwired), reinterpret_cast<void**>(&g_origSetVehicleHotwired));
    ok &= InstallSingleHook(2, "VEHICLE::SET_VEHICLE_TYRE_FIXED", kRvaSetVehicleTyreFixed, reinterpret_cast<void*>(&DetourSetVehicleTyreFixed), reinterpret_cast<void**>(&g_origSetVehicleTyreFixed));
    ok &= InstallSingleHook(3, "ENTITY::SET_ENTITY_COORDS_NO_OFFSET", kRvaSetEntityCoordsNoOffset, reinterpret_cast<void*>(&DetourSetEntityCoordsNoOffset), reinterpret_cast<void**>(&g_origSetEntityCoordsNoOffset));
    ok &= InstallSingleHook(4, "ENTITY::_SET_ENTITY_COORDS_NO_OFFSET_DEFERRED", kRvaSetEntityCoordsNoOffsetDeferred, reinterpret_cast<void*>(&DetourSetEntityCoordsNoOffsetDeferred), reinterpret_cast<void**>(&g_origSetEntityCoordsNoOffsetDeferred));
    ok &= InstallSingleHook(5, "PLAYER::SET_PLAYER_CONTROL", kRvaSetPlayerControl, reinterpret_cast<void*>(&DetourSetPlayerControl), reinterpret_cast<void**>(&g_origSetPlayerControl));
    ok &= InstallSingleHook(6, "TASK::TASK_ENTER_VEHICLE", kRvaTaskEnterVehicle, reinterpret_cast<void*>(&DetourTaskEnterVehicle), reinterpret_cast<void**>(&g_origTaskEnterVehicle));
    ok &= InstallSingleHook(7, "TASK::TASK_VEHICLE_DRIVE_TO_DESTINATION", kRvaTaskVehDriveToDest, reinterpret_cast<void*>(&DetourTaskVehDriveToDest), reinterpret_cast<void**>(&g_origTaskVehDriveToDest));

    if (ok) {
        g_hooksInstalled.store(true, std::memory_order_release);
        bsb::Logger::Instance().Info("Better Scooter Bros v0.7.0 (Standalone DLL) active.");
    } else {
        bsb::Logger::Instance().Warn("One or more hooks failed to install.");
    }

    return 0;
}

void ShutdownStandalone() {
    g_shutdownRequested.store(true, std::memory_order_release);
    if (g_hooksInstalled.exchange(false, std::memory_order_acq_rel)) {
        for (void*& target : g_hookTargets) {
            if (target) {
                MH_DisableHook(target);
                MH_RemoveHook(target);
                target = nullptr;
            }
        }
        MH_Uninitialize();
    }
    bsb::Logger::Instance().Info("Better Scooter Bros (Standalone DLL) shut down cleanly.");
    bsb::Logger::Instance().Shutdown();
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID /*reserved*/) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hModule);
        g_selfModule = hModule;
        g_initThread = CreateThread(nullptr, 0, InitThreadProc, nullptr, 0, nullptr);
        break;
    case DLL_PROCESS_DETACH:
        ShutdownStandalone();
        if (g_initThread) {
            CloseHandle(g_initThread);
            g_initThread = nullptr;
        }
        break;
    default:
        break;
    }
    return TRUE;
}
