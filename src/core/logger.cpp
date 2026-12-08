/**
 * @file logger.cpp
 * @brief QuickClip 结构化脱敏日志器实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "core/logger.h"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace quickclip::core {

Logger& Logger::Instance() noexcept {
    static Logger instance;
    return instance;
}

Logger::~Logger() {
    Shutdown();
}

void Logger::Initialize(const std::filesystem::path& logFilePath) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (fileStream_.is_open()) {
        fileStream_.close();
    }

    std::error_code ec;
    if (logFilePath.has_parent_path()) {
        std::filesystem::create_directories(logFilePath.parent_path(), ec);
    }

    // 以追加模式打开日志文件；若磁盘无权限则静默降级，不阻断主程序启动
    fileStream_.open(logFilePath, std::ios::out | std::ios::app);
}

void Logger::SetSink(LogSink sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    sink_ = std::move(sink);
}

void Logger::Log(LogLevel level, const MetricLogEvent& event) {
    const auto now = std::chrono::system_clock::now();
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t nowTime = std::chrono::system_clock::to_time_t(now);

    std::tm utcTm{};
#ifdef _WIN32
    gmtime_s(&utcTm, &nowTime);
#else
    gmtime_r(&nowTime, &utcTm);
#endif

    // 严格仅序列化时间戳、级别、模块、原因码、耗时和计数，绝不输出敏感正文或哈希
    std::ostringstream oss;
    oss << std::put_time(&utcTm, "%Y-%m-%dT%H:%M:%S")
        << '.' << std::setw(3) << std::setfill('0') << nowMs.count() << "Z"
        << " [" << LevelToString(level) << "]"
        << " module=" << event.module
        << " reason=" << event.reasonCode;

    if (event.durationUs >= 0) {
        oss << " duration_us=" << event.durationUs;
    }
    if (event.count >= 0) {
        oss << " count=" << event.count;
    }

    const std::string line = oss.str();

    std::lock_guard<std::mutex> lock(mutex_);
    if (fileStream_.is_open()) {
        fileStream_ << line << '\n';
        fileStream_.flush();
    }
    if (sink_) {
        sink_(line);
    }
}

void Logger::Shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (fileStream_.is_open()) {
        fileStream_.flush();
        fileStream_.close();
    }
}

const char* Logger::LevelToString(LogLevel level) noexcept {
    switch (level) {
        case LogLevel::Debug:
            return "DEBUG";
        case LogLevel::Info:
            return "INFO";
        case LogLevel::Warn:
            return "WARN";
        case LogLevel::Error:
            return "ERROR";
        default:
            return "INFO";
    }
}

}  // namespace quickclip::core
