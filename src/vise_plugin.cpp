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

// Verified 1.0.2.1 native handler RVAs (from vodka-ijul/profiles/natives.1.0.2.1.json).
constexpr uint64_t kRvaTaskLeaveVehicle = 0x044C74A0ULL;         // TASK::TASK_LEAVE_VEHICLE
constexpr uint64_t kRvaTaskLeaveAnyVehicle = 0x044C7440ULL;      // TASK::TASK_LEAVE_ANY_VEHICLE
constexpr uint64_t kRvaTaskEveryoneLeaveVehicle = 0x044C4DD0ULL; // TASK::TASK_EVERYONE_LEAVE_VEHICLE
constexpr uint64_t kRvaWarpPedOutOfVehicle = 0x04BFAA50ULL;      // PED::_WARP_PED_OUT_OF_VEHICLE
constexpr uint64_t kRvaTaskClimbOutOfVehicle = 0x04BF9D30ULL;    // TASK::_TASK_CLIMB_OUT_OF_VEHICLE
constexpr uint64_t kRvaClearPedTasksImm = 0x044BD5C0ULL;         // TASK::CLEAR_PED_TASKS_IMMEDIATELY
constexpr uint64_t kRvaSetVehicleFixed = 0x04A93300ULL;          // VEHICLE::SET_VEHICLE_FIXED

// Exact 1.0.2.1 native call frame layout (verified from VISE core_dll.cpp).
struct GameNativeCallCtx {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
    int32_t reserved;
};

using GameNativeHandlerFn = void(GameNativeCallCtx*);

enum class HookKind : uint8_t {
    TaskLeaveVehicle = 0,
    TaskLeaveAnyVehicle = 1,
    TaskEveryoneLeaveVehicle = 2,
    WarpPedOutOfVehicle = 3,
    TaskClimbOutOfVehicle = 4,
    ClearPedTasksImm = 5,
    SetVehicleFixed = 6
};

const char* HookKindName(HookKind kind) noexcept {
    switch (kind) {
    case HookKind::TaskLeaveVehicle: return "TASK_LEAVE_VEHICLE";
    case HookKind::TaskLeaveAnyVehicle: return "TASK_LEAVE_ANY_VEHICLE";
    case HookKind::TaskEveryoneLeaveVehicle: return "TASK_EVERYONE_LEAVE_VEHICLE";
    case HookKind::WarpPedOutOfVehicle: return "WARP_PED_OUT_OF_VEHICLE";
    case HookKind::TaskClimbOutOfVehicle: return "TASK_CLIMB_OUT_OF_VEHICLE";
    case HookKind::ClearPedTasksImm: return "CLEAR_PED_TASKS_IMMEDIATELY";
    case HookKind::SetVehicleFixed: return "SET_VEHICLE_FIXED";
    default: return "UNKNOWN";
    }
}

struct TraceEvent {
    HookKind kind = HookKind::TaskLeaveVehicle;
    uint8_t blocked = 0;
    int32_t argCount = 0;
    uint64_t a0 = 0;
    uint64_t a1 = 0;
    uint64_t a2 = 0;
    uint64_t a3 = 0;
};

constexpr std::size_t kTraceRingSize = 64;
std::array<TraceEvent, kTraceRingSize> g_traceRing{};
std::atomic<uint32_t> g_traceWriteIdx{0};
uint32_t g_traceReadIdx = 0;

vise::Host g_host(nullptr);
vise_handle_t g_tickHandle{};
vise_handle_t g_hookLeaveVeh{};
vise_handle_t g_hookLeaveAnyVeh{};
vise_handle_t g_hookEveryoneLeaveVeh{};
vise_handle_t g_hookWarpOut{};
vise_handle_t g_hookClimbOut{};
vise_handle_t g_hookClearTasksImm{};
vise_handle_t g_hookSetVehFixed{};

GameNativeHandlerFn* g_origTaskLeaveVehicle = nullptr;
GameNativeHandlerFn* g_origTaskLeaveAnyVehicle = nullptr;
GameNativeHandlerFn* g_origTaskEveryoneLeaveVehicle = nullptr;
GameNativeHandlerFn* g_origWarpPedOutOfVehicle = nullptr;
GameNativeHandlerFn* g_origTaskClimbOutOfVehicle = nullptr;
GameNativeHandlerFn* g_origClearPedTasksImm = nullptr;
GameNativeHandlerFn* g_origSetVehicleFixed = nullptr;

