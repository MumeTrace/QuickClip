/**
 * @file application.cpp
 * @brief QuickClip 应用程序总装与生命周期管理实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "app/application.h"

#include "core/config.h"
#include "core/exceptions.h"
#include "core/logger.h"

namespace quickclip::app {

namespace {

/** 主剪贴板历史列表窗口默认客户区尺寸（严格对齐 prototype/剪贴板原型-总览.html 360x520） */
constexpr int kClipboardWindowWidth = 360;
constexpr int kClipboardWindowHeight = 520;

/** 设置中心窗口默认客户区尺寸（对齐 prototype/设置界面原型.html 宽窗布局，宽于 560px 阈值） */
constexpr int kSettingsWindowWidth = 760;
constexpr int kSettingsWindowHeight = 540;

}  // namespace

Application::~Application() {
    Shutdown();
}

int Application::Run(HINSTANCE instance) {
    // 1. 最先执行单实例检测：若同用户已有实例在运行，唤醒原窗口并直接退出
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
    privacyPolicy_.UpdateFromConfig(config_);

    // 3. 打开 SQLite 数据库；若数据库损坏或磁盘异常，保留原文件并降级为内存临时模式
    const std::filesystem::path dbPath = dataDir / "quickclip.db";
    try {
        storage_.Open(dbPath);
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

    // 5. 构建主历史列表视图控制器与设置中心视图控制器
    ui::MainWindowActions uiActions;
    uiActions.onCommitClip = [this](std::int64_t clipId, bool autoPaste) {
        return CommitClip(clipId, autoPaste);
    };
    uiActions.onTogglePause = [this]() { TogglePause(); };
    uiActions.onClearHistory = [this](bool includePinned) { ClearHistory(includePinned); };
    uiActions.onOpenSettings = [this]() { ShowSettingsView(); };
    uiActions.onHideWindow = [this]() { window_.Hide(); };
    uiActions.isPaused = [this]() { return privacyPolicy_.IsPaused(); };
    mainWindow_ = std::make_unique<ui::MainWindow>(storage_, std::move(uiActions));

    ui::SettingsActions settingsActions;
    settingsActions.onApplyLimits = [this](std::uint32_t maxCount, std::uint64_t maxBytes, std::uint64_t& outEvicted) {
        return ApplyStorageLimits(maxCount, maxBytes, outEvicted);
    };
    settingsActions.onClearHistory = [this](bool includePinned) { ClearHistory(includePinned); };
    settingsActions.onSetPaused = [this](bool paused) { SetPaused(paused); };
    settingsActions.onSetStrictMode = [this](bool strictMode) { SetStrictMode(strictMode); };
    settingsActions.onSetExcludedApps = [this](const std::vector<std::string>& apps) { SetExcludedApps(apps); };
    settingsActions.onChangePrimaryHotkey = [this](std::string_view primaryHotkey) {
        config_.primaryHotkey = std::string(primaryHotkey);
        config_.fallbackHotkey = (config_.primaryHotkey == "Win+V") ? "Ctrl+Alt+V" : "Win+V";
        core::ConfigManager::Save(configFilePath_, config_);
        return RebindHotkeys(false);
    };
    settingsActions.onResetDefaults = [this]() { ResetDefaultSettings(); };
    settingsActions.onBackToClipboard = [this]() { ShowClipboardView(); };
    settingsWindow_ = std::make_unique<ui::SettingsWindow>(storage_, std::move(settingsActions));

    ui::WindowCallbacks windowCallbacks;
    windowCallbacks.onRender = [this](bool imeComposing) {
        if (showingSettings_) {
            if (settingsWindow_) {
                settingsWindow_->Render();
            }
        } else if (mainWindow_) {
            mainWindow_->Render(imeComposing);
        }
    };
    windowCallbacks.onBeforeShow = [this]() {
        if (showingSettings_) {
            if (settingsWindow_) {
                settingsWindow_->MarkDirty();
            }
        } else if (mainWindow_) {
            mainWindow_->OnWindowShown();
        }
    };
    windowCallbacks.hasActiveModal = [this]() {
        if (showingSettings_) {
            return settingsWindow_ ? settingsWindow_->HasActiveModal() : false;
        }
        return mainWindow_ ? mainWindow_->HasActiveModal() : false;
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

    if (!window_.Create(instance, std::move(windowCallbacks))) {
        Shutdown();
        return 1;
    }

    // 6. 绑定后台数据落盘通知 -> 唤醒界面刷新
    pipeline_->SetHistoryChangedCallback([this](const storage::UpsertResult& result) {
        if (mainWindow_ && result.status == storage::UpsertStatus::RejectedPinnedFull) {
            mainWindow_->ShowStatusBanner("置顶记录已占满上限，请取消部分置顶或调高限额");
        }
        window_.NotifyDataChanged();
    });

    // 7. 启动后台管线、注册系统托盘、绑定全局热键（含 Win+V 精准接管与气泡提示）与剪贴板监听
    pipeline_->Start();

    TrayCallbacks trayCallbacks;
    trayCallbacks.onToggleWindow = [this]() {
        if (window_.IsVisible() && !showingSettings_) {
            window_.Hide();
        } else {
            ShowClipboardView();
        }
    };
    trayCallbacks.onOpenSettings = [this]() { ShowSettingsView(); };
    trayCallbacks.onTogglePause = [this]() { TogglePause(); };
    trayCallbacks.onClearUnpinned = [this]() { ClearHistory(false); };
    trayCallbacks.onExit = [this]() { window_.RequestQuit(); };
    trayCallbacks.isPaused = [this]() { return privacyPolicy_.IsPaused(); };
    trayIcon_.Create(window_.Handle(), std::move(trayCallbacks));

    RebindHotkeys(true);
    monitor_->Start(instance, config_.maxTextBytes);

    // 8. 进入主事件循环
    const int exitCode = window_.RunMessageLoop();
    Shutdown();
    return exitCode;
}

void Application::Shutdown() noexcept {
    if (shutdownDone_) {
        return;
    }
    shutdownDone_ = true;

    // 严格按第二阶段 2.3 退出顺序收敛：
    // 1. 停止剪贴板监听并取消在途重试定时器
    if (monitor_) {
        monitor_->Stop();
        monitor_.reset();
    }

    // 2. 停止后台解码与入库工作线程
    if (pipeline_) {
        pipeline_->Stop();
        pipeline_.reset();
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
    showingSettings_ = false;
    window_.SetTitle(L"QuickClip 剪贴板历史");
    window_.SetWindowSize(kClipboardWindowWidth, kClipboardWindowHeight);
    window_.ShowAndFocus();
}

void Application::ShowSettingsView() {
    showingSettings_ = true;
    if (settingsWindow_) {
        settingsWindow_->OpenDefaultTab();
        settingsWindow_->SyncFromConfig(config_, hotkeyManager_.ActiveHotkey(), lastHotkeyNotice_);
    }
    window_.SetTitle(L"QuickClip - 设置中心");
    window_.SetWindowSize(kSettingsWindowWidth, kSettingsWindowHeight);
    window_.ShowAndFocus();
}

std::string Application::RebindHotkeys(bool notifyBalloon) {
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
        } else {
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
        mainWindow_->ShowStatusBanner(config_.paused ? "已暂停剪贴板记录" : "已恢复剪贴板记录");
    }
    if (settingsWindow_) {
        settingsWindow_->SyncLiveStatus(config_.paused, hotkeyManager_.ActiveHotkey(), lastHotkeyNotice_);
    }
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

void Application::ResetDefaultSettings() {
    const std::filesystem::path preservedDataDir = config_.dataDir;
    config_ = core::AppConfig{};
    config_.dataDir = preservedDataDir;

    privacyPolicy_.UpdateFromConfig(config_);
    if (pipeline_) {
        pipeline_->UpdateConfig(config_);
    }
    if (monitor_) {
        monitor_->SetMaxTextBytes(config_.maxTextBytes);
    }
    trayIcon_.UpdateTooltip(config_.paused);
    core::ConfigManager::Save(configFilePath_, config_);
    RebindHotkeys(false);
    window_.NotifyDataChanged();
}

void Application::TogglePause() {
    SetPaused(!privacyPolicy_.IsPaused());
}

void Application::ClearHistory(bool includePinned) {
    // 先推进策略代次取消所有在途捕获任务，再执行逻辑清空（不动当前系统剪贴板）
    privacyPolicy_.AdvanceEpoch();
    storage_.ClearHistory(includePinned);
    window_.NotifyDataChanged();
}

clipboard::PasteOutcome Application::CommitClip(std::int64_t clipId, bool autoPaste) {
    const auto itemOpt = storage_.GetById(clipId);
    if (!itemOpt.has_value() || itemOpt->kind != core::ClipKind::Text) {
        return clipboard::PasteOutcome::WriteFailed;
    }

    // 自动粘贴前先隐藏自身窗口，再向唤出前记录的目标窗口写回与发送粘贴
    HWND targetWindow = window_.PreviousForegroundWindow();
    if (autoPaste) {
        window_.Hide();
    }

    const clipboard::PasteOutcome outcome =
        monitor_->WriteTextAndOptionallyPaste(itemOpt->body, targetWindow, autoPaste);

    if (outcome == clipboard::PasteOutcome::WriteFailed && autoPaste) {
        // 写回失败时重新显示窗口以保持选区与操作上下文（第一阶段 3.1）
        window_.ShowAndFocus();
    }

    return outcome;
}

}  // namespace quickclip::app
