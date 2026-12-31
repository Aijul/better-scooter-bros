#pragma once

#include <cstdint>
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

    // [Advanced]
    // Optional JOAAT32 hash of the Scooter Bros script thread (0 = auto-detect heuristic).
    std::uint32_t scooterBrosScriptHash = 0;

    static Config& Instance();
    void Load(const std::filesystem::path& iniPath);
    void SaveDefault(const std::filesystem::path& iniPath) const;
};

} // namespace bsb
