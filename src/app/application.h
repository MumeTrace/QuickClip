/**
 * @file application.h
 * @brief QuickClip 应用程序总装与生命周期管理器
 * @details 负责初始化并组装单实例守护、日志、配置、SQLite 存储、
 *          隐私策略、后台管线、Win32 剪贴板监听、全局热键、系统托盘、壁纸管理器与界面窗口，
 *          退出时按“停止监听 → 取消重试 → 停止工作线程 → 释放设备 → 销毁窗口”顺序清理。
 * @author MumeTrace
 * @date 2026-12-09
 */

#pragma once

#include <windows.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "app/single_instance.h"
#include "app/tray_icon.h"
#include "clipboard/clipboard_pipeline.h"
#include "clipboard/privacy_policy.h"
#include "clipboard/win32_clipboard_monitor.h"
#include "core/models.h"
#include "hotkey/hotkey_manager.h"
#include "storage/sqlite_storage.h"
#include "ui/dx11_window.h"
#include "ui/image_thumbnail_cache.h"
#include "ui/main_window.h"
#include "ui/settings_window.h"
#include "ui/wallpaper_manager.h"

namespace quickclip::app {

/**
 * @brief QuickClip 主应用控制器
 */
class Application {
public:
    Application() = default;
    ~Application();

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    /**
     * @brief 启动并运行 QuickClip 主循环
     *
     * @param instance Win32 应用实例句柄
     * @param launchedFromAutostart 是否由 Windows 开机自启参数（--autostart）静默拉起
     * @return int 进程退出码（0 表示正常退出）
     */
    int Run(HINSTANCE instance, bool launchedFromAutostart = false);

private:
    void Shutdown() noexcept;
    void ShowClipboardView();
    void ShowSettingsView(ui::SettingsTab initialTab = ui::SettingsTab::StorageAndLimits);
    void ShowAboutView();
    std::string RebindHotkeys(bool notifyBalloon, bool quietReadyBalloon = false);
    bool ApplyStorageLimits(std::uint32_t maxCount, std::uint64_t maxBytes, std::uint64_t& outEvicted);
    void SetPaused(bool paused);
    void SetStrictMode(bool strictMode);
    void SetExcludedApps(const std::vector<std::string>& apps);
    bool SetLaunchAtStartup(bool enabled, std::string& outError);
    void ApplyAppearanceOptions(const ui::WindowAppearanceOptions& options);
    bool ApplyWindowWallpaper(ui::WallpaperTarget target,
                              const std::filesystem::path& newSourcePath,
                              const core::WallpaperConfig& draft,
                              core::WallpaperConfig& outApplied,
                              std::string& outError);
    void ClearWindowWallpaper(ui::WallpaperTarget target);
    void ResetDefaultSettings();
    void TogglePause();
    void ClearHistory(bool includePinned);
    clipboard::PasteOutcome CommitClip(std::int64_t clipId, bool autoPaste);

    std::unique_ptr<SingleInstanceGuard> singleInstance_;
    core::AppConfig config_;
    std::filesystem::path configFilePath_;
    storage::SqliteStorage storage_;
    clipboard::PrivacyPolicy privacyPolicy_;
    std::unique_ptr<clipboard::ClipboardPipeline> pipeline_;
    std::unique_ptr<clipboard::Win32ClipboardMonitor> monitor_;
    hotkey::HotkeyManager hotkeyManager_;
    TrayIcon trayIcon_;
    std::unique_ptr<ui::MainWindow> mainWindow_;
    std::unique_ptr<ui::ImageThumbnailCache> thumbnailCache_;
    std::unique_ptr<ui::WallpaperManager> wallpaperManager_;
    std::unique_ptr<ui::SettingsWindow> settingsWindow_;
    bool showingSettings_ = false;
    std::string lastHotkeyNotice_;
    ui::Dx11Window window_;
    bool shutdownDone_ = false;
};

}  // namespace quickclip::app
