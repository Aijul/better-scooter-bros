#include "state_tracker.hpp"

#include "logger.hpp"

#include <string>

namespace bsb {

namespace {

const char* StateToString(ServiceState state) {
    switch (state) {
    case ServiceState::Idle: return "Idle";
    case ServiceState::Called: return "Called";
    case ServiceState::Arrived: return "Arrived";
    case ServiceState::Interacting: return "Interacting";
    case ServiceState::Repairing: return "Repairing";
    default: return "Unknown";
    }
}

} // namespace

StateTracker& StateTracker::Instance() {
    static StateTracker instance;
    return instance;
}

void StateTracker::OnCallStarted(void* targetVehicle, bool playerWasInVehicle) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_state = ServiceState::Called;
    m_targetVehicle = targetVehicle;
    m_wasPlayerInVehicleOnCall = playerWasInVehicle;
    Logger::Instance().Debug("Scooter Bros state -> Called.");
}

void StateTracker::OnServiceStateChanged(ServiceState newState) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_state != newState) {
        m_state = newState;
        Logger::Instance().Debug(std::string("Scooter Bros state -> ") + StateToString(newState));
    }
    if (newState == ServiceState::Idle) {
        m_targetVehicle = nullptr;
        m_wasPlayerInVehicleOnCall = false;
    }
}

void StateTracker::OnManualExitInput(bool active) {
    m_manualExitActive.store(active, std::memory_order_relaxed);
}

void StateTracker::Reset() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_state = ServiceState::Idle;
    m_targetVehicle = nullptr;
    m_wasPlayerInVehicleOnCall = false;
    m_manualExitActive.store(false, std::memory_order_relaxed);
    Logger::Instance().Debug("Scooter Bros state reset to Idle.");
}

bool StateTracker::IsServiceActive() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state != ServiceState::Idle;
}

bool StateTracker::WasPlayerInVehicleOnCall() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_wasPlayerInVehicleOnCall;
}

bool StateTracker::IsManualExitActive() const {
    return m_manualExitActive.load(std::memory_order_relaxed);
}

void* StateTracker::GetTargetVehicle() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_targetVehicle;
}

ServiceState StateTracker::GetState() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state;
}

} // namespace bsb
