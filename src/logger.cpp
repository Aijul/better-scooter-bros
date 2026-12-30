#include "logger.hpp"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace bsb {

Logger& Logger::Instance() {
    static Logger instance;
    return instance;
}

void Logger::Initialize(const std::filesystem::path& logPath) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stream.is_open()) {
        m_stream.close();
    }
    m_stream.open(logPath, std::ios::out | std::ios::trunc);
}

void Logger::Shutdown() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_stream.is_open()) {
        m_stream.flush();
        m_stream.close();
    }
}

void Logger::Info(std::string_view message) { Write("INFO", message); }
void Logger::Warn(std::string_view message) { Write("WARN", message); }
void Logger::Error(std::string_view message) { Write("ERROR", message); }

void Logger::Debug(std::string_view message) {
    if (m_debugEnabled) {
        Write("DEBUG", message);
    }
}

void Logger::Write(std::string_view level, std::string_view message) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_stream.is_open()) {
        return;
    }

    const auto now = std::chrono::system_clock::now();
    const std::time_t nowTime = std::chrono::system_clock::to_time_t(now);
    std::tm localTm{};
#ifdef _WIN32
    localtime_s(&localTm, &nowTime);
#else
    localtime_r(&nowTime, &localTm);
#endif

    std::ostringstream oss;
    oss << '[' << std::put_time(&localTm, "%Y-%m-%d %H:%M:%S") << "] [" << level << "] " << message << '\n';
    m_stream << oss.str();
    m_stream.flush();
}

} // namespace bsb
