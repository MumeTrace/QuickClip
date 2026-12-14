/**
 * @file application.cpp
 * @brief QuickClip 应用程序总装与生命周期管理实现
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "app/application.h"
#include "app/startup_manager.h"

#include "core/config.h"
#include "core/exceptions.h"
#include "core/logger.h"

namespace quickclip::app {

namespace {

/** 主剪贴板历史列表窗口默认逻辑尺寸（360x520） */
constexpr int kClipboardWindowLogicalWidth = 360;
constexpr int kClipboardWindowLogicalHeight = 520;

/** 设置中心窗口默认逻辑尺寸（宽窗布局，大于 560 逻辑像素折叠阈值） */
constexpr int kSettingsWindowLogicalWidth = 780;
constexpr int kSettingsWindowLogicalHeight = 580;

ui::WindowAppearanceOptions MakeAppearanceOptions(const core::AppConfig& config) noexcept {
    ui::WindowAppearanceOptions opts;
    opts.themeMode = config.themeMode;
    opts.positionMode = config.windowPositionMode;
    opts.windowOpacity = config.windowOpacity;
    opts.enableWindowShadow = config.enableWindowShadow;
    opts.borderlessWindow = config.borderlessWindow;
    return opts;
}

}  // namespace

Application::~Application() {
    Shutdown();
}

