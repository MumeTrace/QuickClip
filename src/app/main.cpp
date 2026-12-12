/**
 * @file main.cpp
 * @brief QuickClip Windows 应用程序入口（wWinMain）
 * @details 初始化 COM 单元与 DPI 感知，并在最顶层捕获全部未处理异常记录原因码，
 *          确保任何单次异常都不会造成静默崩溃或未记录闪退。
 * @author MumeTrace
 * @date 2026-12-08
 */

#include <windows.h>
#include <objbase.h>

#include "app/application.h"
#include "app/single_instance.h"
#include "app/startup_manager.h"
#include "core/exceptions.h"
#include "core/logger.h"

#include <cwctype>
#include <string_view>

namespace {

bool HasCliFlag(std::wstring_view cmdLine, std::wstring_view flag) noexcept {
    if (cmdLine.empty() || flag.empty()) {
        return false;
    }
    std::size_t pos = 0;
    while (pos < cmdLine.size()) {
        while (pos < cmdLine.size() && std::iswspace(cmdLine[pos]) != 0) {
            ++pos;
        }
        if (pos >= cmdLine.size()) {
            break;
        }
        const bool quoted = (cmdLine[pos] == L'"');
        if (quoted) {
            ++pos;
        }
        const std::size_t start = pos;
        while (pos < cmdLine.size()) {
            if (quoted) {
                if (cmdLine[pos] == L'"') {
                    break;
                }
            } else if (std::iswspace(cmdLine[pos]) != 0) {
                break;
            }
            ++pos;
        }
        const std::wstring_view token = cmdLine.substr(start, pos - start);
        if (quoted && pos < cmdLine.size() && cmdLine[pos] == L'"') {
            ++pos;
        }
        if (token.size() == flag.size()) {
            bool matched = true;
            for (std::size_t i = 0; i < token.size(); ++i) {
                if (std::towlower(token[i]) != std::towlower(flag[i])) {
                    matched = false;
                    break;
                }
            }
            if (matched) {
                return true;
            }
        }
    }
    return false;
}

}  // namespace

/**
 * @brief Windows GUI 应用程序主入口函数
 *
 * @param hInstance 当前应用实例句柄
 * @param hPrevInstance 历史兼容参数（恒为空）
 * @param lpCmdLine 宽字符命令行参数
 * @param nCmdShow 初始窗口显示模式
 * @return int 进程退出码
 */
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdShow) {
    (void)hPrevInstance;
    (void)nCmdShow;

    // 供覆盖升级与卸载程序安全停止后台运行的 QuickClip 实例（先刷盘关库再退出）
    if (lpCmdLine != nullptr && HasCliFlag(lpCmdLine, L"--quit")) {
        return quickclip::app::SingleInstanceGuard::RequestRunningInstanceExit(4000U) ? 0 : 2;
    }

    const bool launchedFromAutostart =
        (lpCmdLine != nullptr) && quickclip::app::StartupManager::HasAutostartFlag(lpCmdLine);

    // 启用每显示器高 DPI 感知，避免高分屏界面模糊
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int exitCode = 0;

    try {
        quickclip::app::Application app;
        exitCode = app.Run(hInstance, launchedFromAutostart);
    } catch (const quickclip::core::QuickClipException& ex) {
        quickclip::core::Logger::Instance().Log(
            quickclip::core::LogLevel::Error,
            {"main", quickclip::core::ErrorCodeToString(ex.Code()), -1, 1});
        exitCode = 1;
    } catch (...) {
        quickclip::core::Logger::Instance().Log(
            quickclip::core::LogLevel::Error,
            {"main", "FATAL_UNHANDLED_EXCEPTION", -1, 1});
        exitCode = 1;
    }

    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
    return exitCode;
}
