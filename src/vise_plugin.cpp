#include <Windows.h>
#include <Xinput.h>

#include <vise.hpp>
#include <vise_builtins.hpp>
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

// How long a manual exit input (Keyboard F or Controller Y/Triangle) suppresses protection.
constexpr double kManualExitGraceSeconds = 3.0;
// How long stay-in-vehicle protection stays armed after a phone call / service trigger.
constexpr double kServiceWindowSeconds = 45.0;
// Seconds after plugin init to record baseline scripts before treating new scripts as events.
constexpr double kScriptBaselineWarmupSeconds = 8.0;

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

vise::Host g_host(nullptr);
vise_handle_t g_tickHandle{};
HMODULE g_sysXInput = nullptr;
XInputGetStateFn g_xinputGetState = nullptr;

vise::NativeHandle g_trackedVehicle{};
bool g_wasSeatedInVehicle = false;
bool g_scooterScriptWasActive = false;
double g_elapsedSeconds = 0.0;
double g_manualExitGraceRemaining = 0.0;
double g_serviceWindowRemaining = 0.0;
uint32_t g_lastPhonePhase = vise::phone::call_idle;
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

void InitSystemXInput() {
    // Load System32 xinput1_4.dll directly so we don't recurse into VISE's proxy DLL.
    char sysDir[MAX_PATH]{};
    if (GetSystemDirectoryA(sysDir, MAX_PATH) > 0) {
        const auto dllPath = std::filesystem::path(sysDir) / "xinput1_4.dll";
        g_sysXInput = LoadLibraryA(dllPath.string().c_str());
    }
    if (!g_sysXInput) {
        g_sysXInput = LoadLibraryA("xinput9_1_0.dll");
    }
    if (g_sysXInput) {
        g_xinputGetState = reinterpret_cast<XInputGetStateFn>(
            GetProcAddress(g_sysXInput, "XInputGetState"));
    }
}

void ShutdownSystemXInput() {
    g_xinputGetState = nullptr;
    if (g_sysXInput) {
        FreeLibrary(g_sysXInput);
        g_sysXInput = nullptr;
    }
}

bool IsManualExitInputHeld() {
    // Keyboard 'F' (standard vehicle enter/exit key on PC).
    if ((GetAsyncKeyState('F') & 0x8000) != 0) {
        return true;
    }

    // Xbox 'Y' / PlayStation 'Triangle' via XInput.
    if (g_xinputGetState) {
        for (DWORD idx = 0; idx < 4; ++idx) {
            XINPUT_STATE state{};
            if (g_xinputGetState(idx, &state) == ERROR_SUCCESS) {
                if ((state.Gamepad.wButtons & XINPUT_GAMEPAD_Y) != 0) {
                    return true;
                }
            }
        }
    }

    return false;
}

struct ScriptScanResult {
    bool configuredHashActive = false;
    bool newScriptSpawned = false;
};

ScriptScanResult ScanActiveScripts(vise::game::NativeInvoker inv, uint32_t targetHash, bool logNewThreads) {
    ScriptScanResult result{};
    const vise::game::Script script(inv);
    if (!script.reset_thread_iterator()) {
        return result;
    }

    const bool warmedUp = g_elapsedSeconds >= kScriptBaselineWarmupSeconds;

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
            result.configuredHashActive = true;
        }

        if (g_knownScriptHashes.insert(nameHash).second) {
            if (warmedUp) {
                result.newScriptSpawned = true;
            }
            if (logNewThreads) {
                const std::string msg =
                    (warmedUp ? "New runtime script thread: " : "Baseline script thread: ") +
                    FormatHex32(nameHash);
                bsb::Logger::Instance().Debug(msg);
            }
        }
    }

    return result;
}

void PollPhoneCallState(bool debugLog) {
    const auto callOpt = vise::phone::call_state(g_host);
    if (!callOpt.has_value()) {
        return;
    }

    const auto& call = *callOpt;
    if (call.phase != g_lastPhonePhase) {
        g_lastPhonePhase = call.phase;
        if (debugLog) {
            bsb::Logger::Instance().Debug(
                "Phone call state changed: phase=" + std::to_string(call.phase) +
                " contact=" + FormatHex32(call.contact));
        }

        if (call.phase == vise::phone::call_ringing || call.phase == vise::phone::call_active) {
            g_serviceWindowRemaining = kServiceWindowSeconds;
            bsb::Logger::Instance().Info(
                "Phone call active (contact=" + FormatHex32(call.contact) +
                "); armed stay-in-vehicle window for 45s.");
        }
    }
}