int Application::Run(HINSTANCE instance, bool launchedFromAutostart) {
    // 1. 单实例检测：若同用户已有实例在运行，唤醒原窗口并直接退出
    try {
        singleInstance_ = std::make_unique<SingleInstanceGuard>();
    } catch (const core::AlreadyRunningException&) {
        return 0;
    }

    // 2. 初始化受管数据目录、日志与配置文件（位于 %AppData%\QuickClip\）
    const std::filesystem::path dataDir = core::ConfigManager::ResolveDefaultDataDir();
    core::Logger::Instance().Initialize(dataDir / "logs" / "quickclip.log");
    core::Logger::Instance().Log(core::LogLevel::Info, {"app", "APP_STARTING", -1, 1});

    configFilePath_ = dataDir / "config.ini";
    config_ = core::ConfigManager::Load(configFilePath_, dataDir);
    // 以 Windows 注册表真实状态为准同步开机自启开关，若已启用则同步刷新当前可执行路径
    const bool startupRegEnabled = StartupManager::IsEnabled();
    config_.launchAtStartup = startupRegEnabled;
    if (startupRegEnabled) {
        std::string refreshErr;
        StartupManager::SetEnabled(true, refreshErr);
    }
    privacyPolicy_.UpdateFromConfig(config_);

    // 3. 打开 SQLite 数据库并执行缓存孤儿对账；异常时保留原文件并降级为内存临时模式
    const std::filesystem::path dbPath = dataDir / "quickclip.db";
    try {
        storage_.Open(dbPath);
        storage_.ReconcileCache();
    } catch (const core::StorageException& ex) {
        core::Logger::Instance().Log(
            core::LogLevel::Error,
            {"storage", core::ErrorCodeToString(ex.Code()), -1, 1});
        storage_.EnableMemoryFallback();
    }

    // 4. 创建后台捕获管线与 Win32 剪贴板监听器
    pipeline_ = std::make_unique<clipboard::ClipboardPipeline>(storage_, privacyPolicy_);
    pipeline_->UpdateConfig(config_);
    pipeline_->SetLatestSequenceProvider([]() -> std::uint32_t {
        return static_cast<std::uint32_t>(GetClipboardSequenceNumber());
    });

    monitor_ = std::make_unique<clipboard::Win32ClipboardMonitor>(*pipeline_, privacyPolicy_);

    // 5. 初始化独立外观壁纸管理器（位于 %AppData%\QuickClip\appearance\，与历史库解耦）
    wallpaperManager_ = std::make_unique<ui::WallpaperManager>(
        dataDir / "appearance", config_.maxImageBytes, config_.maxImagePixels);
    wallpaperManager_->SetReadyCallback([this]() { window_.NotifyDataChanged(); });

    // 6. 构建主历史列表视图控制器与设置中心视图控制器
    ui::MainWindowActions uiActions;
    uiActions.onCommitClip = [this](std::int64_t clipId, bool autoPaste) {
        // 延后到 ImGui 渲染帧提交完成后再执行隐藏、读盘写回与自动粘贴，防止帧内释放缩略图纹理
        window_.PostUiAction([this, clipId, autoPaste]() {
            const clipboard::PasteOutcome outcome = CommitClip(clipId, autoPaste);
            if (mainWindow_) {
                mainWindow_->HandleCommitOutcome(outcome);
            }
            if (outcome != clipboard::PasteOutcome::WriteFailed) {
                window_.Hide();
            }
        });
    };
    uiActions.onTogglePause = [this]() { TogglePause(); };
    uiActions.onClearHistory = [this](bool includePinned) {
        // 延后至帧末清空历史与缩略图缓存，避免在当前帧提交前销毁已写入绘制列表的纹理
        window_.PostUiAction([this, includePinned]() { ClearHistory(includePinned); });
    };
    uiActions.onOpenSettings = [this]() {
        window_.PostUiAction([this]() { ShowSettingsView(); });
    };
    uiActions.onHideWindow = [this]() {
        window_.PostUiAction([this]() { window_.Hide(); });
    };
    uiActions.onBeginDrag = [this]() { window_.BeginNativeDrag(); };
    uiActions.isPaused = [this]() { return privacyPolicy_.IsPaused(); };
    mainWindow_ = std::make_unique<ui::MainWindow>(storage_, std::move(uiActions));
    thumbnailCache_ = std::make_unique<ui::ImageThumbnailCache>(storage_);
    thumbnailCache_->SetReadyCallback([this]() { window_.NotifyDataChanged(); });
    mainWindow_->SetThumbnailCache(thumbnailCache_.get());
    mainWindow_->SetWallpaper(wallpaperManager_.get(), config_.clipboardWallpaper);

    ui::SettingsActions settingsActions;
    settingsActions.onApplyLimits = [this](std::uint32_t maxCount, std::uint64_t maxBytes, std::uint64_t& outEvicted) {
        return ApplyStorageLimits(maxCount, maxBytes, outEvicted);
    };
    settingsActions.onClearHistory = [this](bool includePinned) {
        window_.PostUiAction([this, includePinned]() { ClearHistory(includePinned); });
    };
    settingsActions.onSetPaused = [this](bool paused) { SetPaused(paused); };
    settingsActions.onSetStrictMode = [this](bool strictMode) { SetStrictMode(strictMode); };
    settingsActions.onSetExcludedApps = [this](const std::vector<std::string>& apps) { SetExcludedApps(apps); };
    settingsActions.onChangePrimaryHotkey = [this](std::string_view primaryHotkey) {
        config_.primaryHotkey = std::string(primaryHotkey);
        config_.fallbackHotkey = (config_.primaryHotkey == "Win+V") ? "Ctrl+Alt+V" : "Win+V";
        core::ConfigManager::Save(configFilePath_, config_);
        return RebindHotkeys(false);
    };
    settingsActions.onSetLaunchAtStartup = [this](bool enabled, std::string& outError) {
        return SetLaunchAtStartup(enabled, outError);
    };
    settingsActions.onChangeAppearance = [this](const ui::WindowAppearanceOptions& options) {
        window_.PostUiAction([this, options]() { ApplyAppearanceOptions(options); });
    };
    settingsActions.onApplyWallpaper = [this](ui::WallpaperTarget target,
                                              const std::filesystem::path& newSourcePath,
                                              const core::WallpaperConfig& draft,
                                              core::WallpaperConfig& outApplied,
                                              std::string& outError) {
        return ApplyWindowWallpaper(target, newSourcePath, draft, outApplied, outError);
    };
    settingsActions.onClearWallpaper = [this](ui::WallpaperTarget target) { ClearWindowWallpaper(target); };
    settingsActions.onRequestBrowseLocalImage = [this]() {
        window_.PostUiAction([this]() {
            if (!settingsWindow_) {
                return;
            }
            settingsWindow_->SetNativeDialogOpen(true);
            std::filesystem::path picked;
            const bool selected = ui::WallpaperManager::BrowseLocalImageFile(window_.Handle(), picked);
            settingsWindow_->SetNativeDialogOpen(false);
            if (selected && !picked.empty()) {
                settingsWindow_->SetDraftWallpaperSource(picked);
            }
            window_.RequestRedraw();
        });
    };
    settingsActions.onResetDefaults = [this]() {
        window_.PostUiAction([this]() { ResetDefaultSettings(); });
    };
    settingsActions.onBackToClipboard = [this]() {
        window_.PostUiAction([this]() { ShowClipboardView(); });
    };
    settingsActions.onHideWindow = [this]() {
        window_.PostUiAction([this]() { window_.Hide(); });
    };
    settingsActions.onBeginDrag = [this]() { window_.BeginNativeDrag(); };
    settingsWindow_ = std::make_unique<ui::SettingsWindow>(storage_, std::move(settingsActions));
    settingsWindow_->SetWallpaperManager(wallpaperManager_.get());

    ui::WindowCallbacks windowCallbacks;
    windowCallbacks.onRender = [this](ui::FrameRenderContext& ctx) {
        if (thumbnailCache_) {
            thumbnailCache_->PumpUploads(window_.Device());
        }
        if (wallpaperManager_) {
            wallpaperManager_->PumpUploads(window_.Device());
        }
        if (showingSettings_) {
            if (settingsWindow_) {
                settingsWindow_->Render(ctx);
            }
        } else if (mainWindow_) {
            mainWindow_->Render(ctx);
        }
    };
    windowCallbacks.onFrameFinished = [this]() {
        if (thumbnailCache_) {
            thumbnailCache_->FlushRetiredTextures();
        }
        if (wallpaperManager_) {
            wallpaperManager_->FlushRetiredTextures();
        }
    };
    windowCallbacks.onBeforeShow = [this]() {
        if (thumbnailCache_) {
            thumbnailCache_->SetWindowVisible(true);
        }
        if (showingSettings_) {
            if (settingsWindow_) {
                settingsWindow_->MarkDirty();
            }
        } else if (mainWindow_) {
            mainWindow_->OnWindowShown();
        }
    };
    windowCallbacks.onBeforeHide = [this]() {
        if (thumbnailCache_) {
            thumbnailCache_->SetWindowVisible(false);
            thumbnailCache_->ClearGpuTextures(false);
        }
    };
    windowCallbacks.hasActiveModal = [this]() {
        if (showingSettings_) {
            return settingsWindow_ ? settingsWindow_->HasActiveModal() : false;
        }
        return mainWindow_ ? mainWindow_->HasActiveModal() : false;
    };
    windowCallbacks.onDeviceLost = [this]() {
        // 设备丢失时仅释放 GPU 纹理，不改变已保存配置与磁盘文件
        if (thumbnailCache_) {
            thumbnailCache_->ClearGpuTextures();
        }
        if (wallpaperManager_) {
            wallpaperManager_->ReleaseGpuResources();
        }
    };
    windowCallbacks.onDeviceRestored = [this](ID3D11Device*) {
        if (wallpaperManager_) {
            wallpaperManager_->ReloadAfterDeviceRestored();
        }
        window_.NotifyDataChanged();
    };
    windowCallbacks.onCustomMessage = [this](UINT msg, WPARAM wParam, LPARAM lParam) -> bool {
        const bool isStandardHotkey =
            (msg == WM_HOTKEY && static_cast<int>(wParam) == hotkey::HotkeyManager::kToggleWindowHotkeyId);
        const bool isWinVHookHotkey = (msg == hotkey::HotkeyManager::kHookTriggeredMessage);
        if (isStandardHotkey || isWinVHookHotkey) {
            if (window_.IsVisible() && !showingSettings_) {
                window_.Hide();
            } else {
                ShowClipboardView();
            }
            return true;
        }
        if (msg == SingleInstanceGuard::ActivateWindowMessage()) {
            ShowClipboardView();
            return true;
        }
        if (msg == SingleInstanceGuard::GracefulExitMessage()) {
            window_.RequestQuit();
            return true;
        }
        if (msg == ui::Dx11Window::kHistoryUpdatedMessage) {
            if (mainWindow_) {
                mainWindow_->MarkDirty();
            }
            if (settingsWindow_) {
                settingsWindow_->MarkDirty();
            }
            return true;
        }
        return trayIcon_.HandleWindowMessage(msg, wParam, lParam);
    };

    if (!window_.Create(instance, std::move(windowCallbacks), MakeAppearanceOptions(config_))) {
        Shutdown();
        return 1;
    }

    // 7. 绑定后台数据落盘通知 -> 唤醒界面刷新
    pipeline_->SetHistoryChangedCallback([this](const storage::UpsertResult& result) {
        if (mainWindow_ && result.status == storage::UpsertStatus::RejectedPinnedFull) {
            mainWindow_->ShowStatusBanner("置顶记录已占满上限，请取消部分置顶或调高限额", true);
        }
        window_.NotifyDataChanged();
    });

    // 8. 启动后台管线、缩略图与壁纸解码线程、注册系统托盘、绑定全局热键与剪贴板监听
    pipeline_->Start();
    if (thumbnailCache_) {
        thumbnailCache_->Start();
    }
    if (wallpaperManager_) {
        wallpaperManager_->Start();
        wallpaperManager_->SyncFromConfig(config_.clipboardWallpaper, config_.settingsWallpaper);
    }

    TrayCallbacks trayCallbacks;
    trayCallbacks.onToggleWindow = [this]() {
        if (window_.IsVisible() && !showingSettings_) {
            window_.Hide();
        } else {
            ShowClipboardView();
        }
    };
    trayCallbacks.onOpenSettings = [this]() { ShowSettingsView(); };
    trayCallbacks.onOpenAbout = [this]() { ShowAboutView(); };
    trayCallbacks.onTogglePause = [this]() { TogglePause(); };
    trayCallbacks.onClearUnpinned = [this]() { ClearHistory(false); };
    trayCallbacks.onExit = [this]() { window_.RequestQuit(); };
    trayCallbacks.isPaused = [this]() { return privacyPolicy_.IsPaused(); };
    trayIcon_.Create(window_.Handle(), std::move(trayCallbacks));

    RebindHotkeys(true, launchedFromAutostart);
    monitor_->SetExternalClipboardChangeCallback([this]() {
        storage_.ReleaseActiveClipboardAssets();
    });
    monitor_->Start(instance, config_.maxTextBytes, config_.maxImageBytes, config_.maxFileGroupCount);

    // 9. 进入事件驱动主循环
    const int exitCode = window_.RunMessageLoop();
    Shutdown();
    return exitCode;
}

