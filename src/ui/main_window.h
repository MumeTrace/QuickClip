/**
 * @file main_window.h
 * @brief 第二阶段基础主历史列表界面（搜索、分页摘要、置顶、删除与清空）
 * @details 严格落实第一阶段 3.1/3.2 与第二阶段 5.1/5.2 规范：
 *          - 列表分页加载摘要，控件 ID 与选区绑定稳定记录 ID 而非行号；
 *          - 新记录到达时不抢走当前选择；
 *          - 文本按原始数据 TextUnformatted 绘制，双向控制符已在摘要中可见化；
 *          - 输入法组合未提交时 Enter 不触发粘贴；
 *          - 单条删除立即校准相邻选区；清空提供“同时删除置顶记录”复选框与二次确认。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "clipboard/win32_clipboard_monitor.h"
#include "core/models.h"
#include "storage/sqlite_storage.h"

namespace quickclip::ui {

/**
 * @brief 主历史界面与上层应用的交互动作回调
 */
struct MainWindowActions {
    /** 请求提交选中记录（参数：记录 ID、是否自动粘贴），返回执行结果 */
    std::function<clipboard::PasteOutcome(std::int64_t clipId, bool autoPaste)> onCommitClip;
    /** 切换暂停/恢复监听 */
    std::function<void()> onTogglePause;
    /** 清空历史（参数：是否包含置顶项） */
    std::function<void(bool includePinned)> onClearHistory;
    /** 切换到设置中心界面 */
    std::function<void()> onOpenSettings;
    /** 隐藏主窗口（Esc 或提交成功后调用） */
    std::function<void()> onHideWindow;
    /** 查询当前是否已暂停监听 */
    std::function<bool()> isPaused;
};

/**
 * @brief QuickClip 第二阶段主历史窗口视图控制器
 */
class MainWindow {
public:
    /** 单页加载最大摘要条数 */
    static constexpr std::size_t kPageSize = 50;

    /**
     * @brief 构造主历史界面视图控制器
     *
     * @param storage 存储管理器引用
     * @param actions 界面交互动作回调
     */
    MainWindow(storage::SqliteStorage& storage, MainWindowActions actions);

    /**
     * @brief 标记需要从存储层重新刷新当前分页摘要与用量统计
     */
    void MarkDirty() noexcept;

    /**
     * @brief 每次唤出主窗口时调用，刷新数据并请求聚焦搜索框
     */
    void OnWindowShown() noexcept;

    /**
     * @brief 设置底部状态栏热键提示信息
     *
     * @param activeHotkey 当前生效热键文本
     * @param conflictNotice 热键冲突说明（无冲突时为空）
     */
    void SetHotkeyStatus(std::string activeHotkey, std::string conflictNotice);

    /**
     * @brief 显示一条仅含状态不含正文的脱敏轻提示
     *
     * @param statusMessage 状态提示文案
     */
    void ShowStatusBanner(std::string statusMessage);

    /**
     * @brief 查询当前是否有模态确认框打开（用于防止失焦自动隐藏）
     *
     * @return true 正在显示确认弹窗
     */
    bool HasActiveModal() const noexcept;

    /**
     * @brief 渲染主界面全量 ImGui 控件
     *
     * @param imeComposing 当前是否处于输入法组合未提交态
     */
    void Render(bool imeComposing);

private:
    /**
     * @brief 重新查询当前搜索条件与页码下的摘要列表，并保持稳定选区 ID
     */
    void RefreshData();

    /**
     * @brief 处理上下键、Enter、Esc 键盘导航逻辑
     *
     * @param imeComposing 是否处于输入法组合态
     */
    void HandleKeyboardNavigation(bool imeComposing);

    /**
     * @brief 触发指定记录的写回与可选自动粘贴，并根据结果更新状态提示与窗口显隐
     *
     * @param clipId 目标记录稳定 ID
     * @param autoPaste true 自动粘贴；false 仅复制
     */
    void CommitSelection(std::int64_t clipId, bool autoPaste);

    /**
     * @brief 删除单条记录并立即将选区平滑校准到相邻记录
     *
     * @param index 当前列表内下标
     */
    void DeleteItemAt(std::size_t index);

    /** 存储层引用 */
    storage::SqliteStorage& storage_;
    /** 界面动作回调 */
    MainWindowActions actions_;

    /** 当前页摘要缓存 */
    std::vector<core::ClipSummary> items_;
    /** 当前统计用量缓存 */
    core::StorageStats stats_;
    /** 当前搜索框 UTF-8 缓冲区 */
    std::array<char, 256> searchBuffer_{};
    /** 当前分页页码（从 0 开始） */
    std::size_t pageIndex_ = 0;
    /** 稳定选中的记录 ID（0 表示无选中） */
    std::int64_t selectedClipId_ = 0;
    /** 是否需要重新拉取摘要 */
    bool dirty_ = true;
    /** 是否需要在下一帧聚焦搜索框 */
    bool focusSearchNextFrame_ = false;
    /** 是否正在请求弹出清空确认框 */
    bool openClearModalRequested_ = false;
    /** 清空弹窗当前是否打开 */
    bool clearModalOpen_ = false;
    /** 清空历史时是否同时删除置顶记录（默认关闭） */
    bool clearIncludePinned_ = false;

    /** 当前生效热键文本 */
    std::string activeHotkey_;
    /** 热键冲突或状态提示 */
    std::string hotkeyNotice_;
    /** 最近一次操作的脱敏轻提示 */
    std::string statusBanner_;
};

}  // namespace quickclip::ui