// Lock-free state shared between OnScriptTick and native hook detours.
std::atomic<bool> g_pluginActive{false};
std::atomic<bool> g_stayInVehicleEnabled{true};
std::atomic<bool> g_onlyWhenInsideVehicle{true};
std::atomic<bool> g_autoEnterEnabled{false};
std::atomic<bool> g_debugLogEnabled{false};
std::atomic<bool> g_isMissionActive{false};
std::atomic<bool> g_selfCallingNative{false};

std::atomic<uint64_t> g_playerPedLo{0};
std::atomic<uint64_t> g_playerPedHi{0};
std::atomic<uint64_t> g_playerVehLo{0};
std::atomic<uint64_t> g_playerVehHi{0};

// Newly delivered vehicle candidates for AutoEnterVehicleOnCall.
std::atomic<uint64_t> g_pendingAutoEnterVehLo{0};
std::atomic<uint64_t> g_pendingAutoEnterVehHi{0};
vise::NativeHandle g_lastSeenPlayerLastVeh{};

double g_slowPollAccum = 0.0;
bool g_loggedPlayerHandlesOnce = false;

std::filesystem::path GetOwnModuleDirectory() {
    HMODULE selfModule = nullptr;
    if (GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(&GetOwnModuleDirectory),
            &selfModule)) {
        char modulePath[MAX_PATH]{};
        if (GetModuleFileNameA(selfModule, modulePath, MAX_PATH) > 0) {
            return std::filesystem::path(modulePath).parent_path();
        }
    }
    return std::filesystem::current_path();
}

std::string FormatHex64(uint64_t value) {
    std::ostringstream oss;
    oss << "0x" << std::uppercase << std::hex << std::setw(16) << std::setfill('0') << value;
    return oss.str();
}

void RecordTrace(HookKind kind, const GameNativeCallCtx* ctx, bool blocked) noexcept {
    if (!g_debugLogEnabled.load(std::memory_order_relaxed)) {
        return;
    }
    const uint32_t slot = g_traceWriteIdx.fetch_add(1, std::memory_order_acq_rel) % kTraceRingSize;
    auto& ev = g_traceRing[slot];
    ev.kind = kind;
    ev.blocked = blocked ? 1 : 0;
    ev.argCount = ctx ? ctx->arg_count : 0;
    ev.a0 = (ctx && ctx->args && ctx->arg_count >= 1) ? ctx->args[0] : 0;
    ev.a1 = (ctx && ctx->args && ctx->arg_count >= 2) ? ctx->args[1] : 0;
    ev.a2 = (ctx && ctx->args && ctx->arg_count >= 3) ? ctx->args[2] : 0;
    ev.a3 = (ctx && ctx->args && ctx->arg_count >= 4) ? ctx->args[3] : 0;
}

bool MatchesPlayerPed(uint64_t lo, uint64_t hi) noexcept {
    const uint64_t pLo = g_playerPedLo.load(std::memory_order_acquire);
    const uint64_t pHi = g_playerPedHi.load(std::memory_order_acquire);
    return (pLo != 0 || pHi != 0) && lo == pLo && hi == pHi;
}

bool MatchesPlayerVehicle(uint64_t lo, uint64_t hi) noexcept {
    const uint64_t vLo = g_playerVehLo.load(std::memory_order_acquire);
    const uint64_t vHi = g_playerVehHi.load(std::memory_order_acquire);
    return (vLo != 0 || vHi != 0) && lo == vLo && hi == vHi;
}

bool PlayerIsInsideAnyVehicle() noexcept {
    return g_playerVehLo.load(std::memory_order_acquire) != 0 ||
           g_playerVehHi.load(std::memory_order_acquire) != 0;
}

bool ShouldBlockScriptedExitForPlayer() noexcept {
    if (!g_pluginActive.load(std::memory_order_acquire)) {
        return false;
    }
    if (!g_stayInVehicleEnabled.load(std::memory_order_relaxed)) {
        return false;
    }
    if (g_isMissionActive.load(std::memory_order_relaxed)) {
        return false;
    }
    if (g_onlyWhenInsideVehicle.load(std::memory_order_relaxed) && !PlayerIsInsideAnyVehicle()) {
        return false;
    }
    return true;
}