void Application::Shutdown() noexcept {
    if (shutdownDone_) {
        return;
    }
    shutdownDone_ = true;

    // 按依赖逆序清理：
    // 1. 停止剪贴板监听并取消在途重试定时器
    if (monitor_) {
        monitor_->Stop();
        monitor_.reset();
    }

    // 2. 停止后台解码、缩略图与壁纸工作线程，释放全部 GPU 纹理
    if (pipeline_) {
        pipeline_->Stop();
        pipeline_.reset();
    }
    if (thumbnailCache_) {
        thumbnailCache_->Stop();
        thumbnailCache_->ClearGpuTextures();
        thumbnailCache_.reset();
    }
    if (wallpaperManager_) {
        wallpaperManager_->Stop();
        wallpaperManager_->ReleaseGpuResources();
        wallpaperManager_.reset();
    }

    // 3. 注销热键、卸载低级键盘钩子并移除托盘图标
    hotkeyManager_.Unregister();
    trayIcon_.Remove();

    // 4. 释放 DirectX 11 / ImGui 设备并销毁主窗口
    window_.Destroy();
    mainWindow_.reset();
    settingsWindow_.reset();

    // 5. 关闭 SQLite 数据库与脱敏日志
    storage_.Close();
    core::Logger::Instance().Log(core::LogLevel::Info, {"app", "APP_STOPPED", -1, 1});
    core::Logger::Instance().Shutdown();

    singleInstance_.reset();
}

