#pragma once

#include <Windows.h>
#include <cstdint>
#include <optional>
#include <string_view>

namespace bsb {

class PatternScanner {
public:
    // Scans executable sections of the given module (defaults to main executable)
    // using an IDA-style signature, e.g. "48 89 5C 24 ? 57 48 83 EC 20".
    static std::optional<std::uintptr_t> FindPattern(std::string_view idaPattern, HMODULE module = nullptr);
};

} // namespace bsb
