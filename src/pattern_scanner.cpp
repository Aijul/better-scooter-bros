#include "pattern_scanner.hpp"

#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

namespace bsb {

namespace {

struct PatternByte {
    std::uint8_t value = 0;
    bool wildcard = false;
};

std::vector<PatternByte> ParsePattern(std::string_view idaPattern) {
    std::vector<PatternByte> bytes;
    std::istringstream iss{std::string(idaPattern)};
    std::string token;

    while (iss >> token) {
        if (token == "?" || token == "??") {
            bytes.push_back({0, true});
        } else {
            char* endPtr = nullptr;
            const unsigned long parsed = std::strtoul(token.c_str(), &endPtr, 16);
            if (endPtr != token.c_str()) {
                bytes.push_back({static_cast<std::uint8_t>(parsed & 0xFF), false});
            }
        }
    }

    return bytes;
}

} // namespace

std::optional<std::uintptr_t> PatternScanner::FindPattern(std::string_view idaPattern, HMODULE module) {
    if (idaPattern.empty()) {
        return std::nullopt;
    }

    const auto pattern = ParsePattern(idaPattern);
    if (pattern.empty()) {
        return std::nullopt;
    }

    if (!module) {
        module = GetModuleHandleA(nullptr);
        if (!module) {
            return std::nullopt;
        }
    }

    const auto* base = reinterpret_cast<const std::uint8_t*>(module);
    const auto* dosHeader = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dosHeader->e_magic != IMAGE_DOS_SIGNATURE) {
        return std::nullopt;
    }

    const auto* ntHeaders = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dosHeader->e_lfanew);
    if (ntHeaders->Signature != IMAGE_NT_SIGNATURE) {
        return std::nullopt;
    }

    const auto* section = IMAGE_FIRST_SECTION(ntHeaders);
    const WORD sectionCount = ntHeaders->FileHeader.NumberOfSections;

    for (WORD i = 0; i < sectionCount; ++i, ++section) {
        if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) {
            continue;
        }

        const std::uint8_t* start = base + section->VirtualAddress;
        const std::size_t size = section->Misc.VirtualSize;
        if (size < pattern.size()) {
            continue;
        }

        const std::size_t scanLimit = size - pattern.size();
        for (std::size_t offset = 0; offset <= scanLimit; ++offset) {
            bool matched = true;
            for (std::size_t j = 0; j < pattern.size(); ++j) {
                if (!pattern[j].wildcard && start[offset + j] != pattern[j].value) {
                    matched = false;
                    break;
                }
            }
            if (matched) {
                return reinterpret_cast<std::uintptr_t>(start + offset);
            }
        }
    }

    return std::nullopt;
}

} // namespace bsb