void Application::ShowClipboardView() {
    const bool fromSettings = showingSettings_ && window_.IsVisible();
    showingSettings_ = false;
    window_.SetTitle(L"QuickClip 剪贴板历史");
    window_.SetWindowSize(kClipboardWindowLogicalWidth, kClipboardWindowLogicalHeight);
    window_.ShowAndFocus();
    if (mainWindow_) {
        mainWindow_->PlayEnterTransition(fromSettings ? -1.0f : 0.0f);
    }
}

void Application::ShowSettingsView(ui::SettingsTab initialTab) {
    const bool fromClipboard = !showingSettings_ && window_.IsVisible();
    showingSettings_ = true;
    config_.launchAtStartup = StartupManager::IsEnabled();
    if (settingsWindow_) {
        settingsWindow_->OpenTab(initialTab);
        settingsWindow_->SyncFromConfig(config_, hotkeyManager_.ActiveHotkey(), lastHotkeyNotice_);
        settingsWindow_->PlayEnterTransition(fromClipboard ? 1.0f : 0.0f);
    }
    window_.SetTitle(L"QuickClip - 设置中心");
    window_.SetWindowSize(kSettingsWindowLogicalWidth, kSettingsWindowLogicalHeight);
    window_.ShowAndFocus();
}

void Application::ShowAboutView() {
    ShowSettingsView(ui::SettingsTab::About);
}

