/**
 * @file main_window.h
 * @brief 剪贴板主历史列表界面
 * @details 负责主窗口渲染与交互：
 *          1. 360x520 白底画布，右上角齿轮按钮进入设置中心；
 *          2. 顶部 4 个蓝色圆角分类标签（全部 / 文本 / 图片 / 文件）按类型筛选；
 *          3. 搜索栏与圆角历史卡片，控件 ID 与选区绑定记录 ID；
 *          4. 文本使用 TextUnformatted 按原数据绘制，摘要中的双向控制符已可见化；
 *          5. 输入法组合期间 Enter 不触发粘贴，单删后校准相邻选区，清空需二次确认。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "clipboard/win32_clipboard_monitor.h"
#include "core/models.h"
#include "storage/sqlite_storage.h"
#include "ui/image_thumbnail_cache.h"

namespace quickclip::ui {

/**
 * @brief 主界面顶部分类筛选标签
 */
enum class ClipCategoryTab {
    /** 全部记录 */
    All = 0,
    /** 纯文本记录 */
    Text = 1,
    /** 图片记录 */
    Image = 2,
    /** 文件与压缩包记录 */
    File = 3
};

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
 * @brief QuickClip 主历史窗口视图控制器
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
     * @brief 绑定按需图片缩略图纹理缓存（可选，不绑定时仅展示文字描述）
     *
     * @param thumbnailCache 缩略图缓存指针
     */
    void SetThumbnailCache(ImageThumbnailCache* thumbnailCache) noexcept;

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
     * @brief 将当前分类标签转换为存储层类型筛选条件
     *
     * @return std::optional<core::ClipKind> 为空表示全部类型
     */
    std::optional<core::ClipKind> CurrentKindFilter() const noexcept;

    /**
     * @brief 绘制右上角 24x24 齿轮设置按钮
     *
     * @return true 用户点击了设置图标
     */
    bool DrawSettingsGearButton();

    /**
     * @brief 绘制顶部 4 个等宽分类标签（全部 / 文本 / 图片 / 文件）
     */
    void DrawCategoryTabs();

    /**
     * @brief 绘制单张圆角历史记录卡片
     *
     * @param index 当前列表下标
     * @param item 摘要记录实体
     */
    void DrawHistoryCard(std::size_t index, const core::ClipSummary& item);

    /**
     * @brief 重新查询当前分类、搜索条件与页码下的摘要列表，并保持稳定选区 ID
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
    /** 可选的图片缩略图纹理缓存（非拥有指针） */
    ImageThumbnailCache* thumbnailCache_ = nullptr;
    /** 按需展开的文件组成员缓存（仅在用户点击展开时从存储加载，收起或删除时移除） */
    std::unordered_map<std::int64_t, std::vector<core::ClipAsset>> expandedFileMembers_;

    /** 当前激活的分类筛选标签 */
    ClipCategoryTab activeTab_ = ClipCategoryTab::All;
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
    /** 是否需要在下一帧将选中卡片滚动至可视区域 */
    bool scrollToSelected_ = false;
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