void VISE_CALL OnScriptTick(void* /*user*/, double dtSeconds) {
    const auto& cfg = bsb::Config::Instance();
    if (!cfg.enabled || !g_host) {
        return;
    }

    const double dt = (dtSeconds > 0.0 && dtSeconds < 1.0) ? dtSeconds : 0.016;
    g_elapsedSeconds += dt;

    if (g_manualExitGraceRemaining > 0.0) {
        g_manualExitGraceRemaining = (g_manualExitGraceRemaining > dt) ? (g_manualExitGraceRemaining - dt) : 0.0;
    }
    if (g_serviceWindowRemaining > 0.0) {
        g_serviceWindowRemaining = (g_serviceWindowRemaining > dt) ? (g_serviceWindowRemaining - dt) : 0.0;
    }

    const vise::game::NativeInvoker inv(g_host);
    const auto player = vise::game::Player::local(inv);
    const auto ped = player.ped_handle();
    if (!ped.valid()) {
        return;
    }

    // Track manual exit input (Keyboard F or Controller Y/Triangle) so normal exits always work.
    if (IsManualExitInputHeld()) {
        g_manualExitGraceRemaining = kManualExitGraceSeconds;
        g_serviceWindowRemaining = 0.0;
        g_wasSeatedInVehicle = false;
        g_trackedVehicle = {};
        return;
    }

    const auto currentVeh = player.current_vehicle(false);
    const bool isInVehicle = currentVeh.valid();
    const auto lastVeh = player.current_vehicle(true);

    PollPhoneCallState(cfg.debugLog);
    const auto scan = ScanActiveScripts(inv, cfg.scooterBrosScriptHash, cfg.debugLog);

    // Only arm the stay-in-vehicle window when:
    //  - The configured ScooterBrosScriptHash is active, OR
    //  - A phone call was placed via VISE phone state, OR
    //  - A brand-new script thread spawned while seated in a vehicle (with ScooterBrosScriptHash == 0).
    if (cfg.scooterBrosScriptHash == 0u && scan.newScriptSpawned && isInVehicle) {
        g_serviceWindowRemaining = kServiceWindowSeconds;
        if (cfg.debugLog) {
            bsb::Logger::Instance().Debug("New script thread spawned while seated; armed stay-in-vehicle window.");
        }
    }

    const bool serviceActive =
        (cfg.scooterBrosScriptHash != 0u) ? scan.configuredHashActive : (g_serviceWindowRemaining > 0.0);

    // Feature 1: Auto-enter vehicle when Scooter Bros service starts.
    if (cfg.autoEnterVehicleOnCall && serviceActive && !g_scooterScriptWasActive) {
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
    g_scooterScriptWasActive = serviceActive;

    // Update tracked vehicle when seated.
    if (isInVehicle) {
        g_trackedVehicle = currentVeh.handle();
        g_wasSeatedInVehicle = true;
        return;
    }

    // Feature 2: Only prevent forced exit when Scooter Bros service is actually active.
    const bool shouldProtect =
        cfg.stayInVehicleDuringRepair &&
        serviceActive &&
        g_manualExitGraceRemaining <= 0.0 &&
        g_trackedVehicle.valid() &&
        (!cfg.onlyWhenInsideVehicle || g_wasSeatedInVehicle);

    if (shouldProtect) {
        const vise::game::Vehicle veh(inv, g_trackedVehicle);
        if (veh.valid()) {
            vise::game::Task::clear_ped_tasks(inv, ped, false);
            player.warp_into_vehicle(veh, -1);
            bsb::Logger::Instance().Debug("Prevented scripted forced vehicle exit during active service.");
            if (cfg.debugLog) {
                g_host.log(VISE_LOG_INFO, "BetterScooterBros: Kept player inside vehicle.");
            }
        } else {
            g_trackedVehicle = {};
            g_wasSeatedInVehicle = false;
        }
    } else if (!serviceActive) {
        // Player exited normally outside of a Scooter Bros session; clear tracked vehicle.
        g_trackedVehicle = {};
        g_wasSeatedInVehicle = false;
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    const auto moduleDir = GetOwnModuleDirectory();
    bsb::Logger::Instance().Initialize(moduleDir / "BetterScooterBros.log");
    bsb::Logger::Instance().Info("Better Scooter Bros v0.2.2-dev (VISE SDK) entry called.");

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
        offsetof(vise_host_api_v1, invoke_native) + sizeof(host->invoke_native);
    if (host->size < minRequiredSize || !host->register_tick || !host->unregister_tick || !host->invoke_native) {
        bsb::Logger::Instance().Error("VISE host is missing required tick/native vtable slots.");
        return VISE_ERR_NOT_SUPPORTED;
    }

    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = host->abi_minor;
    info->name = vise::view("Better Scooter Bros");
    info->version = vise::view("0.2.2-dev");
    info->author = vise::view("Aijul");

    auto& cfg = bsb::Config::Instance();
    cfg.Load(moduleDir / "BetterScooterBros.ini");
    bsb::Logger::Instance().SetDebugEnabled(cfg.debugLog);

    InitSystemXInput();

    if (const auto status = api.register_tick(OnScriptTick, nullptr, &g_tickHandle);
        status != VISE_OK) {
        bsb::Logger::Instance().Error("Failed to register VISE script_tick callback (status=" + std::to_string(status) + ").");
        ShutdownSystemXInput();
        return status;
    }

    g_host = api;
    g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.2.2-dev loaded via VISE C++ SDK.");
    bsb::Logger::Instance().Info("VISE script_tick registered successfully.");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (g_host.get() != host) {
        return;
    }

    if (g_host.unregister_tick(g_tickHandle) == VISE_OK) {
        g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.2.2-dev unloaded.");
    }

    ShutdownSystemXInput();
    g_host = vise::Host(nullptr);
    g_trackedVehicle = {};
    g_wasSeatedInVehicle = false;
    g_scooterScriptWasActive = false;
    g_elapsedSeconds = 0.0;
    g_manualExitGraceRemaining = 0.0;
    g_serviceWindowRemaining = 0.0;
    g_lastPhonePhase = vise::phone::call_idle;
    g_knownScriptHashes.clear();

    bsb::Logger::Instance().Info("Better Scooter Bros shut down cleanly.");
    bsb::Logger::Instance().Shutdown();
}