std::string Application::RebindHotkeys(bool notifyBalloon, bool quietReadyBalloon) {
    const auto result = hotkeyManager_.RegisterWithFallback(
        window_.Handle(), config_.primaryHotkey, config_.fallbackHotkey);
    lastHotkeyNotice_ = result.statusNotice;

    if (mainWindow_) {
        const std::string banner =
            (result.fellBackToSecondary || !result.registered) ? result.statusNotice : std::string();
        mainWindow_->SetHotkeyStatus(result.activeHotkey, banner);
    }
    if (settingsWindow_) {
        settingsWindow_->SyncFromConfig(config_, result.activeHotkey, result.statusNotice);
    }

    if (notifyBalloon) {
        if (!result.registered || result.fellBackToSecondary) {
            trayIcon_.ShowBalloon("QuickClip 热键冲突提示", result.statusNotice, true);
        } else if (!quietReadyBalloon) {
            trayIcon_.ShowBalloon(
                "QuickClip 已在后台就绪",
                "按 " + result.activeHotkey + " 唤出剪贴板历史，右键托盘图标可进入设置中心。",
                false);
        }
    }

    return result.statusNotice;
}

bool Application::ApplyStorageLimits(std::uint32_t maxCount,
                                     std::uint64_t maxBytes,
                                     std::uint64_t& outEvicted) {
    if (!storage_.ApplyLimits(maxCount, maxBytes, outEvicted)) {
        return false;
    }

    config_.maxHistoryCount = maxCount;
    config_.maxCacheBytes = maxBytes;
    if (pipeline_) {
        pipeline_->UpdateConfig(config_);
    }
    core::ConfigManager::Save(configFilePath_, config_);
    window_.NotifyDataChanged();
    return true;
}

void Application::SetPaused(bool paused) {
    config_.paused = paused;
    privacyPolicy_.SetPaused(config_.paused);
    trayIcon_.UpdateTooltip(config_.paused);
    core::ConfigManager::Save(configFilePath_, config_);
    if (mainWindow_) {
        mainWindow_->ShowStatusBanner(config_.paused ? "已暂停剪贴板记录" : "已恢复剪贴板记录", config_.paused);
    }
    if (settingsWindow_) {
        settingsWindow_->SyncLiveStatus(config_.paused, hotkeyManager_.ActiveHotkey(), lastHotkeyNotice_);
    }
    window_.RequestRedraw();
}

void Application::SetStrictMode(bool strictMode) {
    config_.strictMode = strictMode;
    privacyPolicy_.SetStrictMode(strictMode);
    core::ConfigManager::Save(configFilePath_, config_);
}

void Application::SetExcludedApps(const std::vector<std::string>& apps) {
    config_.excludedApps = apps;
    privacyPolicy_.SetExcludedApps(apps);
    core::ConfigManager::Save(configFilePath_, config_);
}

bool Application::SetLaunchAtStartup(bool enabled, std::string& outError) {
    if (!StartupManager::SetEnabled(enabled, outError)) {
        return false;
    }
    config_.launchAtStartup = enabled;
    core::ConfigManager::Save(configFilePath_, config_);
    return true;
}

void Application::ApplyAppearanceOptions(const ui::WindowAppearanceOptions& options) {
    config_.themeMode = options.themeMode;
    config_.windowPositionMode = options.positionMode;
    config_.windowOpacity = options.windowOpacity;
    config_.enableWindowShadow = options.enableWindowShadow;
    config_.borderlessWindow = options.borderlessWindow;
    core::ConfigManager::Save(configFilePath_, config_);
    window_.ApplyAppearance(options);
}

