/**
 * @file logger.h
 * @brief QuickClip 结构化脱敏日志器接口
 * @details 严格遵循第二阶段设计文档 2.2 隐私约定：
 *          日志仅记录时间戳、级别、模块、原因码、耗时（微秒）与数值计数，
 *          在接口设计上彻底杜绝写入剪贴板正文、搜索词或内容哈希。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>

namespace quickclip::core {

/**
 * @brief 日志级别枚举
 */
enum class LogLevel {
    /** 调试事件 */
    Debug = 0,
    /** 常规信息 */
    Info = 1,
    /** 警告与可恢复降级 */
    Warn = 2,
    /** 模块异常与错误 */
    Error = 3
};

/**
 * @brief 脱敏结构化日志事件记录，仅允许原因码与数值指标
 */
struct MetricLogEvent {
    /** 所属模块标识（如 "clipboard" / "storage" / "hotkey"） */
    std::string_view module;
    /** 静态事件或原因码（如 "CAPTURE_SKIPPED" / "CLIPBOARD_BUSY"） */
    std::string_view reasonCode;
    /** 耗时（微秒），无耗时统计时为 -1 */
    std::int64_t durationUs = -1;
    /** 数值计数（如字节数、重试次数或影响行数），无计数时为 -1 */
    std::int64_t count = -1;
};

/**
 * @brief 线程安全的全局脱敏日志器单例
 */
class Logger {
public:
    /** 自定义日志接收回调（用于单元测试断言日志脱敏与输出） */
    using LogSink = std::function<void(const std::string& formattedLine)>;

    /**
     * @brief 获取全局日志器实例
     *
     * @return Logger& 全局单例引用
     */
    static Logger& Instance() noexcept;

    /**
     * @brief 初始化日志文件输出路径（位于受管目录 %AppData%\QuickClip\logs\）
     *
     * @param logFilePath 日志文件完整路径
     */
    void Initialize(const std::filesystem::path& logFilePath);

    /**
     * @brief 设置自定义测试接收器，传空函数可清除
     *
     * @param sink 日志回调
     */
    void SetSink(LogSink sink);

    /**
     * @brief 写入一条结构化脱敏日志事件
     *
     * @param level 日志级别
     * @param event 仅含模块、原因码、耗时与计数的结构化事件
     */
    void Log(LogLevel level, const MetricLogEvent& event);

    /**
     * @brief 关闭日志文件句柄，确保退出前刷新落盘
     */
    void Shutdown();

private:
    Logger() = default;
    ~Logger();

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    /**
     * @brief 将日志级别转换为固定宽度字符串
     *
     * @param level 日志级别
     * @return 级别文本
     */
    static const char* LevelToString(LogLevel level) noexcept;

    /** 互斥锁，保证多线程日志行顺序完整 */
    std::mutex mutex_;
    /** 日志文件输出流 */
    std::ofstream fileStream_;
    /** 可选日志回调 */
    LogSink sink_;
};

}  // namespace quickclip::core
