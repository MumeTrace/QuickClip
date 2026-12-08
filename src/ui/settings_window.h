/**
 * @file settings_window.h
 * @brief QuickClip 原生 ImGui 设置中心视图控制器
 * @details 严格对齐第一阶段设计文档 2.2 节与设置界面原型（prototype/设置界面原型.html）：
 *          - 宽窗口（>560px）左侧导航 + 右侧内容，窄窗口（<=560px）分类移至顶部；
 *          - 顶部常驻记录状态（正在记录 / 已暂停），切换分类不重置页内草稿；
 *          - 三大分类：存储与上限（双限额预估与二次确认、清空历史含置顶确认）、
 *            设置（暂停/严格模式/排除应用/首选热键切换/恢复默认确认）、关于（版本与数据路径）。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/models.h"
#include "storage/sqlite_storage.h"

namespace quickclip::ui {

/**
 * @brief 设置中心与上层应用的业务交互回调集合
 */
struct SettingsActions {
    /** 应用新的历史条数与字节配额（返回是否应用成功及淘汰条数） */
    std::function<bool(std::uint32_t maxCount, std::uint64_t maxBytes, std::uint64_t& outEvicted)> onApplyLimits;
    /** 清空历史记录（参数：是否包含置顶项） */
    std::function<void(bool includePinned)> onClearHistory;
    /** 设置暂停记录开关 */
    std::function<void(bool paused)> onSetPaused;
    /** 设置严格模式开关 */
    std::function<void(bool strictMode)> onSetStrictMode;
    /** 保存排除应用进程名列表 */
    std::function<void(const std::vector<std::string>& apps)> onSetExcludedApps;
    /** 切换首选快捷键（如 "Win+V" / "Ctrl+Alt+V"），返回最新状态提示 */
    std::function<std::string(std::string_view primaryHotkey)> onChangePrimaryHotkey;
    /** 恢复默认设置（重置上限、隐私配置与快捷键，保留现有历史） */
    std::function<void()> onResetDefaults;
    /** 返回主剪贴板历史列表视图 */
    std::function<void()> onBackToClipboard;
};

/**
 * @brief 设置中心导航分类枚举
 */
enum class SettingsTab {
    /** 存储与上限（默认打开） */
    StorageAndLimits = 0,
    /** 设置（隐私、排除应用、快捷键、恢复默认） */
    GeneralAndPrivacy = 1,
    /** 关于 */
    About = 2
};

/**
 * @brief QuickClip 原生 ImGui 设置界面控制器
 */
class SettingsWindow {
public:
    /**
     * @brief 构造设置界面视图控制器
     *
     * @param storage 存储管理器引用（用于读取实时统计与预估淘汰）
     * @param actions 业务交互回调集合
     */
    SettingsWindow(storage::SqliteStorage& storage, SettingsActions actions);

    /**
     * @brief 从当前应用配置同步表单草稿值（打开设置或恢复默认后调用）
     *
     * @param config 当前应用配置
     * @param activeHotkey 当前实际生效的热键
     * @param hotkeyNotice 当前热键接管或冲突状态说明
     */
    void SyncFromConfig(const core::AppConfig& config,
                        std::string activeHotkey,
                        std::string hotkeyNotice);

    /**
     * @brief 仅同步实时热键与暂停状态（不覆盖用户正在编辑的上限或排除应用草稿）
     *
     * @param paused 当前是否暂停
     * @param activeHotkey 当前生效热键
     * @param hotkeyNotice 当前热键状态说明
     */
    void SyncLiveStatus(bool paused, std::string activeHotkey, std::string hotkeyNotice);

    /**
     * @brief 标记需要刷新存储用量与预估结果
     */
    void MarkDirty() noexcept;

    /**
     * @brief 打开设置页时默认切至“存储与上限”分类
     */
    void OpenDefaultTab() noexcept;

    /**
     * @brief 查询当前是否有模态确认框打开（用于防止窗口失焦误隐藏）
     *
     * @return true 正在显示二次确认框
     */
    bool HasActiveModal() const noexcept;

    /**
     * @brief 渲染设置中心完整 ImGui 界面
     */
    void Render();

    /**
     * @brief 将多行排除应用文本解析为归一化且去重的进程名列表（每行一个进程名，供单测验证）
     *
     * @param multilineText 多行输入文本（支持 LF 或 CRLF）
     * @return std::vector<std::string> 小写归一化且去重后的进程名列表
     */
    static std::vector<std::string> ParseExcludedAppsMultiline(std::string_view multilineText);

private:
    /** 二次确认模态框类型 */
    enum class ConfirmModalKind {
        None = 0,
        ApplyLimits = 1,
        ClearHistory = 2,
        ResetDefaults = 3
    };

    /**
     * @brief 渲染“存储与上限”分类内容
     */
    void RenderStorageTab();

    /**
     * @brief 渲染“设置”（隐私、排除应用、热键、恢复默认）分类内容
     */
    void RenderGeneralTab();

    /**
     * @brief 渲染“关于”分类内容
     */
    void RenderAboutTab();

    /**
     * @brief 渲染统一的二次确认模态框
     */
    void RenderConfirmModal();

    /** 存储层引用 */
    storage::SqliteStorage& storage_;
    /** 业务交互回调 */
    SettingsActions actions_;

    /** 当前激活分类（默认存储与上限） */
    SettingsTab activeTab_ = SettingsTab::StorageAndLimits;
    /** 实时存储统计 */
    core::StorageStats stats_;
    /** 是否需要刷新统计 */
    bool dirty_ = true;

    /** 存储限额表单草稿：历史上限（条） */
    int draftMaxCount_ = static_cast<int>(core::kDefaultMaxHistoryCount);
    /** 存储限额表单草稿：缓存配额（MiB） */
    int draftQuotaMiB_ = static_cast<int>(core::kDefaultMaxCacheBytes / (1024ULL * 1024ULL));
    /** 当前已生效配额（MiB，用于进度条分母） */
    std::uint64_t appliedQuotaBytes_ = core::kDefaultMaxCacheBytes;
    /** 清空历史是否同时删除置顶记录（默认关闭） */
    bool clearIncludePinned_ = false;

    /** 实时暂停状态 */
    bool paused_ = false;
    /** 实时严格模式开关 */
    bool strictMode_ = false;
    /** 首选快捷键下标：0 = Win+V，1 = Ctrl+Alt+V */
    int primaryHotkeyIndex_ = 0;
    /** 排除应用多行输入缓冲区 */
    std::array<char, 2048> excludedAppsBuffer_{};
    /** 受管数据目录显示路径 */
    std::string dataDirDisplay_;
    /** 当前生效热键文本 */
    std::string activeHotkey_;
    /** 当前热键接管或冲突说明 */
    std::string hotkeyNotice_;
    /** 操作反馈状态消息 */
    std::string feedbackMessage_;

    /** 待打开或当前活跃的确认弹窗类型 */
    ConfirmModalKind pendingModal_ = ConfirmModalKind::None;
    ConfirmModalKind activeModal_ = ConfirmModalKind::None;
    /** 确认弹窗标题与说明正文 */
    std::string modalTitle_;
    std::string modalDetail_;
};

}  // namespace quickclip::ui
