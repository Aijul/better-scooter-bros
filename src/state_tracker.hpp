#pragma once

#include <atomic>
#include <mutex>

namespace bsb {

enum class ServiceState {
    Idle,
    Called,
    Arrived,
    Interacting,
    Repairing
};

class StateTracker {
public:
    static StateTracker& Instance();

    void OnCallStarted(void* targetVehicle, bool playerWasInVehicle);
    void OnServiceStateChanged(ServiceState newState);
    void OnManualExitInput(bool active);
    void Reset();

    bool IsServiceActive() const;
    bool WasPlayerInVehicleOnCall() const;
    bool IsManualExitActive() const;
    void* GetTargetVehicle() const;
    ServiceState GetState() const;

private:
    StateTracker() = default;

    mutable std::mutex m_mutex;
    ServiceState m_state = ServiceState::Idle;
    void* m_targetVehicle = nullptr;
    bool m_wasPlayerInVehicleOnCall = false;
    std::atomic<bool> m_manualExitActive{false};
};

} // namespace bsb
