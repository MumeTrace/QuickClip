/**
 * @file main_window.h
 * @brief 剪贴板主历史列表界面
 * @details 负责主窗口渲染与交互：
 *          1. 支持浅色 / 深色 / 跟随系统 / 高对比度主题与独立窗口壁纸（壁纸 -> 对比遮罩 -> 控件）；
 *          2. 无边框顶栏拖拽、可点击关闭入口与激活焦点外框，右上角齿轮按钮进入设置中心；
 *          3. 顶部 4 个等宽分类标签（全部 / 文本 / 图片 / 文件）与搜索过滤；
 *          4. 控件 ID 与选区绑定稳定记录 ID，摘要按字素簇安全截断，支持详情预览浮窗；
 *          5. 输入法组合期间 Enter 不触发粘贴，单删后校准相邻选区，脱敏轻提示自动消隐。
 * @author MumeTrace
 * @date 2026-12-09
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
#include "ui/dx11_window.h"
#include "ui/image_thumbnail_cache.h"
#include "ui/wallpaper_manager.h"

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
    /** 请求在当前渲染帧结束后提交选中记录（参数：记录 ID、是否自动粘贴） */
    std::function<void(std::int64_t clipId, bool autoPaste)> onCommitClip;
    /** 切换暂停/恢复监听 */
    std::function<void()> onTogglePause;
    /** 清空历史（参数：是否包含置顶项） */
    std::function<void(bool includePinned)> onClearHistory;
    /** 切换到设置中心界面 */
    std::function<void()> onOpenSettings;
    /** 隐藏主窗口（Esc、关闭按钮或提交成功后调用） */
    std::function<void()> onHideWindow;
    /** 无边框顶栏拖拽窗口回调 */
    std::function<void()> onBeginDrag;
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
    /** 脱敏轻提示自动消隐时长（毫秒） */
    static constexpr std::uint64_t kToastDurationMs = 3200ULL;

    /**
     * @brief 构造主历史界面视图控制器
     *
     * @param storage 存储管理器引用
     * @param actions 界面交互动作回调
     */
    MainWindow(storage::SqliteStorage& storage, MainWindowActions actions);

    /**
     * @brief 绑定按需图片缩略图纹理缓存（可选，不绑定时仅展示文字描述）
     */
    void SetThumbnailCache(ImageThumbnailCache* thumbnailCache) noexcept;

    /**
     * @brief 绑定壁纸管理器与当前剪贴板窗口壁纸配置（可选）
     */
    void SetWallpaper(WallpaperManager* wallpaperManager, const core::WallpaperConfig& config);

    /**
     * @brief 标记需要从存储层重新刷新当前分页摘要与用量统计
     */
    void MarkDirty() noexcept;

    /**
     * @brief 每次唤出主窗口时调用，刷新数据并请求聚焦搜索框
     */
    void OnWindowShown() noexcept;

    /**
     * @brief 启动界面切换进场动画（direction: -1 从设置返回右滑入，0 唤出轻淡入）
     */
    void PlayEnterTransition(float direction = 0.0f) noexcept;

    /**
     * @brief 设置底部状态栏热键提示信息
     *
     * @param activeHotkey 当前生效热键文本
     * @param conflictNotice 热键冲突说明（无冲突时为空）
     */
    void SetHotkeyStatus(std::string activeHotkey, std::string conflictNotice);

    /**
     * @brief 显示一条仅含状态不含正文的脱敏轻提示（自动定时消隐）
     *
     * @param statusMessage 状态提示文案
     * @param isWarning true 使用警告/错误语义色；false 使用常规提示色
     */
    void ShowStatusBanner(std::string statusMessage, bool isWarning = false);

    /**
     * @brief 根据异步提交写回结果更新轻提示状态（由应用层在帧末执行写回后回调）
     *
     * @param outcome 写回与粘贴结果枚举
     */
    void HandleCommitOutcome(clipboard::PasteOutcome outcome);

    /**
     * @brief 查询当前是否有模态确认框或详情浮窗打开（用于防止失焦自动隐藏）
     */
    bool HasActiveModal() const noexcept;

    /**
     * @brief 主动从存储层刷新列表摘要并按记录 ID 校准选区（亦供无窗口单元测试直接验证）
     */
    void SyncFromStorage();

    /**
     * @brief 设置搜索关键词并立即标记脏数据（供测试与外部交互使用）
     */
    void SetSearchQuery(std::string_view query);

    /**
     * @brief 设置当前选中记录稳定 ID（供测试验证选区稳定性）
     */
    void SelectClipById(std::int64_t clipId) noexcept { selectedClipId_ = clipId; }

    /**
     * @brief 获取当前稳定选中的记录 ID
     */
    std::int64_t SelectedClipId() const noexcept { return selectedClipId_; }

    /**
     * @brief 获取当前已加载的列表摘要条数
     */
    std::size_t LoadedItemCount() const noexcept { return items_.size(); }

    /**
     * @brief 渲染主界面全量 ImGui 控件
     *
     * @param ctx 当前帧渲染上下文（主题、DPI、无边框与动画定时请求）
     */
    void Render(FrameRenderContext& ctx);

