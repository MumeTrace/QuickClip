/**
 * @file single_instance.h
 * @brief 当前用户范围单实例互斥与已有实例唤出模块
 * @details 通过命名互斥量（Local\QuickClip_SingleInstance_Mutex）保证同一用户会话
 *          仅运行一个监听实例；重复启动时向已有窗口发送激活消息后退出。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <windows.h>

namespace quickclip::app {

/**
 * @brief 当前用户范围单实例守护类
 */
class SingleInstanceGuard {
public:
    /** 主窗口类名，供第二实例定位已有主窗口并发送激活消息 */
    static constexpr wchar_t kMainWindowClassName[] = L"QuickClipMainWindowClass";

    /**
     * @brief 构造并尝试抢占单实例命名互斥量
     *
     * @param customMutexName 可选自定义互斥量名（为空时使用默认当前用户范围互斥量）
     * @throws core::AlreadyRunningException 若已存在运行中实例，唤出原实例后抛出该异常
     */
    explicit SingleInstanceGuard(const wchar_t* customMutexName = nullptr);

    /**
     * @brief 析构并释放命名互斥量句柄
     */
    ~SingleInstanceGuard();

    SingleInstanceGuard(const SingleInstanceGuard&) = delete;
    SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;

    /**
     * @brief 获取跨进程约定的“唤出已有实例窗口”自定义消息 ID
     *
     * @return UINT RegisterWindowMessageW 返回的唯一消息编号
     */
    static UINT ActivateWindowMessage() noexcept;

    /**
     * @brief 获取跨进程约定的“安全退出已有实例”自定义消息 ID（供安装升级与卸载调用）
     *
     * @return UINT RegisterWindowMessageW 返回的唯一消息编号
     */
    static UINT GracefulExitMessage() noexcept;

    /**
     * @brief 向正在运行的同用户 QuickClip 实例发送安全退出消息并等待其完成清理退出
     *
     * @param timeoutMs 最长等待毫秒数（默认 4000ms）
     * @return true 已无运行实例或已成功等待原实例退出；false 超时未退出
     */
    static bool RequestRunningInstanceExit(DWORD timeoutMs = 4000U) noexcept;

private:
    /** 命名互斥量内核句柄 */
    HANDLE mutexHandle_ = nullptr;
};

}  // namespace quickclip::app
