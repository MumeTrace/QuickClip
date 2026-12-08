/**
 * @file single_instance.cpp
 * @brief 当前用户范围单实例互斥与已有实例唤出实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "app/single_instance.h"

#include "core/exceptions.h"
#include "core/logger.h"

namespace quickclip::app {

namespace {

/** 仅限当前用户会话命名空间的互斥量名称 */
constexpr wchar_t kSingleInstanceMutexName[] = L"Local\\QuickClip_SingleInstance_Mutex";

/** 跨进程唤出消息注册名 */
constexpr wchar_t kActivateMessageName[] = L"QuickClip.ActivateExistingInstance";

}  // namespace

UINT SingleInstanceGuard::ActivateWindowMessage() noexcept {
    static const UINT kMsg = RegisterWindowMessageW(kActivateMessageName);
    return kMsg;
}

SingleInstanceGuard::SingleInstanceGuard() {
    mutexHandle_ = CreateMutexW(nullptr, FALSE, kSingleInstanceMutexName);
    if (mutexHandle_ == nullptr) {
        throw core::AlreadyRunningException("Unable to create single-instance mutex");
    }

    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // 定位已有实例主窗口并通知其唤出，随后释放句柄并抛出多实例异常退出新进程
        HWND existingHwnd = FindWindowW(kMainWindowClassName, nullptr);
        if (existingHwnd != nullptr) {
            PostMessageW(existingHwnd, ActivateWindowMessage(), 0, 0);
        }
        CloseHandle(mutexHandle_);
        mutexHandle_ = nullptr;

        core::Logger::Instance().Log(
            core::LogLevel::Info,
            {"app", core::ErrorCodeToString(core::ErrorCode::AlreadyRunning), -1, 1});
        throw core::AlreadyRunningException("QuickClip is already running for this user");
    }
}

SingleInstanceGuard::~SingleInstanceGuard() {
    if (mutexHandle_ != nullptr) {
        CloseHandle(mutexHandle_);
        mutexHandle_ = nullptr;
    }
}

}  // namespace quickclip::app
