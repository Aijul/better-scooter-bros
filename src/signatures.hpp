#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace bsb {

struct SignatureEntry {
    std::string pattern;
    std::int32_t offset = 0; // Optional byte offset applied after pattern match
};

struct Signatures {
    SignatureEntry scooterBrosCall;
    SignatureEntry forceExitVehicle;
    SignatureEntry scooterBrosOnFootGate;
    SignatureEntry enterVehicleTask;

    static Signatures& Instance();
    void Load(const std::filesystem::path& iniPath);
    void SaveTemplate(const std::filesystem::path& iniPath) const;
};

} // namespace bsb
