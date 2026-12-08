/**
 * @file exceptions.h
 * @brief QuickClip 统一异常体系定义
 * @details 严格按照需求与设计文档第 4 节定义各模块边界异常类型，
 *          由顶层事件循环统一捕获、记录原因码并执行优雅降级，防止后台进程闪退。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <stdexcept>
#include <string>

namespace quickclip::core {

/**
 * @brief 模块统一错误码枚举，用于脱敏日志记录与状态提示
 */
enum class ErrorCode {
    /** 未知错误 */
    Unknown = 0,
    /** 剪贴板被其他进程独占占用 */
    ClipboardBusy = 1001,
    /** 剪贴板数据格式不支持或数据损坏 */
    InvalidClipboardData = 1002,
    /** 全局快捷键注册冲突或钩子安装失败 */
    HotkeyRegistrationFailed = 2001,
    /** SQLite 存储操作失败或版本不兼容 */
    StorageFailure = 3001,
    /** 磁盘剩余空间不足 */
    DiskSpaceInsufficient = 3002,
    /** 本地缓存文件缺失或已失效 */
    CacheFileMissing = 3003,
    /** 已存在同用户的 QuickClip 运行实例 */
    AlreadyRunning = 4001
};

/**
 * @brief 将错误码转换为可读的英文原因码标识
 *
 * @param code 错误码枚举值
 * @return 对应的静态字符串常量
 */
const char* ErrorCodeToString(ErrorCode code) noexcept;

/**
 * @brief QuickClip 异常基类
 */
class QuickClipException : public std::runtime_error {
public:
    /**
     * @brief 构造基础异常实例
     *
     * @param code 错误码
     * @param message 错误描述（仅限诊断信息，禁止包含剪贴板正文）
     */
    QuickClipException(ErrorCode code, const std::string& message);

    /**
     * @brief 获取异常对应的错误码
     *
     * @return ErrorCode 错误码枚举
     */
    ErrorCode Code() const noexcept;

private:
    /** 异常错误码 */
    ErrorCode code_;
};

/**
 * @brief 剪贴板占用异常：OpenClipboard 多次退避重试后仍失败时抛出
 */
class ClipboardBusyException final : public QuickClipException {
public:
    /**
     * @brief 构造剪贴板占用异常
     *
     * @param message 错误描述
     */
    explicit ClipboardBusyException(const std::string& message);
};

/**
 * @brief 格式不支持或数据损坏异常：空句柄、无终止符、孤立代理项等场景抛出
 */
class InvalidClipboardDataException final : public QuickClipException {
public:
    /**
     * @brief 构造非法剪贴板数据异常
     *
     * @param message 错误描述
     */
    explicit InvalidClipboardDataException(const std::string& message);
};

/**
 * @brief 快捷键注册冲突异常：热键被系统或其他应用抢占时抛出
 */
class HotkeyRegistrationException final : public QuickClipException {
public:
    /**
     * @brief 构造快捷键注册异常
     *
     * @param message 错误描述
     */
    explicit HotkeyRegistrationException(const std::string& message);
};

/**
 * @brief 数据存储异常：SQLite 锁超时、损坏或结构版本高于当前支持版本时抛出
 */
class StorageException : public QuickClipException {
public:
    /**
     * @brief 构造存储异常
     *
     * @param message 错误描述
     * @param code 错误码，默认为 StorageFailure
     */
    explicit StorageException(const std::string& message, ErrorCode code = ErrorCode::StorageFailure);
};

/**
 * @brief 磁盘空间不足异常：写入数据库或缓存时检测到空间不足抛出
 */
class DiskSpaceException final : public StorageException {
public:
    /**
     * @brief 构造磁盘空间不足异常
     *
     * @param message 错误描述
     */
    explicit DiskSpaceException(const std::string& message);
};

/**
 * @brief 缓存文件缺失异常：回填图片或文件时对应的受管缓存文件不存在
 */
class CacheFileMissingException final : public QuickClipException {
public:
    /**
     * @brief 构造缓存文件缺失异常
     *
     * @param message 错误描述
     */
    explicit CacheFileMissingException(const std::string& message);
};

/**
 * @brief 多实例启动冲突异常：同用户范围内已有运行中的实例
 */
class AlreadyRunningException final : public QuickClipException {
public:
    /**
     * @brief 构造多实例冲突异常
     *
     * @param message 错误描述
     */
    explicit AlreadyRunningException(const std::string& message);
};

}  // namespace quickclip::core
