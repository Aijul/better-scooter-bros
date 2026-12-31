#include "config.hpp"

#include "logger.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <string>

namespace bsb {

namespace {

std::string Trim(std::string value) {
    auto notSpace = [](unsigned char ch) { return !std::isspace(ch); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), notSpace));
    value.erase(std::find_if(value.rbegin(), value.rend(), notSpace).base(), value.end());
    return value;
}

std::string ToLower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}

bool ParseBool(const std::string& raw, bool fallback) {
    const std::string lower = ToLower(Trim(raw));
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") return true;
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off") return false;
    return fallback;
}

} // namespace

Config& Config::Instance() {
    static Config instance;
    return instance;
}

void Config::Load(const std::filesystem::path& iniPath) {
    if (!std::filesystem::exists(iniPath)) {
        Logger::Instance().Info("Config file not found; writing default BetterScooterBros.ini.");
        SaveDefault(iniPath);
        return;
    }

    std::ifstream file(iniPath);
    if (!file.is_open()) {
        Logger::Instance().Warn("Could not open config file; using defaults.");
        return;
    }

    std::string line;
    while (std::getline(file, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') {
            continue;
        }

        const auto eqPos = line.find('=');
        if (eqPos == std::string::npos) {
            continue;
        }

        const std::string key = ToLower(Trim(line.substr(0, eqPos)));
        const std::string val = Trim(line.substr(eqPos + 1));

        if (key == "enabled") {
            enabled = ParseBool(val, enabled);
        } else if (key == "debuglog") {
            debugLog = ParseBool(val, debugLog);
        } else if (key == "onlywheninsidevehicle") {
            onlyWhenInsideVehicle = ParseBool(val, onlyWhenInsideVehicle);
        } else if (key == "autoentervehicleoncall") {
            autoEnterVehicleOnCall = ParseBool(val, autoEnterVehicleOnCall);
        } else if (key == "stayinvehicleduringrepair") {
            stayInVehicleDuringRepair = ParseBool(val, stayInVehicleDuringRepair);
        }
    }

    Logger::Instance().Info("Configuration loaded.");
}

void Config::SaveDefault(const std::filesystem::path& iniPath) const {
    std::ofstream file(iniPath, std::ios::trunc);
    if (!file.is_open()) {
        Logger::Instance().Warn("Failed to create default BetterScooterBros.ini.");
        return;
    }

    file << "; Better Scooter Bros Configuration\n\n"
         << "[General]\n"
         << "Enabled=true\n"
         << "DebugLog=false\n\n"
         << "[VehicleBehavior]\n"
         << "; Only keep or warp the player into a vehicle when already inside one when calling Scooter Bros\n"
         << "OnlyWhenInsideVehicle=true\n"
         << "; Automatically enter the newly delivered vehicle when calling Scooter Bros\n"
         << "AutoEnterVehicleOnCall=true\n"
         << "; Prevent the character from being forced out of the car when fixing it from inside\n"
         << "StayInVehicleDuringRepair=true\n";
}

} // namespace bsb
