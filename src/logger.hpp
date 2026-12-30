#pragma once

#include <filesystem>
#include <fstream>
#include <mutex>
#include <string_view>

namespace bsb {

class Logger {
public:
    static Logger& Instance();

    void Initialize(const std::filesystem::path& logPath);
    void Shutdown();

    void SetDebugEnabled(bool enabled) { m_debugEnabled = enabled; }

    void Info(std::string_view message);
    void Warn(std::string_view message);
    void Error(std::string_view message);
    void Debug(std::string_view message);

private:
    Logger() = default;
    void Write(std::string_view level, std::string_view message);

    std::mutex m_mutex;
    std::ofstream m_stream;
    bool m_debugEnabled = false;
};

} // namespace bsb
