/**
 * @file settings_window.h
 * @brief QuickClip 原生 ImGui 设置中心视图控制器
 * @details 设置中心视图与交互逻辑：
 *          - 宽窗口（>560px 逻辑宽）左侧导航 + 右侧内容，窄窗口（<=560px）分类移至顶部；
 *          - 顶部常驻记录状态（正在记录 / 已暂停），切换分类保留页内草稿；
 *          - 接入浅色 / 深色 / 跟随系统 / 高对比度主题与设置窗口独立壁纸；
 *          - 三大分类：存储与上限、设置（外观与窗口 / 双窗口壁纸裁剪预览 / 隐私 / 热键 / 恢复默认）、关于。
 * @author MumeTrace
 * @date 2026-12-09
 */

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/models.h"
#include "storage/sqlite_storage.h"
#include "ui/dx11_window.h"
#include "ui/wallpaper_manager.h"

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
    /** 开关当前用户开机自动启动（写入/删除 HKCU Run，返回是否成功及失败原因） */
    std::function<bool(bool enabled, std::string& outError)> onSetLaunchAtStartup;
    /** 应用窗口外观配置（主题、弹出定位、透明度、阴影圆角、无边框） */
    std::function<void(const WindowAppearanceOptions& options)> onChangeAppearance;
    /** 应用目标窗口壁纸与裁剪参数（返回是否成功与失败原因） */
    std::function<bool(WallpaperTarget target,
                       const std::filesystem::path& newSourcePath,
                       const core::WallpaperConfig& draft,
                       core::WallpaperConfig& outApplied,
                       std::string& outError)>
        onApplyWallpaper;
    /** 仅恢复目标窗口为默认无壁纸（不影响另一个窗口） */
    std::function<void(WallpaperTarget target)> onClearWallpaper;
    /** 请求弹出本地图片选择对话框（在当前帧结束后由上层安全打开，选中后回调 SetDraftWallpaperSource） */
    std::function<void()> onRequestBrowseLocalImage;
    /** 恢复默认设置（重置上限、隐私配置与快捷键，保留现有历史与用户壁纸） */
    std::function<void()> onResetDefaults;
    /** 返回主剪贴板历史列表视图 */
    std::function<void()> onBackToClipboard;
    /** 隐藏窗口（无边框关闭按钮） */
    std::function<void()> onHideWindow;
    /** 无边框顶栏拖拽回调 */
    std::function<void()> onBeginDrag;
};

/**
 * @brief 设置中心导航分类枚举
 */
enum class SettingsTab {
    /** 存储与上限（默认打开） */
    StorageAndLimits = 0,
    /** 设置（外观、双窗口壁纸、隐私、排除应用、快捷键、恢复默认） */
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
     * @brief 绑定壁纸管理器（用于绘制设置窗背景与草稿实时预览）
     */
    void SetWallpaperManager(WallpaperManager* wallpaperManager) noexcept;

    /**
     * @brief 从当前应用配置同步表单草稿值（打开设置或恢复默认后调用）
     */
    void SyncFromConfig(const core::AppConfig& config,
                        std::string activeHotkey,
                        std::string hotkeyNotice);

    /**
     * @brief 仅同步实时热键与暂停状态（不覆盖用户正在编辑的上限或壁纸草稿）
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
     * @brief 打开设置页并切换至指定导航分类（如托盘“关于”菜单直达关于页）
     */
    void OpenTab(SettingsTab tab) noexcept;

    /**
     * @brief 启动设置页进场切换动画（direction: +1 从剪贴板右滑进场，0 轻淡入）
     */
    void PlayEnterTransition(float direction = 1.0f) noexcept;

    /**
     * @brief 标记原生文件选择框的打开/关闭态（防止弹窗期间主窗口失焦隐藏）
     */
    void SetNativeDialogOpen(bool open) noexcept { nativeDialogOpen_ = open; }

    /**
     * @brief 接收用户在系统文件选择框中挑中的本地图片并更新壁纸草稿预览
     */
    void SetDraftWallpaperSource(const std::filesystem::path& sourcePath);

    /**
     * @brief 查询当前是否有模态确认框或原生文件选择框打开（用于防止窗口失焦误隐藏）
     */
    bool HasActiveModal() const noexcept;

