#include "hooks/scooter_bros_hooks.hpp"

#include "config.hpp"
#include "logger.hpp"
#include "pattern_scanner.hpp"
#include "signatures.hpp"
#include "state_tracker.hpp"

#include <MinHook.h>
#include <cstdint>
#include <string>
#include <string_view>

namespace bsb::hooks {

namespace {

using ScooterBrosCallFn = void(__fastcall*)(void* serviceContext, void* ped, void* targetVehicle);
using ForceExitVehicleFn = void(__fastcall*)(void* ped, void* vehicle, std::uint32_t exitFlags);
using ScooterBrosOnFootGateFn = bool(__fastcall*)(void* serviceContext, void* ped);
using EnterVehicleTaskFn = void(__fastcall*)(void* ped, void* vehicle, std::int32_t seatIndex);

ScooterBrosCallFn g_origScooterBrosCall = nullptr;
ForceExitVehicleFn g_origForceExitVehicle = nullptr;
ScooterBrosOnFootGateFn g_origScooterBrosOnFootGate = nullptr;
EnterVehicleTaskFn g_enterVehicleTask = nullptr;

void* g_scooterBrosCallTarget = nullptr;
void* g_forceExitTarget = nullptr;
void* g_onFootGateTarget = nullptr;

// Phase 2/3 TODO: Replace with verified vehicle-occupancy check on ped struct/native.
bool IsPlayerInVehicle(void* /*ped*/) {
    return StateTracker::Instance().WasPlayerInVehicleOnCall();
}

void RequestAutoEnterVehicle(void* ped, void* vehicle) {
    if (!g_enterVehicleTask) {
        Logger::Instance().Debug("AutoEnterVehicleOnCall skipped: EnterVehicleTask signature not resolved yet.");
        return;
    }

    Logger::Instance().Debug("AutoEnterVehicleOnCall: dispatching driver seat enter task.");
    constexpr std::int32_t kDriverSeat = -1;
    g_enterVehicleTask(ped, vehicle, kDriverSeat);
}

void __fastcall DetourScooterBrosCall(void* serviceContext, void* ped, void* targetVehicle) {
    const bool wasInVehicle = IsPlayerInVehicle(ped);
    StateTracker::Instance().OnCallStarted(targetVehicle, wasInVehicle);

    if (g_origScooterBrosCall) {
        g_origScooterBrosCall(serviceContext, ped, targetVehicle);
    }

    const auto& cfg = Config::Instance();
    if (cfg.enabled && cfg.autoEnterVehicleOnCall && !wasInVehicle && targetVehicle != nullptr) {
        RequestAutoEnterVehicle(ped, targetVehicle);
    }
}

void __fastcall DetourForceExitVehicle(void* ped, void* vehicle, std::uint32_t exitFlags) {
    const auto& cfg = Config::Instance();
    const auto& tracker = StateTracker::Instance();

    if (cfg.enabled && cfg.stayInVehicleDuringRepair && tracker.IsServiceActive()) {
        const bool manualExitAllowed = cfg.allowManualExit && tracker.IsManualExitActive();
        const bool passesSeatCheck = !cfg.onlyWhenInsideVehicle || IsPlayerInVehicle(ped);

        if (!manualExitAllowed && passesSeatCheck) {
            Logger::Instance().Debug("Suppressed scripted forced vehicle exit during Scooter Bros repair/service.");
            return;
        }
    }

    if (g_origForceExitVehicle) {
        g_origForceExitVehicle(ped, vehicle, exitFlags);
    }
}

bool __fastcall DetourScooterBrosOnFootGate(void* serviceContext, void* ped) {
    const auto& cfg = Config::Instance();
    if (cfg.enabled && cfg.keepInteractionAvailable && StateTracker::Instance().IsServiceActive()) {
        Logger::Instance().Debug("Bypassed Scooter Bros on-foot requirement while player is inside vehicle.");
        return true;
    }

    return g_origScooterBrosOnFootGate ? g_origScooterBrosOnFootGate(serviceContext, ped) : false;
}

std::optional<std::uintptr_t> ResolveSignature(std::string_view name, const SignatureEntry& entry) {
    if (entry.pattern.empty()) {
        Logger::Instance().Warn(std::string("Signature for ") + std::string(name) + " is empty in signatures.ini.");
        return std::nullopt;
    }

    const auto match = PatternScanner::FindPattern(entry.pattern);
    if (!match.has_value()) {
        Logger::Instance().Error(std::string("Pattern scan failed for ") + std::string(name) + ".");
        return std::nullopt;
    }

    return static_cast<std::uintptr_t>(static_cast<std::intptr_t>(*match) + entry.offset);
}

bool InstallSingleHook(std::string_view name, const SignatureEntry& entry, void* detour, void** original, void*& outTarget) {
    const auto resolved = ResolveSignature(name, entry);
    if (!resolved.has_value()) {
        return false;
    }

    outTarget = reinterpret_cast<void*>(*resolved);
    if (MH_CreateHook(outTarget, detour, original) != MH_OK) {
        Logger::Instance().Error(std::string("MH_CreateHook failed for ") + std::string(name) + ".");
        outTarget = nullptr;
        return false;
    }

    if (MH_EnableHook(outTarget) != MH_OK) {
        Logger::Instance().Error(std::string("MH_EnableHook failed for ") + std::string(name) + ".");
        MH_RemoveHook(outTarget);
        outTarget = nullptr;
        return false;
    }

    Logger::Instance().Info(std::string("Installed hook: ") + std::string(name));
    return true;
}

} // namespace

bool InstallScooterBrosHooks() {
    const auto& sigs = Signatures::Instance();

    if (const auto enterAddr = ResolveSignature("EnterVehicleTask", sigs.enterVehicleTask)) {
        g_enterVehicleTask = reinterpret_cast<EnterVehicleTaskFn>(*enterAddr);
        Logger::Instance().Info("Resolved EnterVehicleTask target.");
    }

    const bool callHookOk = InstallSingleHook(
        "ScooterBrosCall",
        sigs.scooterBrosCall,
        reinterpret_cast<void*>(&DetourScooterBrosCall),
        reinterpret_cast<void**>(&g_origScooterBrosCall),
        g_scooterBrosCallTarget);

    const bool exitHookOk = InstallSingleHook(
        "ForceExitVehicle",
        sigs.forceExitVehicle,
        reinterpret_cast<void*>(&DetourForceExitVehicle),
        reinterpret_cast<void**>(&g_origForceExitVehicle),
        g_forceExitTarget);

    const bool gateHookOk = InstallSingleHook(
        "ScooterBrosOnFootGate",
        sigs.scooterBrosOnFootGate,
        reinterpret_cast<void*>(&DetourScooterBrosOnFootGate),
        reinterpret_cast<void**>(&g_origScooterBrosOnFootGate),
        g_onFootGateTarget);

    return callHookOk && exitHookOk && gateHookOk;
}

void RemoveScooterBrosHooks() {
    if (g_scooterBrosCallTarget) {
        MH_DisableHook(g_scooterBrosCallTarget);
        MH_RemoveHook(g_scooterBrosCallTarget);
        g_scooterBrosCallTarget = nullptr;
        g_origScooterBrosCall = nullptr;
    }

    if (g_forceExitTarget) {
        MH_DisableHook(g_forceExitTarget);
        MH_RemoveHook(g_forceExitTarget);
        g_forceExitTarget = nullptr;
        g_origForceExitVehicle = nullptr;
    }

    if (g_onFootGateTarget) {
        MH_DisableHook(g_onFootGateTarget);
        MH_RemoveHook(g_onFootGateTarget);
        g_onFootGateTarget = nullptr;
        g_origScooterBrosOnFootGate = nullptr;
    }

    g_enterVehicleTask = nullptr;
    StateTracker::Instance().Reset();
}

} // namespace bsb::hooks
