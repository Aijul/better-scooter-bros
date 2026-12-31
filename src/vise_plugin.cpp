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
// Short tail window after Scooter Bros script ends in case forced exit fires on cleanup.
constexpr double kServiceTailSeconds = 5.0;
// How long to watch for a newly delivered Scooter Bros car when AutoEnterVehicleOnCall is enabled.
constexpr double kDeliveryWaitSeconds = 40.0;
// Seconds after plugin init to record baseline scripts before logging new ones.
constexpr double kScriptBaselineWarmupSeconds = 8.0;

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

vise::Host g_host(nullptr);
vise_handle_t g_tickHandle{};
HMODULE g_sysXInput = nullptr;
XInputGetStateFn g_xinputGetState = nullptr;

vise::NativeHandle g_trackedVehicle{};
bool g_wasSeatedInVehicle = false;
bool g_scooterScriptWasActive = false;

// New-vehicle delivery tracking for AutoEnterVehicleOnCall.
bool g_waitingForDeliveredVehicle = false;
double g_deliveryWaitRemaining = 0.0;
vise::NativeHandle g_vehicleAtCallStart{};
vise::NativeHandle g_closestAtCallStart{};

double g_elapsedSeconds = 0.0;
double g_manualExitGraceRemaining = 0.0;
double g_serviceTailRemaining = 0.0;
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
    if ((GetAsyncKeyState('F') & 0x8000) != 0) {
        return true;
    }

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

bool IsScriptHashActive(vise::game::NativeInvoker inv, uint32_t targetHash, bool logNewThreads) {
    const vise::game::Script script(inv);
    if (!script.reset_thread_iterator()) {
        return false;
    }

    const bool warmedUp = g_elapsedSeconds >= kScriptBaselineWarmupSeconds;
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

        if (g_knownScriptHashes.insert(nameHash).second && logNewThreads) {
            const std::string msg =
                (warmedUp ? "New runtime script thread: " : "Baseline script thread: ") +
                FormatHex32(nameHash);
            bsb::Logger::Instance().Debug(msg);
        }
    }

    return targetActive;
}

vise::NativeHandle FindClosestVehicle(vise::game::NativeInvoker inv, vise::Vec3 pos, float radius) {
    // Verified 1.0.2.1 ABI: VEHICLE::GET_CLOSEST_VEHICLE(v3, f32, u64 modelHash=0, i32 flags) -> Handle.
    // Flags 70 (0x46) and 127 (0x7F) cover cars, bikes, trucks, SUVs, and mission/personal vehicles.
    auto veh = inv.call<vise::NativeHandle>(
        vise::natives::VEHICLE::GET_CLOSEST_VEHICLE, pos, radius, static_cast<uint64_t>(0ULL), 70);
    if (!veh.valid()) {
        veh = inv.call<vise::NativeHandle>(
            vise::natives::VEHICLE::GET_CLOSEST_VEHICLE, pos, radius, static_cast<uint64_t>(0ULL), 127);
    }
    return veh;
}

