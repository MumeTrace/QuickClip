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

    // 5. 构建主界面视图控制器与宿主窗口
    ui::MainWindowActions uiActions;
    uiActions.onCommitClip = [this](std::int64_t clipId, bool autoPaste) {
        return CommitClip(clipId, autoPaste);
    };
    uiActions.onTogglePause = [this]() { TogglePause(); };
    uiActions.onClearHistory = [this](bool includePinned) { ClearHistory(includePinned); };
    uiActions.onHideWindow = [this]() { window_.Hide(); };
    uiActions.isPaused = [this]() { return privacyPolicy_.IsPaused(); };
    mainWindow_ = std::make_unique<ui::MainWindow>(storage_, std::move(uiActions));

    ui::WindowCallbacks windowCallbacks;
    windowCallbacks.onRender = [this](bool imeComposing) {
        if (mainWindow_) {
            mainWindow_->Render(imeComposing);
        }
    };
    windowCallbacks.onBeforeShow = [this]() {
        if (mainWindow_) {
            mainWindow_->OnWindowShown();
        }
    };
    windowCallbacks.hasActiveModal = [this]() {
        return mainWindow_ ? mainWindow_->HasActiveModal() : false;
    };
    windowCallbacks.onCustomMessage = [this](UINT msg, WPARAM wParam, LPARAM lParam) -> bool {
        if (msg == WM_HOTKEY && static_cast<int>(wParam) == hotkey::HotkeyManager::kToggleWindowHotkeyId) {
            window_.ToggleVisibility();
            return true;
        }
        if (msg == SingleInstanceGuard::ActivateWindowMessage()) {
            window_.ShowAndFocus();
            return true;
        }
        if (msg == ui::Dx11Window::kHistoryUpdatedMessage) {
            if (mainWindow_) {
                mainWindow_->MarkDirty();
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

    // 7. 启动后台管线、注册系统托盘、注册热键（含冲突回退）与剪贴板监听
    pipeline_->Start();

    TrayCallbacks trayCallbacks;
    trayCallbacks.onToggleWindow = [this]() { window_.ToggleVisibility(); };
    trayCallbacks.onTogglePause = [this]() { TogglePause(); };
    trayCallbacks.onClearUnpinned = [this]() { ClearHistory(false); };
    trayCallbacks.onExit = [this]() { window_.RequestQuit(); };
    trayCallbacks.isPaused = [this]() { return privacyPolicy_.IsPaused(); };
    trayIcon_.Create(window_.Handle(), std::move(trayCallbacks));

    const auto hotkeyResult = hotkeyManager_.RegisterWithFallback(
        window_.Handle(), config_.primaryHotkey, config_.fallbackHotkey);
    mainWindow_->SetHotkeyStatus(hotkeyResult.activeHotkey, hotkeyResult.statusNotice);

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

    // 3. 注销热键与移除托盘图标
    hotkeyManager_.Unregister();
    trayIcon_.Remove();

    // 4. 释放 DirectX 11 / ImGui 设备并销毁主窗口
    window_.Destroy();
    mainWindow_.reset();

    // 5. 关闭 SQLite 数据库与脱敏日志
    storage_.Close();
    core::Logger::Instance().Log(core::LogLevel::Info, {"app", "APP_STOPPED", -1, 1});
    core::Logger::Instance().Shutdown();

    singleInstance_.reset();
}

void Application::TogglePause() {
    config_.paused = !privacyPolicy_.IsPaused();
    privacyPolicy_.SetPaused(config_.paused);
    trayIcon_.UpdateTooltip(config_.paused);
    core::ConfigManager::Save(configFilePath_, config_);
    if (mainWindow_) {
        mainWindow_->ShowStatusBanner(config_.paused ? "已暂停剪贴板记录" : "已恢复剪贴板记录");
    }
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