bool IsTargetPlayerOrSequenceOnPlayerVeh(const GameNativeCallCtx* ctx) noexcept {
    if (!ctx || !ctx->args || ctx->arg_count < 2) {
        return false;
    }
    const uint64_t pedLo = ctx->args[0];
    const uint64_t pedHi = ctx->args[1];
    if (MatchesPlayerPed(pedLo, pedHi)) {
        return true;
    }
    // In RAGE task sequences (OPEN_SEQUENCE_TASK), ped is {0, 0} and args[2..3] is the target vehicle.
    if (pedLo == 0 && pedHi == 0 && ctx->arg_count >= 4 && MatchesPlayerVehicle(ctx->args[2], ctx->args[3])) {
        return true;
    }
    return false;
}

// 1. TASK::TASK_LEAVE_VEHICLE(Ped 16B, Vehicle 16B, int flags)
void DetourTaskLeaveVehicle(GameNativeCallCtx* ctx) {
    if (IsTargetPlayerOrSequenceOnPlayerVeh(ctx) && ShouldBlockScriptedExitForPlayer()) {
        RecordTrace(HookKind::TaskLeaveVehicle, ctx, true);
        return;
    }

    RecordTrace(HookKind::TaskLeaveVehicle, ctx, false);

    // If an NPC (e.g., Scooter Bros driver) exits a vehicle, queue it for AutoEnterVehicleOnCall.
    if (ctx && ctx->args && ctx->arg_count >= 4 &&
        g_pluginActive.load(std::memory_order_acquire) &&
        g_autoEnterEnabled.load(std::memory_order_relaxed) &&
        !g_isMissionActive.load(std::memory_order_relaxed)) {
        const uint64_t pedLo = ctx->args[0];
        const uint64_t pedHi = ctx->args[1];
        const uint64_t vehLo = ctx->args[2];
        const uint64_t vehHi = ctx->args[3];
        if ((pedLo != 0 || pedHi != 0) && !MatchesPlayerPed(pedLo, pedHi) &&
            (vehLo != 0 || vehHi != 0) && !MatchesPlayerVehicle(vehLo, vehHi)) {
            g_pendingAutoEnterVehLo.store(vehLo, std::memory_order_release);
            g_pendingAutoEnterVehHi.store(vehHi, std::memory_order_release);
        }
    }

    if (g_origTaskLeaveVehicle) {
        g_origTaskLeaveVehicle(ctx);
    }
}

// 2. TASK::TASK_LEAVE_ANY_VEHICLE(Ped 16B, ...)
void DetourTaskLeaveAnyVehicle(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2 &&
        MatchesPlayerPed(ctx->args[0], ctx->args[1]) &&
        ShouldBlockScriptedExitForPlayer()) {
        RecordTrace(HookKind::TaskLeaveAnyVehicle, ctx, true);
        return;
    }

    RecordTrace(HookKind::TaskLeaveAnyVehicle, ctx, false);
    if (g_origTaskLeaveAnyVehicle) {
        g_origTaskLeaveAnyVehicle(ctx);
    }
}

// 3. TASK::TASK_EVERYONE_LEAVE_VEHICLE(Vehicle 16B)
void DetourTaskEveryoneLeaveVehicle(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2 &&
        MatchesPlayerVehicle(ctx->args[0], ctx->args[1]) &&
        ShouldBlockScriptedExitForPlayer()) {
        RecordTrace(HookKind::TaskEveryoneLeaveVehicle, ctx, true);
        return;
    }

    RecordTrace(HookKind::TaskEveryoneLeaveVehicle, ctx, false);
    if (g_origTaskEveryoneLeaveVehicle) {
        g_origTaskEveryoneLeaveVehicle(ctx);
    }
}

// 4. PED::_WARP_PED_OUT_OF_VEHICLE(Ped 16B, ...)
void DetourWarpPedOutOfVehicle(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2 &&
        MatchesPlayerPed(ctx->args[0], ctx->args[1]) &&
        ShouldBlockScriptedExitForPlayer()) {
        RecordTrace(HookKind::WarpPedOutOfVehicle, ctx, true);
        return;
    }

    RecordTrace(HookKind::WarpPedOutOfVehicle, ctx, false);
    if (g_origWarpPedOutOfVehicle) {
        g_origWarpPedOutOfVehicle(ctx);
    }
}