bool TryWarpIntoNewlyDeliveredVehicle(
    vise::game::NativeInvoker inv,
    const vise::game::Player& player,
    vise::NativeHandle ped,
    bool debugLog) {
    const vise::Vec3 pos = player.coords();
    const vise::NativeHandle candidates[2] = {
        FindClosestVehicle(inv, pos, 50.0f),
        inv.call<vise::NativeHandle>(vise::natives::PLAYER::GET_PLAYERS_LAST_VEHICLE)
    };

    for (const auto& cand : candidates) {
        if (!cand.valid()) {
            continue;
        }
        if (cand == g_vehicleAtCallStart || cand == g_closestAtCallStart) {
            continue;
        }

        const vise::game::Vehicle veh(inv, cand);
        if (!veh.exists()) {
            continue;
        }

        // Wait until the driver seat is free (e.g., spawned empty or Scooter Bros stepped out).
        const bool seatFree = inv.call<bool>(vise::natives::VEHICLE::IS_VEHICLE_SEAT_FREE, cand, -1);
        if (!seatFree) {
            continue;
        }

        vise::game::Task::clear_ped_tasks(inv, ped, false);
        player.warp_into_vehicle(veh, -1);
        g_trackedVehicle = cand;
        g_wasSeatedInVehicle = true;
        g_waitingForDeliveredVehicle = false;
        g_deliveryWaitRemaining = 0.0;

        bsb::Logger::Instance().Info("AutoEnterVehicleOnCall: warped player into newly delivered vehicle.");
        if (debugLog) {
            g_host.log(VISE_LOG_INFO, "BetterScooterBros: Warped player into newly delivered vehicle.");
        }
        return true;
    }

    return false;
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
    if (g_serviceTailRemaining > 0.0) {
        g_serviceTailRemaining = (g_serviceTailRemaining > dt) ? (g_serviceTailRemaining - dt) : 0.0;
    }
    if (g_deliveryWaitRemaining > 0.0) {
        g_deliveryWaitRemaining = (g_deliveryWaitRemaining > dt) ? (g_deliveryWaitRemaining - dt) : 0.0;
        if (g_deliveryWaitRemaining <= 0.0) {
            g_waitingForDeliveredVehicle = false;
        }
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
        g_serviceTailRemaining = 0.0;
        g_wasSeatedInVehicle = false;
        g_trackedVehicle = {};
        return;
    }

    const auto currentVeh = player.current_vehicle(false);
    const auto lastVeh = player.current_vehicle(true);
    const bool isDrivingCurrent =
        currentVeh.valid() &&
        (inv.call<vise::NativeHandle>(vise::natives::VEHICLE::GET_PED_IN_VEHICLE_SEAT, currentVeh.handle(), -1) == ped);

    const bool scriptRunning = IsScriptHashActive(inv, cfg.scooterBrosScriptHash, cfg.debugLog);

    if (scriptRunning) {
        g_serviceTailRemaining = kServiceTailSeconds;
    }

    // Detect Scooter Bros call start edge.
    if (scriptRunning && !g_scooterScriptWasActive) {
        g_vehicleAtCallStart = currentVeh.valid() ? currentVeh.handle() : lastVeh.handle();
        g_closestAtCallStart = FindClosestVehicle(inv, player.coords(), 45.0f);
        if (cfg.autoEnterVehicleOnCall) {
            g_waitingForDeliveredVehicle = true;
            g_deliveryWaitRemaining = kDeliveryWaitSeconds;
            bsb::Logger::Instance().Debug("Scooter Bros call started; watching for newly delivered vehicle.");
        }
    }
    g_scooterScriptWasActive = scriptRunning;

    const bool serviceActive = scriptRunning || (g_serviceTailRemaining > 0.0);

    // Feature 1: Auto-enter newly delivered vehicle when Scooter Bros brings a new car.
    if (cfg.autoEnterVehicleOnCall && g_waitingForDeliveredVehicle) {
        if (TryWarpIntoNewlyDeliveredVehicle(inv, player, ped, cfg.debugLog)) {
            return;
        }
    }

    // Update tracked vehicle whenever player is inside ANY vehicle.
    // If serviceActive is true, also verify Jason is still in the driver seat via verified GET_PED_IN_VEHICLE_SEAT.
    if (currentVeh.valid() && (!serviceActive || isDrivingCurrent)) {
        g_trackedVehicle = currentVeh.handle();
        g_wasSeatedInVehicle = true;
        return;
    }

    // Feature 2: Prevent scripted forced exit on EVERY vehicle type as soon as ped stops sitting.
    const bool shouldProtect =
        cfg.stayInVehicleDuringRepair &&
        serviceActive &&
        g_manualExitGraceRemaining <= 0.0 &&
        g_trackedVehicle.valid() &&
        (!cfg.onlyWhenInsideVehicle || g_wasSeatedInVehicle);

    if (shouldProtect) {
        const vise::game::Vehicle veh(inv, g_trackedVehicle);
        if (veh.exists()) {
            // Immediately cancel any forced exit animation on ANY vehicle type (car, bike, truck, SUV)
            // and keep Jason in the driver's seat.
            vise::game::Task::clear_ped_tasks_immediately(inv, ped, true, false);
            player.warp_into_vehicle(veh, -1);
            bsb::Logger::Instance().Debug("Prevented scripted forced vehicle exit during active service.");
            if (cfg.debugLog) {
                g_host.log(VISE_LOG_INFO, "BetterScooterBros: Kept player inside vehicle.");
            }
        } else {
            g_trackedVehicle = {};
            g_wasSeatedInVehicle = false;
        }
    } else if (!serviceActive && !currentVeh.valid()) {
        // Player exited normally outside of Scooter Bros; clear tracked vehicle.
        g_trackedVehicle = {};
        g_wasSeatedInVehicle = false;
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    const auto moduleDir = GetOwnModuleDirectory();
    bsb::Logger::Instance().Initialize(moduleDir / "BetterScooterBros.log");
    bsb::Logger::Instance().Info("Better Scooter Bros v0.2.5-dev (VISE SDK) entry called.");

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
    info->version = vise::view("0.2.5-dev");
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
    g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.2.5-dev loaded via VISE C++ SDK.");
    bsb::Logger::Instance().Info("VISE script_tick registered successfully.");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (g_host.get() != host) {
        return;
    }

    if (g_host.unregister_tick(g_tickHandle) == VISE_OK) {
        g_host.log(VISE_LOG_INFO, "Better Scooter Bros v0.2.5-dev unloaded.");
    }

    ShutdownSystemXInput();
    g_host = vise::Host(nullptr);
    g_trackedVehicle = {};
    g_wasSeatedInVehicle = false;
    g_scooterScriptWasActive = false;
    g_waitingForDeliveredVehicle = false;
    g_deliveryWaitRemaining = 0.0;
    g_vehicleAtCallStart = {};
    g_closestAtCallStart = {};
    g_elapsedSeconds = 0.0;
    g_manualExitGraceRemaining = 0.0;
    g_serviceTailRemaining = 0.0;
    g_knownScriptHashes.clear();

    bsb::Logger::Instance().Info("Better Scooter Bros shut down cleanly.");
    bsb::Logger::Instance().Shutdown();
}