private:
    std::optional<core::ClipKind> CurrentKindFilter() const noexcept;
    bool DrawSettingsGearButton(const UiThemePalette& palette,
                                float dpiScale,
                                std::uint64_t nowUs,
                                float dtSec,
                                bool& hasActiveAnim);
    bool DrawCloseWindowButton(const UiThemePalette& palette,
                               float dpiScale,
                               std::uint64_t nowUs,
                               float dtSec,
                               bool& hasActiveAnim);
    void DrawCategoryTabs(const UiThemePalette& palette,
                          float dpiScale,
                          const ImVec2& winMin,
                          const ImVec2& winMax,
                          const WallpaperTextureView& wpView,
                          std::uint64_t nowUs,
                          float dtSec,
                          bool& hasActiveAnim);
    void DrawHistoryCard(std::size_t index,
                         const core::ClipSummary& item,
                         const UiThemePalette& palette,
                         float dpiScale,
                         const ImVec2& winMin,
                         const ImVec2& winMax,
                         const WallpaperTextureView& wpView,
                         std::uint64_t nowUs,
                         float dtSec,
                         bool& hasActiveAnim);
    void OpenDetailPreview(std::int64_t clipId);
    void DrawDetailPreviewPopup(const UiThemePalette& palette, float dpiScale);
    void RefreshData();
    void HandleKeyboardNavigation(bool imeComposing);
    void CommitSelection(std::int64_t clipId, bool autoPaste);
    void DeleteItemAt(std::size_t index);

    storage::SqliteStorage& storage_;
    MainWindowActions actions_;
    ImageThumbnailCache* thumbnailCache_ = nullptr;
    WallpaperManager* wallpaperManager_ = nullptr;
    core::WallpaperConfig wallpaperConfig_{};
    std::unordered_map<std::int64_t, std::vector<core::ClipAsset>> expandedFileMembers_;

    ClipCategoryTab activeTab_ = ClipCategoryTab::All;
    std::vector<core::ClipSummary> items_;
    core::StorageStats stats_;
    std::array<char, 256> searchBuffer_{};
    std::size_t pageIndex_ = 0;
    std::int64_t selectedClipId_ = 0;
    bool scrollToSelected_ = false;
    bool dirty_ = true;
    bool focusSearchNextFrame_ = false;

    bool openClearModalRequested_ = false;
    bool clearModalOpen_ = false;
    bool clearIncludePinned_ = false;

    bool openDetailModalRequested_ = false;
    bool detailModalOpen_ = false;
    std::optional<core::ClipItem> detailPreviewItem_;

    std::string activeHotkey_;
    std::string hotkeyNotice_;
    std::string statusBanner_;
    bool statusBannerWarning_ = false;
    bool statusBannerArmed_ = false;
    std::uint64_t statusBannerStartMs_ = 0;
    std::uint64_t statusBannerExpireMs_ = 0;

    /** M3 高帧率 VSync 过渡、连续弹簧胶囊、悬停渐变、阻尼滚动与点击轻涟漪状态 */
    TransitionAnimator enterTransition_;
    SmoothFloat tabIndicatorPos_;
    SmoothFloat gearHoverAnim_;
    SmoothFloat closeHoverAnim_;
    SmoothFloat listScrollY_;
    bool listScrollActive_ = false;
    std::unordered_map<std::int64_t, float> cardHoverBlend_;
    RippleState ripple_;
};

}  // namespace quickclip::ui