// 5. TASK::_TASK_CLIMB_OUT_OF_VEHICLE(Ped 16B, ...)
void DetourTaskClimbOutOfVehicle(GameNativeCallCtx* ctx) {
    if (IsTargetPlayerOrSequenceOnPlayerVeh(ctx) && ShouldBlockScriptedExitForPlayer()) {
        RecordTrace(HookKind::TaskClimbOutOfVehicle, ctx, true);
        return;
    }

    RecordTrace(HookKind::TaskClimbOutOfVehicle, ctx, false);
    if (g_origTaskClimbOutOfVehicle) {
        g_origTaskClimbOutOfVehicle(ctx);
    }
}

// 6. TASK::CLEAR_PED_TASKS_IMMEDIATELY(Ped 16B, BOOL, BOOL)
// In RAGE, scripts often call CLEAR_PED_TASKS_IMMEDIATELY on a seated ped to force them out.
void DetourClearPedTasksImm(GameNativeCallCtx* ctx) {
    if (!g_selfCallingNative.load(std::memory_order_relaxed) &&
        ctx && ctx->args && ctx->arg_count >= 2 &&
        MatchesPlayerPed(ctx->args[0], ctx->args[1]) &&
        PlayerIsInsideAnyVehicle() &&
        ShouldBlockScriptedExitForPlayer()) {
        RecordTrace(HookKind::ClearPedTasksImm, ctx, true);
        return;
    }

    if (ctx && ctx->args && ctx->arg_count >= 2 && MatchesPlayerPed(ctx->args[0], ctx->args[1])) {
        RecordTrace(HookKind::ClearPedTasksImm, ctx, false);
    }

    if (g_origClearPedTasksImm) {
        g_origClearPedTasksImm(ctx);
    }
}

// 7. Read-only observer for VEHICLE::SET_VEHICLE_FIXED (helps confirm repair calls in DebugLog).
void DetourSetVehicleFixed(GameNativeCallCtx* ctx) {
    RecordTrace(HookKind::SetVehicleFixed, ctx, false);
    if (g_origSetVehicleFixed) {
        g_origSetVehicleFixed(ctx);
    }
}

void FlushTraceRing() {
    const uint32_t writeIdx = g_traceWriteIdx.load(std::memory_order_acquire);
    while (g_traceReadIdx != writeIdx) {
        const auto& ev = g_traceRing[g_traceReadIdx % kTraceRingSize];
        ++g_traceReadIdx;

        std::ostringstream oss;
        oss << "[HOOK] " << HookKindName(ev.kind)
            << " blocked=" << static_cast<int>(ev.blocked)
            << " argc=" << ev.argCount
            << " a0=" << FormatHex64(ev.a0)
            << " a1=" << FormatHex64(ev.a1)
            << " a2=" << FormatHex64(ev.a2)
            << " a3=" << FormatHex64(ev.a3);
        bsb::Logger::Instance().Debug(oss.str());
    }
}