bool Application::ApplyWindowWallpaper(ui::WallpaperTarget target,
                                       const std::filesystem::path& newSourcePath,
                                       const core::WallpaperConfig& draft,
                                       core::WallpaperConfig& outApplied,
                                       std::string& outError) {
    if (!wallpaperManager_) {
        outError = "壁纸管理器未初始化";
        return false;
    }

    const core::WallpaperConfig& current =
        (target == ui::WallpaperTarget::Clipboard) ? config_.clipboardWallpaper : config_.settingsWallpaper;
    if (!wallpaperManager_->ApplyWallpaper(
            target,
            current,
            newSourcePath,
            draft.centerX,
            draft.centerY,
            draft.zoom,
            draft.scrimOpacity,
            outApplied,
            outError)) {
        return false;
    }

    if (target == ui::WallpaperTarget::Clipboard) {
        config_.clipboardWallpaper = outApplied;
        if (mainWindow_) {
            mainWindow_->SetWallpaper(wallpaperManager_.get(), config_.clipboardWallpaper);
        }
    } else {
        config_.settingsWallpaper = outApplied;
    }

    core::ConfigManager::Save(configFilePath_, config_);
    window_.RequestRedraw();
    return true;
}

void Application::ClearWindowWallpaper(ui::WallpaperTarget target) {
    if (!wallpaperManager_) {
        return;
    }
    if (target == ui::WallpaperTarget::Clipboard) {
        wallpaperManager_->ClearTargetWallpaper(target, config_.clipboardWallpaper);
        if (mainWindow_) {
            mainWindow_->SetWallpaper(wallpaperManager_.get(), config_.clipboardWallpaper);
        }
    } else {
        wallpaperManager_->ClearTargetWallpaper(target, config_.settingsWallpaper);
    }
    core::ConfigManager::Save(configFilePath_, config_);
    window_.RequestRedraw();
}

void Application::ResetDefaultSettings() {
    const std::filesystem::path preservedDataDir = config_.dataDir;
    const core::WallpaperConfig preservedClipboardWp = config_.clipboardWallpaper;
    const core::WallpaperConfig preservedSettingsWp = config_.settingsWallpaper;

    config_ = core::AppConfig{};
    config_.dataDir = preservedDataDir;
    config_.clipboardWallpaper = preservedClipboardWp;
    config_.settingsWallpaper = preservedSettingsWp;

    std::string startupErr;
    StartupManager::SetEnabled(false, startupErr);
    config_.launchAtStartup = StartupManager::IsEnabled();

    privacyPolicy_.UpdateFromConfig(config_);
    if (pipeline_) {
        pipeline_->UpdateConfig(config_);
    }
    if (monitor_) {
        monitor_->SetLimits(config_.maxTextBytes, config_.maxImageBytes, config_.maxFileGroupCount);
    }
    trayIcon_.UpdateTooltip(config_.paused);
    core::ConfigManager::Save(configFilePath_, config_);
    window_.ApplyAppearance(MakeAppearanceOptions(config_));
    RebindHotkeys(false);
    window_.NotifyDataChanged();
}

void Application::TogglePause() {
    SetPaused(!privacyPolicy_.IsPaused());
}

void Application::ClearHistory(bool includePinned) {
    // 推进策略代次取消在途捕获并清空历史与缩略图缓存（不动系统剪贴板与外观壁纸）
    privacyPolicy_.AdvanceEpoch();
    storage_.ClearHistory(includePinned);
    if (thumbnailCache_) {
        thumbnailCache_->ClearGpuTextures(window_.IsInRenderFrame());
    }
    window_.NotifyDataChanged();
}

