#pragma once

#include <filesystem>

namespace bsb {

struct Config {
    // [General]
    bool enabled = true;
    bool debugLog = false;

    // [VehicleBehavior]
    bool onlyWhenInsideVehicle = true;
    bool autoEnterVehicleOnCall = false;
    bool stayInVehicleDuringRepair = true;
    bool allowManualExit = true;

    // [Interaction]
    bool keepInteractionAvailable = true;

    static Config& Instance();
    void Load(const std::filesystem::path& iniPath);
    void SaveDefault(const std::filesystem::path& iniPath) const;
};

} // namespace bsb
