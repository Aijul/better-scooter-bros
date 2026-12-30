#pragma once

#include <Windows.h>
#include <atomic>
#include <filesystem>

namespace bsb {

class Mod {
public:
    static Mod& Instance();

    void Initialize(HMODULE moduleHandle);
    void Shutdown();

    const std::filesystem::path& GetModuleDirectory() const { return m_moduleDir; }

private:
    Mod() = default;

    std::atomic<bool> m_initialized{false};
    HMODULE m_moduleHandle = nullptr;
    std::filesystem::path m_moduleDir;
};

} // namespace bsb