clipboard::PasteOutcome Application::CommitClip(std::int64_t clipId, bool autoPaste) {
    const auto itemOpt = storage_.GetById(clipId);
    if (!itemOpt.has_value()) {
        return clipboard::PasteOutcome::WriteFailed;
    }

    HWND targetWindow = window_.PreviousForegroundWindow();

    if (itemOpt->kind == core::ClipKind::Text) {
        if (autoPaste) {
            window_.Hide();
        }
        const clipboard::PasteOutcome outcome =
            monitor_->WriteTextAndOptionallyPaste(itemOpt->body, targetWindow, autoPaste);
        if (outcome == clipboard::PasteOutcome::CopiedManualPasteRequired) {
            trayIcon_.ShowBalloon("QuickClip", "已写回剪贴板，受目标窗口权限或焦点限制请手动按 Ctrl+V 粘贴", false);
        }
        if (outcome != clipboard::PasteOutcome::WriteFailed) {
            storage_.ReleaseActiveClipboardAssets();
        } else if (autoPaste) {
            window_.ShowAndFocus();
        }
        return outcome;
    }

    if (itemOpt->kind == core::ClipKind::Image) {
        if (itemOpt->assets.empty()) {
            if (mainWindow_) {
                mainWindow_->ShowStatusBanner("原图片缓存已失效，可删除该条记录", true);
                mainWindow_->MarkDirty();
            }
            return clipboard::PasteOutcome::WriteFailed;
        }

        const auto& asset = itemOpt->assets.front();
        const auto fmtOpt = modules::image::ImageFormatFromString(asset.format);
        if (!fmtOpt.has_value()) {
            return clipboard::PasteOutcome::WriteFailed;
        }

        std::vector<std::uint8_t> rawImageBytes;
        try {
            rawImageBytes = storage_.ReadAssetBytes(asset.relpath);
        } catch (const core::CacheFileMissingException&) {
            core::Logger::Instance().Log(
                core::LogLevel::Warn,
                {"storage", core::ErrorCodeToString(core::ErrorCode::CacheFileMissing), -1, 1});
            if (thumbnailCache_) {
                thumbnailCache_->Invalidate(clipId);
            }
            if (mainWindow_) {
                mainWindow_->ShowStatusBanner("原图片缓存已失效，可删除该条记录", true);
                mainWindow_->MarkDirty();
            }
            return clipboard::PasteOutcome::WriteFailed;
        }

        if (autoPaste) {
            window_.Hide();
        }
        const clipboard::PasteOutcome outcome =
            monitor_->WriteImageAndOptionallyPaste(rawImageBytes, *fmtOpt, targetWindow, autoPaste);
        if (outcome == clipboard::PasteOutcome::CopiedManualPasteRequired) {
            trayIcon_.ShowBalloon("QuickClip", "已写回原图到剪贴板，受目标窗口权限或焦点限制请手动按 Ctrl+V 粘贴", false);
        }
        if (outcome != clipboard::PasteOutcome::WriteFailed) {
            storage_.ReleaseActiveClipboardAssets();
        } else if (autoPaste) {
            window_.ShowAndFocus();
        }
        return outcome;
    }

    if (itemOpt->kind == core::ClipKind::File) {
        std::vector<std::string> relpaths;
        std::vector<std::wstring> snapshotPaths;
        try {
            snapshotPaths = storage_.ResolveFileGroupPaths(clipId, relpaths);
        } catch (const core::CacheFileMissingException&) {
            core::Logger::Instance().Log(
                core::LogLevel::Warn,
                {"storage", core::ErrorCodeToString(core::ErrorCode::CacheFileMissing), -1, 1});
            if (mainWindow_) {
                mainWindow_->ShowStatusBanner("文件缓存已失效，整组不可回填，可删除该条记录", true);
                mainWindow_->MarkDirty();
            }
            return clipboard::PasteOutcome::WriteFailed;
        }

        storage_.SetActiveClipboardAssets(relpaths);
        if (autoPaste) {
            window_.Hide();
        }
        const clipboard::PasteOutcome outcome =
            monitor_->WriteFilesAndOptionallyPaste(snapshotPaths, targetWindow, autoPaste);
        if (outcome == clipboard::PasteOutcome::CopiedManualPasteRequired) {
            trayIcon_.ShowBalloon("QuickClip", "已写回文件到剪贴板，受目标窗口权限或焦点限制请手动按 Ctrl+V 粘贴", false);
        }
        if (outcome == clipboard::PasteOutcome::WriteFailed) {
            storage_.ReleaseActiveClipboardAssets();
            if (autoPaste) {
                window_.ShowAndFocus();
            }
        }
        return outcome;
    }

    return clipboard::PasteOutcome::WriteFailed;
}

}  // namespace quickclip::app
