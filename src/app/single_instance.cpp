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

/** 跨进程安全退出消息注册名（供覆盖升级与卸载前停止监听进程） */
constexpr wchar_t kGracefulExitMessageName[] = L"QuickClip.GracefulExitInstance";

}  // namespace

UINT SingleInstanceGuard::ActivateWindowMessage() noexcept {
    static const UINT kMsg = RegisterWindowMessageW(kActivateMessageName);
    return kMsg;
}

UINT SingleInstanceGuard::GracefulExitMessage() noexcept {
    static const UINT kMsg = RegisterWindowMessageW(kGracefulExitMessageName);
    return kMsg;
}

bool SingleInstanceGuard::RequestRunningInstanceExit(DWORD timeoutMs) noexcept {
    HWND existingHwnd = FindWindowW(kMainWindowClassName, nullptr);
    if (existingHwnd == nullptr) {
        return true;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(existingHwnd, &pid);
    HANDLE processHandle = (pid != 0) ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;

    PostMessageW(existingHwnd, GracefulExitMessage(), 0, 0);

    if (processHandle != nullptr) {
        const DWORD waitRes = WaitForSingleObject(processHandle, timeoutMs);
        CloseHandle(processHandle);
        return waitRes == WAIT_OBJECT_0;
    }

    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (GetTickCount64() < deadline) {
        if (FindWindowW(kMainWindowClassName, nullptr) == nullptr) {
            return true;
        }
        Sleep(50);
    }
    return FindWindowW(kMainWindowClassName, nullptr) == nullptr;
}

SingleInstanceGuard::SingleInstanceGuard(const wchar_t* customMutexName) {
    const wchar_t* mutexName =
        (customMutexName != nullptr && customMutexName[0] != L'\0') ? customMutexName : kSingleInstanceMutexName;
    mutexHandle_ = CreateMutexW(nullptr, FALSE, mutexName);
    if (mutexHandle_ == nullptr) {
        throw core::AlreadyRunningException("Unable to create single-instance mutex");
    }

    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // 默认实例名时尝试唤出已有主窗口；自定义测试互斥量不干扰真实主窗口
        if (customMutexName == nullptr) {
            HWND existingHwnd = FindWindowW(kMainWindowClassName, nullptr);
            if (existingHwnd != nullptr) {
                PostMessageW(existingHwnd, ActivateWindowMessage(), 0, 0);
            }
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
