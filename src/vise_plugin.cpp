#include <Windows.h>

#include <vise.hpp>
#include <vise_game.hpp>
#include <vise_natives.hpp>
#include <vise_story.hpp>

#include "config.hpp"
#include "logger.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>

namespace {

// Verified GTA VI 1.0.2.1 native handler RVAs (from natives.1.0.2.1.json).
constexpr uint64_t kRvaTaskLeaveVehicle = 0x044C74A0ULL;         // TASK::TASK_LEAVE_VEHICLE
constexpr uint64_t kRvaTaskLeaveAnyVehicle = 0x044C7440ULL;      // TASK::TASK_LEAVE_ANY_VEHICLE
constexpr uint64_t kRvaTaskEveryoneLeaveVehicle = 0x044C4DD0ULL; // TASK::TASK_EVERYONE_LEAVE_VEHICLE

// Exact 1.0.2.1 native call frame layout (verified from VISE core_dll.cpp).
struct GameNativeCallCtx {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
    int32_t reserved;
};

using GameNativeHandlerFn = void(GameNativeCallCtx*);

vise::Host g_host(nullptr);
vise_handle_t g_tickHandle{};
vise_handle_t g_hookLeaveVeh{};
vise_handle_t g_hookLeaveAnyVeh{};
vise_handle_t g_hookEveryoneLeaveVeh{};

GameNativeHandlerFn* g_origTaskLeaveVehicle = nullptr;
GameNativeHandlerFn* g_origTaskLeaveAnyVehicle = nullptr;
GameNativeHandlerFn* g_origTaskEveryoneLeaveVehicle = nullptr;

// Lock-free state shared between OnScriptTick and native hook detours.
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

// When an NPC (e.g., Scooter Bros delivery driver) exits a vehicle via TASK_LEAVE_VEHICLE,
// record that vehicle so AutoEnterVehicleOnCall can warp Jason into it once the seat is free.
std::atomic<uint64_t> g_pendingAutoEnterVehLo{0};
std::atomic<uint64_t> g_pendingAutoEnterVehHi{0};
std::atomic<uint32_t> g_blockedExitCount{0};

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

// Detour for TASK::TASK_LEAVE_VEHICLE(Ped 16B, Vehicle 16B, int flags)
void DetourTaskLeaveVehicle(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2) {
        const uint64_t pedLo = ctx->args[0];
        const uint64_t pedHi = ctx->args[1];

        if (MatchesPlayerPed(pedLo, pedHi)) {
            if (ShouldBlockScriptedExitForPlayer()) {
                g_blockedExitCount.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        } else if (g_pluginActive.load(std::memory_order_acquire) &&
                   g_autoEnterEnabled.load(std::memory_order_relaxed) &&
                   !g_isMissionActive.load(std::memory_order_relaxed) &&
                   ctx->arg_count >= 4) {
            // An NPC script-exited a vehicle (e.g., Scooter Bros delivery driver stepping out).
            const uint64_t vehLo = ctx->args[2];
            const uint64_t vehHi = ctx->args[3];
            if ((vehLo != 0 || vehHi != 0) && !MatchesPlayerVehicle(vehLo, vehHi)) {
                g_pendingAutoEnterVehLo.store(vehLo, std::memory_order_release);
                g_pendingAutoEnterVehHi.store(vehHi, std::memory_order_release);
            }
        }
    }

    if (g_origTaskLeaveVehicle) {
        g_origTaskLeaveVehicle(ctx);
    }
}

// Detour for TASK::TASK_LEAVE_ANY_VEHICLE(Ped 16B, ...)
void DetourTaskLeaveAnyVehicle(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2) {
        if (MatchesPlayerPed(ctx->args[0], ctx->args[1]) && ShouldBlockScriptedExitForPlayer()) {
            g_blockedExitCount.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }

    if (g_origTaskLeaveAnyVehicle) {
        g_origTaskLeaveAnyVehicle(ctx);
    }
}

// Detour for TASK::TASK_EVERYONE_LEAVE_VEHICLE(Vehicle 16B)
void DetourTaskEveryoneLeaveVehicle(GameNativeCallCtx* ctx) {
    if (ctx && ctx->args && ctx->arg_count >= 2) {
        if (MatchesPlayerVehicle(ctx->args[0], ctx->args[1]) && ShouldBlockScriptedExitForPlayer()) {
            g_blockedExitCount.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }

    if (g_origTaskEveryoneLeaveVehicle) {
        g_origTaskEveryoneLeaveVehicle(ctx);
    }
}

void VISE_CALL OnScriptTick(void* /*user*/, double /*dtSeconds*/) {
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

    const bool missionActive = vise::story::is_mission_active(g_host).value_or(false);
    g_isMissionActive.store(missionActive, std::memory_order_relaxed);

    // Log any blocked scripted exits from the safe script tick thread.
    const uint32_t blocked = g_blockedExitCount.exchange(0, std::memory_order_relaxed);
    if (blocked > 0 && g_debugLogEnabled.load(std::memory_order_relaxed)) {
        const std::string msg = "Blocked " + std::to_string(blocked) + " scripted TASK_LEAVE_VEHICLE call(s) on player.";
        bsb::Logger::Instance().Info(msg);
        g_host.log(VISE_LOG_INFO, "BetterScooterBros: " + msg);
    }

    // Feature 1: If AutoEnterVehicleOnCall is enabled and a delivery NPC just exited a nearby vehicle,
    // warp Jason into the newly delivered vehicle once its driver seat is free.
    if (g_autoEnterEnabled.load(std::memory_order_relaxed) && !missionActive) {
        const uint64_t pendingLo = g_pendingAutoEnterVehLo.load(std::memory_order_acquire);
        const uint64_t pendingHi = g_pendingAutoEnterVehHi.load(std::memory_order_acquire);
        if (pendingLo != 0 || pendingHi != 0) {
            const vise::NativeHandle targetHandle{pendingLo, pendingHi};
            const vise::game::Vehicle targetVeh(inv, targetHandle);
            if (!targetVeh.exists()) {
                g_pendingAutoEnterVehLo.store(0, std::memory_order_release);
                g_pendingAutoEnterVehHi.store(0, std::memory_order_release);
            } else {
                const bool seatFree = inv.call<bool>(vise::natives::VEHICLE::IS_VEHICLE_SEAT_FREE, targetHandle, -1);
                if (seatFree) {
                    const vise::Vec3 pPos = player.coords();
                    const vise::Vec3 vPos = targetVeh.coords();
                    const float dx = pPos.x - vPos.x;
                    const float dy = pPos.y - vPos.y;
                    const float dz = pPos.z - vPos.z;
                    const float distSq = dx * dx + dy * dy + dz * dz;

                    // Only auto-enter vehicles delivered within 60m of Jason.
                    if (distSq <= 60.0f * 60.0f) {
                        vise::game::Task::clear_ped_tasks(inv, ped, false);
                        player.warp_into_vehicle(targetVeh, -1);
                        bsb::Logger::Instance().Info("AutoEnterVehicleOnCall: warped Jason into delivered vehicle.");
                        if (g_debugLogEnabled.load(std::memory_order_relaxed)) {
                            g_host.log(VISE_LOG_INFO, "BetterScooterBros: Warped Jason into delivered vehicle.");
                        }
                    }

                    g_pendingAutoEnterVehLo.store(0, std::memory_order_release);
                    g_pendingAutoEnterVehHi.store(0, std::memory_order_release);
                }
            }
        }
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    const auto moduleDir = GetOwnModuleDirectory();
    bsb::Logger::Instance().Initialize(moduleDir / "BetterScooterBros.log");
    bsb::Logger::Instance().Info("Better Scooter Bros v0.3.0-dev (VISE Native Hooks) entry called.");

    if (!host || !info) {
        bsb::Logger::Instance().Error("Null host or info pointer passed to VISE_PLUGIN_ENTRY.");
        return VISE_ERR_INVALID_ARG;
    }

    bsb::Logger::Instance().Info(
        "Detected VISE host ABI " + std::to_string(host->abi_major) + "." +
        std::to_string(host->abi_minor) + " (vtable size=" + std::to_string(host->size) + ").");

    if (host->abi_major != VISE_ABI_MAJOR) {
        bsb::Logger::Instance().Error("Unsupported VISE ABI major version.");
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
    info->version = vise::view("0.3.0-dev");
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

    const auto st1 = api.register_hook(kRvaTaskLeaveVehicle, &DetourTaskLeaveVehicle, &g_origTaskLeaveVehicle, &g_hookLeaveVeh);
    bsb::Logger::Instance().Info("Hook TASK::TASK_LEAVE_VEHICLE (0x044C74A0) status=" + std::to_string(st1));

    const auto st2 = api.register_hook(kRvaTaskLeaveAnyVehicle, &DetourTaskLeaveAnyVehicle, &g_origTaskLeaveAnyVehicle, &g_hookLeaveAnyVeh);
    bsb::Logger::Instance().Info("Hook TASK::TASK_LEAVE_ANY_VEHICLE (0x044C7440) status=" + std::to_string(st2));

    const auto st3 = api.register_hook(kRvaTaskEveryoneLeaveVehicle, &DetourTaskEveryoneLeaveVehicle, &g_origTaskEveryoneLeaveVehicle, &g_hookEveryoneLeaveVeh);
    bsb::Logger::Instance().Info("Hook TASK::TASK_EVERYONE_LEAVE_VEHICLE (0x044C4DD0) status=" + std::to_string(st3));

    g_host = api;
    g_pluginActive.store(true, std::memory_order_release);
    g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.3.0-dev loaded (native TASK_LEAVE hooks active).");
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
    (void)g_host.unregister_tick(g_tickHandle);

    g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.3.0-dev unloaded.");
    g_host = vise::Host(nullptr);

    bsb::Logger::Instance().Info("Better Scooter Bros shut down cleanly.");
    bsb::Logger::Instance().Shutdown();
}
