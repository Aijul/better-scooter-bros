#include "hooks/scooter_bros_hooks.hpp"

#include "config.hpp"
#include "logger.hpp"
#include "pattern_scanner.hpp"

#include <MinHook.h>
#include <cstdint>
#include <string>
#include <string_view>

namespace bsb::hooks {

namespace {

// Phase 2 TODO: Populate these AOB signatures once GTA 6 PC binary analysis is complete.
constexpr std::string_view kForceExitVehiclePattern = "";
constexpr std::string_view kScooterBrosOnFootGatePattern = "";

using ForceExitVehicleFn = void(__fastcall*)(void* ped, void* vehicle, std::uint32_t exitFlags);
using ScooterBrosOnFootGateFn = bool(__fastcall*)(void* serviceContext, void* ped);

ForceExitVehicleFn g_origForceExitVehicle = nullptr;
ScooterBrosOnFootGateFn g_origScooterBrosOnFootGate = nullptr;

void* g_forceExitTarget = nullptr;
void* g_onFootGateTarget = nullptr;

// Phase 2/3 TODO: Replace with real Scooter Bros active-session detection.
bool IsScooterBrosServiceActive() {
    return false;
}

void __fastcall DetourForceExitVehicle(void* ped, void* vehicle, std::uint32_t exitFlags) {
    const auto& cfg = Config::Instance();
    if (cfg.enabled && IsScooterBrosServiceActive()) {
        // Phase 3 TODO: Distinguish scripted Scooter Bros forced exit from manual player exit input.
        Logger::Instance().Debug("Suppressed scripted forced vehicle exit during Scooter Bros interaction.");
        return;
    }

    if (g_origForceExitVehicle) {
        g_origForceExitVehicle(ped, vehicle, exitFlags);
    }
}

bool __fastcall DetourScooterBrosOnFootGate(void* serviceContext, void* ped) {
    const auto& cfg = Config::Instance();
    if (cfg.enabled && cfg.keepInteractionAvailable && IsScooterBrosServiceActive()) {
        Logger::Instance().Debug("Bypassed Scooter Bros on-foot requirement while player is inside vehicle.");
        return true;
    }

    return g_origScooterBrosOnFootGate ? g_origScooterBrosOnFootGate(serviceContext, ped) : false;
}

bool InstallSingleHook(std::string_view name, std::string_view pattern, void* detour, void** original, void*& outTarget) {
    if (pattern.empty()) {
        Logger::Instance().Warn(std::string("Signature for ") + std::string(name) + " is not configured yet (Phase 2).");
        return false;
    }

    const auto match = PatternScanner::FindPattern(pattern);
    if (!match.has_value()) {
        Logger::Instance().Error(std::string("Pattern scan failed for ") + std::string(name) + ".");
        return false;
    }

    outTarget = reinterpret_cast<void*>(*match);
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
    const bool exitHookOk = InstallSingleHook(
        "ForceExitVehicle",
        kForceExitVehiclePattern,
        reinterpret_cast<void*>(&DetourForceExitVehicle),
        reinterpret_cast<void**>(&g_origForceExitVehicle),
        g_forceExitTarget);

    const bool gateHookOk = InstallSingleHook(
        "ScooterBrosOnFootGate",
        kScooterBrosOnFootGatePattern,
        reinterpret_cast<void*>(&DetourScooterBrosOnFootGate),
        reinterpret_cast<void**>(&g_origScooterBrosOnFootGate),
        g_onFootGateTarget);

    return exitHookOk && gateHookOk;
}

void RemoveScooterBrosHooks() {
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
}

} // namespace bsb::hooks
