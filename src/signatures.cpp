#include "signatures.hpp"

#include "logger.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>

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

std::int32_t ParseOffset(const std::string& raw, std::int32_t fallback) {
    char* endPtr = nullptr;
    const long val = std::strtol(raw.c_str(), &endPtr, 0);
    return (endPtr != raw.c_str()) ? static_cast<std::int32_t>(val) : fallback;
}

} // namespace

Signatures& Signatures::Instance() {
    static Signatures instance;
    return instance;
}

void Signatures::Load(const std::filesystem::path& iniPath) {
    if (!std::filesystem::exists(iniPath)) {
        Logger::Instance().Info("signatures.ini not found; writing template for Phase 2 discovery.");
        SaveTemplate(iniPath);
        return;
    }

    std::ifstream file(iniPath);
    if (!file.is_open()) {
        Logger::Instance().Warn("Could not open signatures.ini; using built-in defaults.");
        return;
    }

    std::string section;
    std::string line;
    while (std::getline(file, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') {
            continue;
        }

        if (line.front() == '[' && line.back() == ']') {
            section = ToLower(Trim(line.substr(1, line.size() - 2)));
            continue;
        }

        const auto eqPos = line.find('=');
        if (eqPos == std::string::npos) {
            continue;
        }

        const std::string key = ToLower(Trim(line.substr(0, eqPos)));
        const std::string val = Trim(line.substr(eqPos + 1));

        SignatureEntry* target = nullptr;
        if (section == "scooterbroscall") {
            target = &scooterBrosCall;
        } else if (section == "forceexitvehicle") {
            target = &forceExitVehicle;
        } else if (section == "scooterbrosonfootgate") {
            target = &scooterBrosOnFootGate;
        } else if (section == "entervehicletask") {
            target = &enterVehicleTask;
        }

        if (!target) {
            continue;
        }

        if (key == "pattern") {
            target->pattern = val;
        } else if (key == "offset") {
            target->offset = ParseOffset(val, target->offset);
        }
    }

    Logger::Instance().Info("Loaded AOB signatures from signatures.ini.");
}

void Signatures::SaveTemplate(const std::filesystem::path& iniPath) const {
    std::ofstream file(iniPath, std::ios::trunc);
    if (!file.is_open()) {
        Logger::Instance().Warn("Failed to write signatures.ini template.");
        return;
    }

    file << "; Better Scooter Bros - AOB Signatures (Phase 2)\n"
         << "; Fill in IDA-style byte patterns (e.g. 48 89 5C 24 ? 57 48 83 EC 20)\n"
         << "; Leave Pattern empty to disable a hook safely.\n\n"
         << "[ScooterBrosCall]\n"
         << "Pattern=\n"
         << "Offset=0\n\n"
         << "[ForceExitVehicle]\n"
         << "Pattern=\n"
         << "Offset=0\n\n"
         << "[ScooterBrosOnFootGate]\n"
         << "Pattern=\n"
         << "Offset=0\n\n"
         << "[EnterVehicleTask]\n"
         << "Pattern=\n"
         << "Offset=0\n";
}

} // namespace bsb