    /**
     * @brief 渲染设置中心完整 ImGui 界面
     *
     * @param ctx 当前帧渲染上下文（主题、DPI、无边框与动画定时请求）
     */
    void Render(FrameRenderContext& ctx);

    /**
     * @brief 将多行排除应用文本解析为归一化且去重的进程名列表（每行一个进程名，供单测验证）
     */
    static std::vector<std::string> ParseExcludedAppsMultiline(std::string_view multilineText);

private:
    enum class ConfirmModalKind {
        None = 0,
        ApplyLimits = 1,
        ClearHistory = 2,
        ResetDefaults = 3
    };

    void ResetWallpaperDraftFromTarget(WallpaperTarget target);
    const core::WallpaperConfig& AppliedWallpaperFor(WallpaperTarget target) const noexcept;
    core::WallpaperConfig& AppliedWallpaperFor(WallpaperTarget target) noexcept;

    struct GlassRenderContext {
        ImVec2 winMin{};
        ImVec2 winMax{};
        WallpaperTextureView wpView{};
        std::uint64_t nowUs = 0;
    };

    bool DrawCloseWindowButton(const UiThemePalette& palette,
                               float dpiScale,
                               std::uint64_t nowUs,
                               float dtSec,
                               bool& hasActiveAnim);
    void RenderStorageTab(const UiThemePalette& palette, float dpiScale, const GlassRenderContext& glass);
    void RenderGeneralTab(const UiThemePalette& palette, float dpiScale, const GlassRenderContext& glass);
    void RenderWallpaperEditorCard(const UiThemePalette& palette, float dpiScale, const GlassRenderContext& glass);
    void RenderAboutTab(const UiThemePalette& palette, float dpiScale, const GlassRenderContext& glass);
    void RenderConfirmModal(const UiThemePalette& palette, float dpiScale);

    storage::SqliteStorage& storage_;
    SettingsActions actions_;
    WallpaperManager* wallpaperManager_ = nullptr;

    SettingsTab activeTab_ = SettingsTab::StorageAndLimits;
    core::StorageStats stats_;
    bool dirty_ = true;

    int draftMaxCount_ = static_cast<int>(core::kDefaultMaxHistoryCount);
    int draftQuotaMiB_ = static_cast<int>(core::kDefaultMaxCacheBytes / (1024ULL * 1024ULL));
    std::uint64_t appliedQuotaBytes_ = core::kDefaultMaxCacheBytes;
    bool clearIncludePinned_ = false;

    bool paused_ = false;
    bool strictMode_ = false;
    bool launchAtStartup_ = false;
    int primaryHotkeyIndex_ = 0;
    std::array<char, 2048> excludedAppsBuffer_{};
    std::string dataDirDisplay_;
    std::string activeHotkey_;
    std::string hotkeyNotice_;
    std::string feedbackMessage_;
    bool feedbackIsError_ = false;

    /** 外观与窗口实时配置 */
    WindowAppearanceOptions appearance_{};
    /** 两个窗口各自已生效的壁纸配置 */
    core::WallpaperConfig appliedClipboardWallpaper_{};
    core::WallpaperConfig appliedSettingsWallpaper_{};
    /** 壁纸编辑器当前选中的目标窗口 */
    WallpaperTarget wallpaperTarget_ = WallpaperTarget::Clipboard;
    /** 正在编辑的临时草稿（取消或切换目标时丢弃，不覆盖已应用配置） */
    core::WallpaperConfig draftWallpaper_{};
    /** 用户在草稿中选中的新本地源图路径（未重新选图时为空） */
    std::filesystem::path draftSourcePath_;
    /** 是否正在打开原生文件选择对话框 */
    bool nativeDialogOpen_ = false;

    ConfirmModalKind pendingModal_ = ConfirmModalKind::None;
    ConfirmModalKind activeModal_ = ConfirmModalKind::None;
    std::string modalTitle_;
    std::string modalDetail_;

    /** M3 高帧率 VSync 过渡、连续弹簧导航药丸、悬停渐变、阻尼滚动与点击轻涟漪 */
    TransitionAnimator enterTransition_;
    TransitionAnimator tabBodyTransition_;
    SmoothFloat navIndicatorPos_;
    SmoothFloat closeHoverAnim_;
    SmoothFloat bodyScrollY_;
    bool bodyScrollActive_ = false;
    RippleState ripple_;
};

}  // namespace quickclip::ui
