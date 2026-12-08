/**
 * @file privacy_policy.cpp
 * @brief 剪贴板敏感内容过滤与策略代次管理实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "clipboard/privacy_policy.h"

#include "core/config.h"
#include "core/logger.h"

namespace quickclip::clipboard {

void PrivacyPolicy::UpdateFromConfig(const core::AppConfig& config) {
    SetPaused(config.paused);
    SetStrictMode(config.strictMode);
    SetExcludedApps(config.excludedApps);
}

void PrivacyPolicy::SetPaused(bool paused) {
    const bool previous = paused_.exchange(paused, std::memory_order_acq_rel);
    if (paused && !previous) {
        // 暂停瞬间递增代次，确保暂停前已入队但未落盘的在途任务被立即取消
        AdvanceEpoch();
    }
}

bool PrivacyPolicy::IsPaused() const noexcept {
    return paused_.load(std::memory_order_acquire);
}

void PrivacyPolicy::SetStrictMode(bool strictMode) {
    strictMode_.store(strictMode, std::memory_order_release);
}

void PrivacyPolicy::SetExcludedApps(const std::vector<std::string>& apps) {
    std::unordered_set<std::string> normalizedSet;
    normalizedSet.reserve(apps.size());
    for (const std::string& app : apps) {
        const std::string normalized = core::ConfigManager::NormalizeProcessName(app);
        if (!normalized.empty()) {
            normalizedSet.insert(normalized);
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    excludedApps_ = std::move(normalizedSet);
}

std::uint64_t PrivacyPolicy::AdvanceEpoch() noexcept {
    return epoch_.fetch_add(1, std::memory_order_acq_rel) + 1;
}

std::uint64_t PrivacyPolicy::CurrentEpoch() const noexcept {
    return epoch_.load(std::memory_order_acquire);
}

core::SkipReason PrivacyPolicy::Evaluate(const CapturePolicyContext& ctx) const {
    // 1. 自身回写抑制优先于普通捕获，防止递归触发历史记录变更
    if (ctx.isSelfWrite) {
        return core::SkipReason::SelfWriteSuppressed;
    }

    // 2. 用户暂停状态最先拦截
    if (paused_.load(std::memory_order_acquire)) {
        return core::SkipReason::Paused;
    }

    // 3. 系统级隐私标记具有最高优先级，不受用户严格模式或排除列表开关影响
    if (ctx.markers.hasExcludeMonitor) {
        return core::SkipReason::SystemExcludeMonitor;
    }
    if (ctx.markers.includeHistoryCorrupted) {
        // 标记结构损坏时按保守安全原则整次跳过
        return core::SkipReason::CorruptedPrivacyMarker;
    }
    if (ctx.markers.hasIncludeHistoryFlag && ctx.markers.includeHistoryValue == 0U) {
        return core::SkipReason::SystemExcludeHistory;
    }
    // 注意：ctx.markers.hasCloudUploadFlag / cloudUploadValue == 0 仅表示禁止云同步，
    // 根据 Windows 格式规范与第一阶段设计文档 5.1，不等同于禁止本地历史记录。

    // 4. 来源进程判定（禁止用前台窗口猜测来源；为空代表来源不明）
    const std::string normalizedOwner = core::ConfigManager::NormalizeProcessName(ctx.ownerProcessName);
    if (normalizedOwner.empty()) {
        if (strictMode_.load(std::memory_order_acquire)) {
            return core::SkipReason::StrictModeUnknownSource;
        }
        return core::SkipReason::None;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (excludedApps_.contains(normalizedOwner)) {
        return core::SkipReason::ExcludedApplication;
    }

    return core::SkipReason::None;
}

void PrivacyPolicy::RecordSkip(core::SkipReason reason) {
    if (reason == core::SkipReason::None) {
        return;
    }

    std::uint64_t currentCount = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        currentCount = ++skipCounts_[reason];
    }

    core::Logger::Instance().Log(
        core::LogLevel::Debug,
        {"privacy", core::SkipReasonToString(reason), -1, static_cast<std::int64_t>(currentCount)});
}

std::uint64_t PrivacyPolicy::GetSkipCount(core::SkipReason reason) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = skipCounts_.find(reason);
    return (it != skipCounts_.end()) ? it->second : 0;
}

}  // namespace quickclip::clipboard
