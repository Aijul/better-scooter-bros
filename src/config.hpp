#pragma once

#include <filesystem>

namespace bsb {

struct Config {
    bool enabled = true;
    bool allowManualExit = true;
    bool keepInteractionAvailable = true;
    bool debugLog = false;

    static Config& Instance();
    void Load(const std::filesystem::path& iniPath);
    void SaveDefault(const std::filesystem::path& iniPath) const;
};

} // namespace bsb
