/**
 * @file single_instance.h
 * @brief 当前用户范围单实例互斥与已有实例唤出模块
 * @details 严格落实需求文档第 4.7 节与第二阶段设计文档 2.3：
 *          通过命名互斥量（Local\QuickClip_SingleInstance_Mutex）保证同一用户会话
 *          仅运行一个监听实例；第二实例向已有窗口发送激活消息后优雅退出。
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
     * @brief 构造并尝试抢占当前用户范围的单实例命名互斥量
     *
     * @throws core::AlreadyRunningException 若同用户已存在运行中实例，唤出原实例后抛出该异常
     */
    SingleInstanceGuard();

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

private:
    /** 命名互斥量内核句柄 */
    HANDLE mutexHandle_ = nullptr;
};

}  // namespace quickclip::app
