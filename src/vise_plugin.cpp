#include <Windows.h>

#include <vise.hpp>
#include <vise_game.hpp>
#include <vise_natives.hpp>

#include "config.hpp"
#include "logger.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_set>

namespace {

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

bool IsManualExitKeyHeld() {
    // Keyboard 'F' (standard vehicle enter/exit key on PC).
    return (GetAsyncKeyState('F') & 0x8000) != 0;
}

bool ScanActiveScripts(vise::game::NativeInvoker inv, uint32_t targetHash, bool logNewThreads) {
    const vise::game::Script script(inv);
    if (!script.reset_thread_iterator()) {
        return false;
    }

    bool targetActive = false;
    for (int i = 0; i < 512; ++i) {
        const int32_t threadId = inv.call<int32_t>(
            vise::natives::SCRIPT::SCRIPT_THREAD_ITERATOR_GET_NEXT_THREAD_ID);
        if (threadId == 0) {
            break;
        }

        const uint32_t nameHash = script.script_name_hash_for_thread(threadId);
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
    if (IsManualExitKeyHeld()) {
        g_manualExitGraceRemaining = kManualExitGraceSeconds;
        g_wasSeatedInVehicle = false;
        g_trackedVehicle = {};
        return;
    }

    const auto currentVeh = player.current_vehicle(false);
    const bool isInVehicle = currentVeh.valid();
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
    if (isInVehicle) {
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
            // Verified 1.0.2.1 3-cell ABI: (Ped 16B, BOOL clear_secondary)
            vise::game::Task::clear_ped_tasks(inv, ped, false);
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
    // Initialize log immediately so even ABI or capability mismatches are visible.
    const auto moduleDir = GetOwnModuleDirectory();
    bsb::Logger::Instance().Initialize(moduleDir / "BetterScooterBros.log");
    bsb::Logger::Instance().Info("Better Scooter Bros v0.2.1 (VISE SDK) entry called.");

    if (!host || !info) {
        bsb::Logger::Instance().Error("Null host or info pointer passed to VISE_PLUGIN_ENTRY.");
        return VISE_ERR_INVALID_ARG;
    }

    bsb::Logger::Instance().Info(
        "Detected VISE host ABI " + std::to_string(host->abi_major) + "." +
        std::to_string(host->abi_minor) + " (vtable size=" + std::to_string(host->size) + ").");

    // Accept any VISE 1.x host that provides the core slots we actually use,
    // rather than rejecting older VODKA-bundled VISE releases (< 1.11).
    if (host->abi_major != VISE_ABI_MAJOR) {
        bsb::Logger::Instance().Error("Unsupported VISE ABI major version.");
        return VISE_ERR_ABI_MISMATCH;
    }

    const vise::Host api(host);
    if (g_host) {
        return VISE_ERR_ALREADY_REGISTERED;
    }

    const std::size_t minRequiredSize =
        offsetof(vise_host_api_v1, invoke_native) + sizeof(host->invoke_native);
    if (host->size < minRequiredSize || !host->register_tick || !host->unregister_tick || !host->invoke_native) {
        bsb::Logger::Instance().Error("VISE host is missing required tick/native vtable slots.");
        return VISE_ERR_NOT_SUPPORTED;
    }

    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = host->abi_minor;
    info->name = vise::view("Better Scooter Bros");
    info->version = vise::view("0.2.1");
    info->author = vise::view("Aijul");

    auto& cfg = bsb::Config::Instance();
    cfg.Load(moduleDir / "BetterScooterBros.ini");
    bsb::Logger::Instance().SetDebugEnabled(cfg.debugLog);

    if (const auto status = api.register_tick(OnScriptTick, nullptr, &g_tickHandle);
        status != VISE_OK) {
        bsb::Logger::Instance().Error("Failed to register VISE script_tick callback (status=" + std::to_string(status) + ").");
        return status;
    }

    g_host = api;
    g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.2.1 loaded via VISE C++ SDK.");
    bsb::Logger::Instance().Info("VISE script_tick registered successfully.");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (g_host.get() != host) {
        return;
    }

    if (g_host.unregister_tick(g_tickHandle) == VISE_OK) {
        g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.2.1 unloaded.");
    }

    g_host = vise::Host(nullptr);
    g_trackedVehicle = {};
    g_wasSeatedInVehicle = false;
    g_scooterScriptWasActive = false;
    g_knownScriptHashes.clear();

    bsb::Logger::Instance().Info("Better Scooter Bros shut down cleanly.");
    bsb::Logger::Instance().Shutdown();
}
