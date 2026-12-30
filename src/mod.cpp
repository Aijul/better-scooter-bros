#include "mod.hpp"

#include "config.hpp"
#include "logger.hpp"
#include "signatures.hpp"
#include "hooks/scooter_bros_hooks.hpp"

#include <MinHook.h>

namespace bsb {

Mod& Mod::Instance() {
    static Mod instance;
    return instance;
}

void Mod::Initialize(HMODULE moduleHandle) {
    if (m_initialized.exchange(true)) {
        return;
    }

    m_moduleHandle = moduleHandle;

    char modulePath[MAX_PATH]{};
    if (GetModuleFileNameA(moduleHandle, modulePath, MAX_PATH) > 0) {
        m_moduleDir = std::filesystem::path(modulePath).parent_path();
    } else {
        m_moduleDir = std::filesystem::current_path();
    }

    Logger::Instance().Initialize(m_moduleDir / "BetterScooterBros.log");
    Logger::Instance().Info("Better Scooter Bros v0.1.0 initializing...");

    auto& config = Config::Instance();
    config.Load(m_moduleDir / "BetterScooterBros.ini");
    Logger::Instance().SetDebugEnabled(config.debugLog);

    Signatures::Instance().Load(m_moduleDir / "signatures.ini");

    if (!config.enabled) {
        Logger::Instance().Info("Mod is disabled in BetterScooterBros.ini. Skipping hook installation.");
        return;
    }

    if (MH_Initialize() != MH_OK) {
        Logger::Instance().Error("Failed to initialize MinHook.");
        return;
    }

    if (!hooks::InstallScooterBrosHooks()) {
        Logger::Instance().Warn("One or more Scooter Bros hooks were not installed (Phase 2 signatures pending or game updated).");
    } else {
        Logger::Instance().Info("All Scooter Bros hooks installed successfully.");
    }
}

void Mod::Shutdown() {
    if (!m_initialized.exchange(false)) {
        return;
    }

    hooks::RemoveScooterBrosHooks();
    MH_Uninitialize();

    Logger::Instance().Info("Better Scooter Bros shut down cleanly.");
    Logger::Instance().Shutdown();
}

} // namespace bsb
