/**
 * @file application.h
 * @brief QuickClip 应用程序总装与生命周期管理器
 * @details 负责按严格顺序初始化并组装单实例守护、日志、配置、SQLite 存储、
 *          隐私策略、后台管线、Win32 剪贴板监听、全局热键、系统托盘与 ImGui 主窗口，
 *          并在退出时严格按“停止监听 → 取消重试 → 停止工作线程 → 释放设备 → 销毁窗口”顺序收敛。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <windows.h>

#include <memory>

#include "app/single_instance.h"
#include "app/tray_icon.h"
#include "clipboard/clipboard_pipeline.h"
#include "clipboard/privacy_policy.h"
#include "clipboard/win32_clipboard_monitor.h"
#include "core/models.h"
#include "hotkey/hotkey_manager.h"
#include "storage/sqlite_storage.h"
#include "ui/dx11_window.h"
#include "ui/main_window.h"

namespace quickclip::app {

/**
 * @brief QuickClip 主应用控制器
 */
class Application {
public:
    /**
     * @brief 构造主应用控制器
     */
    Application() = default;

    /**
     * @brief 析构并确保所有子系统有序释放
     */
    ~Application();

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    /**
     * @brief 启动并运行 QuickClip 主循环
     *
     * @param instance Win32 应用实例句柄
     * @return int 进程退出码（0 表示正常退出）
     */
    int Run(HINSTANCE instance);

private:
    /**
     * @brief 按第二阶段 2.3 规范执行严格有序退出清理
     */
    void Shutdown() noexcept;

    /**
     * @brief 响应全局暂停/恢复切换并同步配置与托盘提示
     */
    void TogglePause();

    /**
     * @brief 响应清空历史动作（同步推进策略代次以取消在途任务）
     *
     * @param includePinned 是否同时清空置顶项
     */
    void ClearHistory(bool includePinned);

    /**
     * @brief 提交选中记录写回系统剪贴板并按需自动粘贴
     *
     * @param clipId 目标记录稳定 ID
     * @param autoPaste 是否自动粘贴
     * @return clipboard::PasteOutcome 执行结果
     */
    clipboard::PasteOutcome CommitClip(std::int64_t clipId, bool autoPaste);

    /** 单实例互斥守护 */
    std::unique_ptr<SingleInstanceGuard> singleInstance_;
    /** 应用配置 */
    core::AppConfig config_;
    /** 配置文件完整路径 */
    std::filesystem::path configFilePath_;
    /** SQLite 持久化与内存降级存储 */
    storage::SqliteStorage storage_;
    /** 隐私过滤与策略代次管理器 */
    clipboard::PrivacyPolicy privacyPolicy_;
    /** 后台异步解码与入库管线 */
    std::unique_ptr<clipboard::ClipboardPipeline> pipeline_;
    /** Win32 剪贴板监听器 */
    std::unique_ptr<clipboard::Win32ClipboardMonitor> monitor_;
    /** 全局热键管理器 */
    hotkey::HotkeyManager hotkeyManager_;
    /** 系统托盘管理器 */
    TrayIcon trayIcon_;
    /** 主界面视图控制器 */
    std::unique_ptr<ui::MainWindow> mainWindow_;
    /** DirectX 11 宿主窗口 */
    ui::Dx11Window window_;
    /** 是否已执行过清理 */
    bool shutdownDone_ = false;
};

}  // namespace quickclip::app
