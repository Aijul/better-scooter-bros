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
    // JOAAT32 hash of the Scooter Bros script thread (verified 1.0.2.1: 0xAD7C5F4A).
    std::uint32_t scooterBrosScriptHash = 0xAD7C5F4Au;

    static Config& Instance();
    void Load(const std::filesystem::path& iniPath);
    void SaveDefault(const std::filesystem::path& iniPath) const;
};

} // namespace bsb
