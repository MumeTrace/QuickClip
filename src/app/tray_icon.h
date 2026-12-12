/**
 * @file tray_icon.h
 * @brief 基础系统托盘图标、气泡通知与右键菜单管理模块
 * @details 提供系统托盘入口（打开剪贴板、设置中心、暂停/恢复记录、清空历史、退出）、
 *          气泡通知，并在 Explorer 重启（TaskbarCreated）后自动恢复托盘图标。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <windows.h>
#include <shellapi.h>

#include <functional>
#include <string_view>

namespace quickclip::app {

/**
 * @brief 系统托盘菜单动作回调集合
 */
struct TrayCallbacks {
    /** 打开或切换主剪贴板窗口 */
    std::function<void()> onToggleWindow;
    /** 直接打开设置中心 */
    std::function<void()> onOpenSettings;
    /** 直接打开“关于”页（查看版本与仓库信息） */
    std::function<void()> onOpenAbout;
    /** 切换暂停/恢复剪贴板记录 */
    std::function<void()> onTogglePause;
    /** 清空非置顶历史记录 */
    std::function<void()> onClearUnpinned;
    /** 安全退出应用程序 */
    std::function<void()> onExit;
    /** 查询当前是否已暂停监听 */
    std::function<bool()> isPaused;
};

/**
 * @brief Windows 系统托盘图标管理器
 */
class TrayIcon {
public:
    /** 托盘图标回调自定义消息编号 */
    static constexpr UINT kTrayCallbackMessage = WM_APP + 101;

    /**
     * @brief 构造系统托盘管理器
     */
    TrayIcon() = default;

    /**
     * @brief 析构并移除系统托盘图标
     */
    ~TrayIcon();

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    /**
     * @brief 创建并注册系统托盘图标
     *
     * @param ownerWindow 接收托盘回调消息的窗口句柄
     * @param callbacks 菜单动作回调集合
     * @return true 注册成功
     */
    bool Create(HWND ownerWindow, TrayCallbacks callbacks);

    /**
     * @brief 移除系统托盘图标
     */
    void Remove() noexcept;

    /**
     * @brief 根据暂停状态刷新托盘悬浮提示文本
     *
     * @param paused 当前是否暂停记录
     */
    void UpdateTooltip(bool paused) noexcept;

    /**
     * @brief 弹出系统托盘气泡通知（仅展示状态或热键冲突提示，不包含剪贴板正文）
     *
     * @param titleUtf8 气泡标题（UTF-8）
     * @param messageUtf8 气泡正文（UTF-8）
     * @param isWarning true 显示警告图标；false 显示普通提示图标
     */
    void ShowBalloon(std::string_view titleUtf8, std::string_view messageUtf8, bool isWarning = false) noexcept;

    /**
     * @brief 尝试处理托盘回调消息与 TaskbarCreated 广播消息
     *
     * @param msg Win32 消息 ID
     * @param wParam WPARAM 参数
     * @param lParam LPARAM 参数
     * @return true 已消费该消息；false 非托盘相关消息
     */
    bool HandleWindowMessage(UINT msg, WPARAM wParam, LPARAM lParam);

private:
    /**
     * @brief 弹出系统托盘右键上下文菜单
     */
    void ShowContextMenu();

    /**
     * @brief 重新向任务栏注册托盘图标（用于初始创建及 Explorer 重启恢复）
     *
     * @return true 注册成功
     */
    bool AddNotifyIcon() noexcept;

    /** 所属窗口句柄 */
    HWND ownerWindow_ = nullptr;
    /** 菜单回调集合 */
    TrayCallbacks callbacks_;
    /** 是否已注册到任务栏通知区 */
    bool added_ = false;
    /** 当前托盘图标资源句柄 */
    HICON icon_ = nullptr;
    /** 当前 icon_ 是否由本对象独占创建（移除时需 DestroyIcon） */
    bool ownsIcon_ = false;
    /** Explorer 重启广播消息 ID */
    UINT taskbarCreatedMsg_ = 0;
};

}  // namespace quickclip::app
