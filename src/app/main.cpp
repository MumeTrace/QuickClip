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
#include "app/startup_manager.h"
#include "core/exceptions.h"
#include "core/logger.h"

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
