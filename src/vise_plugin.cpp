#include <Windows.h>

#include <vise.hpp>
#include <vise_game.hpp>
#include <vise_natives.hpp>

#include "config.hpp"
#include "logger.hpp"

#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_set>

namespace {

// RAGE standard vehicle exit control index (F / Triangle / Y).
constexpr int32_t kInputGroupMove = 0;
constexpr int32_t kInputVehExit = 75;
// How long a manual exit key press suppresses stay-in-vehicle protection.
constexpr double kManualExitGraceSeconds = 2.0;

vise::Host g_host(nullptr);
vise_handle_t g_tickHandle{};

vise::NativeHandle g_trackedVehicle{};
bool g_wasSeatedInVehicle = false;
bool g_scooterScriptWasActive = false;
double g_manualExitGraceRemaining = 0.0;
std::unordered_set<uint32_t> g_knownScriptHashes;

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

std::string FormatHex32(uint32_t value) {
    std::ostringstream oss;
    oss << "0x" << std::uppercase << std::hex << std::setw(8) << std::setfill('0') << value;
    return oss.str();
}

bool ScanActiveScripts(vise::game::NativeInvoker inv, uint32_t targetHash, bool logNewThreads) {
    inv.invoke_void(vise::natives::SCRIPT::SCRIPT_THREAD_ITERATOR_RESET);
    bool targetActive = false;

    for (int i = 0; i < 512; ++i) {
        const int32_t threadId = inv.call<int32_t>(
            vise::natives::SCRIPT::SCRIPT_THREAD_ITERATOR_GET_NEXT_THREAD_ID);
        if (threadId == 0) {
            break;
        }

        const uint32_t nameHash = inv.call<uint32_t>(
            vise::natives::SCRIPT::GET_NAME_OF_SCRIPT_WITH_THIS_ID, threadId);
        if (nameHash == 0u) {
            continue;
        }

        if (targetHash != 0u && nameHash == targetHash) {
            targetActive = true;
        }

        if (logNewThreads && g_knownScriptHashes.insert(nameHash).second) {
            const std::string msg = "Active script thread discovered: " + FormatHex32(nameHash);
            bsb::Logger::Instance().Debug(msg);
            g_host.log(VISE_LOG_DEBUG, msg);
        }
    }

    return targetActive;
}

void VISE_CALL OnScriptTick(void* /*user*/, double dtSeconds) {
    const auto& cfg = bsb::Config::Instance();
    if (!cfg.enabled || !g_host) {
        return;
    }

    const vise::game::NativeInvoker inv(g_host);
    const auto player = vise::game::Player::local(inv);
    const auto ped = player.ped_handle();
    if (!ped.valid()) {
        return;
    }

    if (g_manualExitGraceRemaining > 0.0) {
        g_manualExitGraceRemaining -= (dtSeconds > 0.0 ? dtSeconds : 0.016);
        if (g_manualExitGraceRemaining < 0.0) {
            g_manualExitGraceRemaining = 0.0;
        }
    }

    // Track manual exit input so the player can always leave the vehicle voluntarily.
    const bool exitPressed =
        inv.call<bool>(vise::natives::PAD::IS_CONTROL_PRESSED, kInputGroupMove, kInputVehExit) ||
        inv.call<bool>(vise::natives::PAD::IS_CONTROL_JUST_PRESSED, kInputGroupMove, kInputVehExit);
    if (exitPressed) {
        g_manualExitGraceRemaining = kManualExitGraceSeconds;
        g_wasSeatedInVehicle = false;
        g_trackedVehicle = {};
        return;
    }

    const bool isInVehicle = inv.call<bool>(vise::natives::PED::IS_PED_IN_ANY_VEHICLE, ped, false);
    const auto currentVeh = player.current_vehicle(false);
    const auto lastVeh = player.current_vehicle(true);

    const bool targetScriptActive = ScanActiveScripts(inv, cfg.scooterBrosScriptHash, cfg.debugLog);

    // Feature 1: Auto-enter vehicle when the configured Scooter Bros script starts.
    if (cfg.autoEnterVehicleOnCall && targetScriptActive && !g_scooterScriptWasActive) {
        if (!isInVehicle && lastVeh.valid()) {
            bsb::Logger::Instance().Debug("AutoEnterVehicleOnCall: warping player into last vehicle.");
            g_host.log(VISE_LOG_INFO, "BetterScooterBros: AutoEnterVehicleOnCall triggered.");
            player.warp_into_vehicle(lastVeh, -1);
            g_trackedVehicle = lastVeh.handle();
            g_wasSeatedInVehicle = true;
            g_scooterScriptWasActive = true;
            return;
        }
    }
    g_scooterScriptWasActive = targetScriptActive;

    // Feature 2: Keep player seated when a scripted forced exit occurs without manual exit input.
    if (isInVehicle && currentVeh.valid()) {
        g_trackedVehicle = currentVeh.handle();
        g_wasSeatedInVehicle = true;
        return;
    }

    const bool shouldProtect =
        cfg.stayInVehicleDuringRepair &&
        g_manualExitGraceRemaining <= 0.0 &&
        g_trackedVehicle.valid() &&
        (!cfg.onlyWhenInsideVehicle || g_wasSeatedInVehicle) &&
        (cfg.scooterBrosScriptHash == 0u || targetScriptActive);

    if (shouldProtect) {
        const vise::game::Vehicle veh(inv, g_trackedVehicle);
        if (veh.valid()) {
            inv.invoke_void(vise::natives::TASK::CLEAR_PED_TASKS, ped);
            player.warp_into_vehicle(veh, -1);
            bsb::Logger::Instance().Debug("Prevented scripted forced vehicle exit; kept player in driver seat.");
            if (cfg.debugLog) {
                g_host.log(VISE_LOG_INFO, "BetterScooterBros: Kept player inside vehicle during scripted exit.");
            }
        } else {
            g_trackedVehicle = {};
            g_wasSeatedInVehicle = false;
        }
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK) {
        return status;
    }
    if (g_host) {
        return VISE_ERR_ALREADY_REGISTERED;
    }
    if (!host->unregister_tick || !api.has_capability("script_tick")) {
        return VISE_ERR_NOT_SUPPORTED;
    }
    if (const auto status = vise::fill_info(info, "Better Scooter Bros", "0.2.0", "Aijul");
        status != VISE_OK) {
        return status;
    }

    const auto moduleDir = GetOwnModuleDirectory();
    bsb::Logger::Instance().Initialize(moduleDir / "BetterScooterBros.log");
    bsb::Logger::Instance().Info("Better Scooter Bros v0.2.0 (VISE SDK) initializing...");

    auto& cfg = bsb::Config::Instance();
    cfg.Load(moduleDir / "BetterScooterBros.ini");
    bsb::Logger::Instance().SetDebugEnabled(cfg.debugLog);

    if (const auto status = api.register_tick(OnScriptTick, nullptr, &g_tickHandle);
        status != VISE_OK) {
        bsb::Logger::Instance().Error("Failed to register VISE script_tick callback.");
        return status;
    }

    g_host = api;
    g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.2.0 loaded via VISE C++ SDK.");
    bsb::Logger::Instance().Info("VISE script_tick registered successfully.");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (g_host.get() != host) {
        return;
    }

    if (g_host.unregister_tick(g_tickHandle) == VISE_OK) {
        g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.2.0 unloaded.");
    }

    g_host = vise::Host(nullptr);
    g_trackedVehicle = {};
    g_wasSeatedInVehicle = false;
    g_scooterScriptWasActive = false;
    g_knownScriptHashes.clear();

    bsb::Logger::Instance().Info("Better Scooter Bros shut down cleanly.");
    bsb::Logger::Instance().Shutdown();
}