void VISE_CALL OnScriptTick(void* /*user*/, double dtSeconds) {
    if (!g_pluginActive.load(std::memory_order_acquire) || !g_host) {
        return;
    }

    const vise::game::NativeInvoker inv(g_host);
    const auto player = vise::game::Player::local(inv);
    const auto ped = player.ped_handle();
    if (!ped.valid()) {
        return;
    }

    const auto currentVeh = player.current_vehicle(false);
    g_playerPedLo.store(ped.lo, std::memory_order_release);
    g_playerPedHi.store(ped.hi, std::memory_order_release);
    g_playerVehLo.store(currentVeh.valid() ? currentVeh.handle().lo : 0ULL, std::memory_order_release);
    g_playerVehHi.store(currentVeh.valid() ? currentVeh.handle().hi : 0ULL, std::memory_order_release);

    // Throttle slower checks (mission status, log flush, last-vehicle delivery watch) to 4 Hz for zero FPS impact.
    const double dt = (dtSeconds > 0.0 && dtSeconds < 1.0) ? dtSeconds : 0.016;
    g_slowPollAccum += dt;
    if (g_slowPollAccum < 0.25) {
        return;
    }
    g_slowPollAccum = 0.0;

    if (g_debugLogEnabled.load(std::memory_order_relaxed)) {
        if (!g_loggedPlayerHandlesOnce) {
            g_loggedPlayerHandlesOnce = true;
            bsb::Logger::Instance().Debug(
                "Player ped handle: lo=" + FormatHex64(ped.lo) + " hi=" + FormatHex64(ped.hi));
        }
        FlushTraceRing();
    }

    const bool missionActive = vise::story::is_mission_active(g_host).value_or(false);
    g_isMissionActive.store(missionActive, std::memory_order_relaxed);

    // Feature 1: AutoEnterVehicleOnCall
    if (g_autoEnterEnabled.load(std::memory_order_relaxed) && !missionActive) {
        // Path A: Check if PLAYER::GET_PLAYERS_LAST_VEHICLE switched to a brand-new vehicle handle while player isn't in it.
        const auto lastVehHandle = inv.call<vise::NativeHandle>(vise::natives::PLAYER::GET_PLAYERS_LAST_VEHICLE);
        if (lastVehHandle.valid() && lastVehHandle != g_lastSeenPlayerLastVeh) {
            const bool hadPrevious = g_lastSeenPlayerLastVeh.valid();
            g_lastSeenPlayerLastVeh = lastVehHandle;
            if (hadPrevious && (!currentVeh.valid() || currentVeh.handle() != lastVehHandle)) {
                g_pendingAutoEnterVehLo.store(lastVehHandle.lo, std::memory_order_release);
                g_pendingAutoEnterVehHi.store(lastVehHandle.hi, std::memory_order_release);
            }
        }

        // Path B: Warp into queued vehicle (from NPC TASK_LEAVE_VEHICLE or new last-vehicle) once driver seat is free.
        const uint64_t pendingLo = g_pendingAutoEnterVehLo.load(std::memory_order_acquire);
        const uint64_t pendingHi = g_pendingAutoEnterVehHi.load(std::memory_order_acquire);
        if (pendingLo != 0 || pendingHi != 0) {
            const vise::NativeHandle targetHandle{pendingLo, pendingHi};
            const vise::game::Vehicle targetVeh(inv, targetHandle);
            if (!targetVeh.exists()) {
                g_pendingAutoEnterVehLo.store(0, std::memory_order_release);
                g_pendingAutoEnterVehHi.store(0, std::memory_order_release);
            } else if (inv.call<bool>(vise::natives::VEHICLE::IS_VEHICLE_SEAT_FREE, targetHandle, -1)) {
                const vise::Vec3 pPos = player.coords();
                const vise::Vec3 vPos = targetVeh.coords();
                const float dx = pPos.x - vPos.x;
                const float dy = pPos.y - vPos.y;
                const float dz = pPos.z - vPos.z;
                if (dx * dx + dy * dy + dz * dz <= 80.0f * 80.0f) {
                    g_selfCallingNative.store(true, std::memory_order_relaxed);
                    vise::game::Task::clear_ped_tasks(inv, ped, false);
                    player.warp_into_vehicle(targetVeh, -1);
                    g_selfCallingNative.store(false, std::memory_order_relaxed);
                    bsb::Logger::Instance().Info("AutoEnterVehicleOnCall: warped Jason into delivered vehicle.");
                }
                g_pendingAutoEnterVehLo.store(0, std::memory_order_release);
                g_pendingAutoEnterVehHi.store(0, std::memory_order_release);
            }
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
    const auto moduleDir = GetOwnModuleDirectory();
    bsb::Logger::Instance().Initialize(moduleDir / "BetterScooterBros.log");
    bsb::Logger::Instance().Info("Better Scooter Bros v0.3.1-dev (Full Exit-Native Hooks) entry called.");

    if (!host || !info) {
        bsb::Logger::Instance().Error("Null host or info pointer passed to VISE_PLUGIN_ENTRY.");
        return VISE_ERR_INVALID_ARG;
    }

    bsb::Logger::Instance().Info(
        "Detected VISE host ABI " + std::to_string(host->abi_major) + "." +
        std::to_string(host->abi_minor) + " (vtable size=" + std::to_string(host->size) + ").");

    if (host->abi_major != VISE_ABI_MAJOR) {
        return VISE_ERR_ABI_MISMATCH;
    }

    const vise::Host api(host);
    if (g_host) {
        return VISE_ERR_ALREADY_REGISTERED;
    }

    const std::size_t minRequiredSize =
        offsetof(vise_host_api_v1, unregister_hook) + sizeof(host->unregister_hook);
    if (host->size < minRequiredSize || !host->register_tick || !host->unregister_tick ||
        !host->invoke_native || !host->register_hook || !host->unregister_hook) {
        bsb::Logger::Instance().Error("VISE host is missing required tick/native/hook vtable slots.");
        return VISE_ERR_NOT_SUPPORTED;
    }

    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = host->abi_minor;
    info->name = vise::view("Better Scooter Bros");
    info->version = vise::view("0.3.1-dev");
    info->author = vise::view("Aijul");

    auto& cfg = bsb::Config::Instance();
    cfg.Load(moduleDir / "BetterScooterBros.ini");
    bsb::Logger::Instance().SetDebugEnabled(cfg.debugLog);

    g_stayInVehicleEnabled.store(cfg.enabled && cfg.stayInVehicleDuringRepair, std::memory_order_relaxed);
    g_onlyWhenInsideVehicle.store(cfg.onlyWhenInsideVehicle, std::memory_order_relaxed);
    g_autoEnterEnabled.store(cfg.enabled && cfg.autoEnterVehicleOnCall, std::memory_order_relaxed);
    g_debugLogEnabled.store(cfg.debugLog, std::memory_order_relaxed);

    if (const auto st = api.register_tick(OnScriptTick, nullptr, &g_tickHandle); st != VISE_OK) {
        bsb::Logger::Instance().Error("Failed to register VISE script_tick (status=" + std::to_string(st) + ").");
        return st;
    }

    RegisterHookLogged(api, "TASK::TASK_LEAVE_VEHICLE", kRvaTaskLeaveVehicle, &DetourTaskLeaveVehicle, &g_origTaskLeaveVehicle, &g_hookLeaveVeh);
    RegisterHookLogged(api, "TASK::TASK_LEAVE_ANY_VEHICLE", kRvaTaskLeaveAnyVehicle, &DetourTaskLeaveAnyVehicle, &g_origTaskLeaveAnyVehicle, &g_hookLeaveAnyVeh);
    RegisterHookLogged(api, "TASK::TASK_EVERYONE_LEAVE_VEHICLE", kRvaTaskEveryoneLeaveVehicle, &DetourTaskEveryoneLeaveVehicle, &g_origTaskEveryoneLeaveVehicle, &g_hookEveryoneLeaveVeh);
    RegisterHookLogged(api, "PED::_WARP_PED_OUT_OF_VEHICLE", kRvaWarpPedOutOfVehicle, &DetourWarpPedOutOfVehicle, &g_origWarpPedOutOfVehicle, &g_hookWarpOut);
    RegisterHookLogged(api, "TASK::_TASK_CLIMB_OUT_OF_VEHICLE", kRvaTaskClimbOutOfVehicle, &DetourTaskClimbOutOfVehicle, &g_origTaskClimbOutOfVehicle, &g_hookClimbOut);
    RegisterHookLogged(api, "TASK::CLEAR_PED_TASKS_IMMEDIATELY", kRvaClearPedTasksImm, &DetourClearPedTasksImm, &g_origClearPedTasksImm, &g_hookClearTasksImm);
    RegisterHookLogged(api, "VEHICLE::SET_VEHICLE_FIXED", kRvaSetVehicleFixed, &DetourSetVehicleFixed, &g_origSetVehicleFixed, &g_hookSetVehFixed);

    g_host = api;
    g_pluginActive.store(true, std::memory_order_release);
    g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.3.1-dev loaded.");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (g_host.get() != host) {
        return;
    }

    g_pluginActive.store(false, std::memory_order_release);
    (void)g_host.unregister_hook(g_hookLeaveVeh);
    (void)g_host.unregister_hook(g_hookLeaveAnyVeh);
    (void)g_host.unregister_hook(g_hookEveryoneLeaveVeh);
    (void)g_host.unregister_hook(g_hookWarpOut);
    (void)g_host.unregister_hook(g_hookClimbOut);
    (void)g_host.unregister_hook(g_hookClearTasksImm);
    (void)g_host.unregister_hook(g_hookSetVehFixed);
    (void)g_host.unregister_tick(g_tickHandle);

    g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.3.1-dev unloaded.");
    g_host = vise::Host(nullptr);

    bsb::Logger::Instance().Info("Better Scooter Bros shut down cleanly.");
    bsb::Logger::Instance().Shutdown();
}
