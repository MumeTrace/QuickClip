/**
 * @file privacy_policy.h
 * @brief 剪贴板敏感内容过滤与策略代次管理模块
 * @details 严格落实第一阶段设计文档 5.1 与第二阶段 4.1 隐私规则：
 *          1. 先判暂停、再判系统排除标记、再判来源进程，不拿前台窗口猜来源；
 *          2. ExcludeClipboardContentFromMonitorProcessing 或 CanIncludeInClipboardHistory==0
 *             以及标记损坏时一律整次跳过；禁止云同步标记不等同禁止本地历史；
 *          3. 暂停或清空历史时递增策略代次，在途后台任务提交前核对代次并及时取消；
 *          4. 跳过项仅累计原因码与计数，绝不落盘、不生成摘要、不记录正文。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/models.h"

namespace quickclip::clipboard {

/**
 * @brief 剪贴板锁内读取到的系统隐私标记快照
 */
struct PrivacyMarkerSnapshot {
    /** 是否存在 ExcludeClipboardContentFromMonitorProcessing 格式 */
    bool hasExcludeMonitor = false;
    /** 是否存在 CanIncludeInClipboardHistory 格式 */
    bool hasIncludeHistoryFlag = false;
    /** CanIncludeInClipboardHistory 的 DWORD 原始值（存在且未损坏时有效） */
    std::uint32_t includeHistoryValue = 1;
    /** CanIncludeInClipboardHistory 数据是否损坏（如句柄为空或长度不等于 4 字节） */
    bool includeHistoryCorrupted = false;
    /** 是否存在 CanUploadClipboardContentToCloud 格式（仅作记录，不影响本地历史） */
    bool hasCloudUploadFlag = false;
    /** CanUploadClipboardContentToCloud 的 DWORD 值 */
    std::uint32_t cloudUploadValue = 1;
};

/**
 * @brief 剪贴板捕获前置检查上下文
 */
struct CapturePolicyContext {
    /** 系统隐私标记快照 */
    PrivacyMarkerSnapshot markers;
    /** 剪贴板拥有者进程名（由 GetClipboardOwner 查得，未知时为空，绝不拿前台窗口猜测） */
    std::string ownerProcessName;
    /** 是否检测到进程内一次性自写抑制标记 */
    bool isSelfWrite = false;
};

/**
 * @brief 线程安全的隐私策略评估器与代次/跳过统计管理器
 */
class PrivacyPolicy {
public:
    /**
     * @brief 构造默认隐私策略实例
     */
    PrivacyPolicy() = default;

    /**
     * @brief 从应用配置同步暂停开关、严格模式与排除应用列表
     *
     * @param config 应用配置
     */
    void UpdateFromConfig(const core::AppConfig& config);

    /**
     * @brief 设置暂停记录状态；切换为暂停时递增策略代次以取消在途任务
     *
     * @param paused true 暂停记录；false 恢复记录
     */
    void SetPaused(bool paused);

    /**
     * @brief 获取当前是否处于暂停记录状态
     *
     * @return true 已暂停
     */
    bool IsPaused() const noexcept;

    /**
     * @brief 设置严格模式（跳过来源不明的复制）
     *
     * @param strictMode 是否开启严格模式
     */
    void SetStrictMode(bool strictMode);

    /**
     * @brief 更新排除应用进程名列表
     *
     * @param apps 进程名列表
     */
    void SetExcludedApps(const std::vector<std::string>& apps);

    /**
     * @brief 手动递增策略代次（例如清空历史时调用，令所有在途捕获任务作废）
     *
     * @return std::uint64_t 递增后的新策略代次
     */
    std::uint64_t AdvanceEpoch() noexcept;

    /**
     * @brief 获取当前策略代次
     *
     * @return std::uint64_t 当前策略代次
     */
    std::uint64_t CurrentEpoch() const noexcept;

    /**
     * @brief 评估当前剪贴板更新是否允许捕获
     *
     * @param ctx 锁内采集的标记与来源上下文
     * @return core::SkipReason 返回 SkipReason::None 表示允许捕获，否则返回具体跳过原因
     */
    core::SkipReason Evaluate(const CapturePolicyContext& ctx) const;

    /**
     * @brief 累加一次跳过原因计数并输出脱敏调试日志
     *
     * @param reason 跳过原因码
     */
    void RecordSkip(core::SkipReason reason);

    /**
     * @brief 获取指定跳过原因的累计次数（供测试与状态诊断使用）
     *
     * @param reason 跳过原因码
     * @return std::uint64_t 累计跳过次数
     */
    std::uint64_t GetSkipCount(core::SkipReason reason) const;

private:
    /** 暂停开关 */
    std::atomic<bool> paused_{false};
    /** 严格模式开关 */
    std::atomic<bool> strictMode_{false};
    /** 单调递增的策略代次，用于取消暂停/清空前的在途后台任务 */
    std::atomic<std::uint64_t> epoch_{1};

    /** 保护排除应用集合与统计计数的互斥锁 */
    mutable std::mutex mutex_;
    /** 归一化小写后的排除应用进程名集合 */
    std::unordered_set<std::string> excludedApps_;
    /** 各跳过原因码累计次数统计表 */
    std::unordered_map<core::SkipReason, std::uint64_t> skipCounts_;
};

}  // namespace quickclip::clipboard
