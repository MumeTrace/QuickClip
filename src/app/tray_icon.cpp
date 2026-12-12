/**
 * @file tray_icon.cpp
 * @brief 基础系统托盘图标、气泡通知与右键菜单管理实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "app/tray_icon.h"

#include <cwchar>
#include <string>

#include "resource.h"

namespace quickclip::app {

namespace {

/** 托盘图标固定标识 ID */
constexpr UINT kTrayIconId = 1;

/** 托盘右键菜单命令 ID 定义 */
constexpr UINT kCmdOpen = 2001;
constexpr UINT kCmdSettings = 2002;
constexpr UINT kCmdTogglePause = 2003;
constexpr UINT kCmdClearUnpinned = 2004;
constexpr UINT kCmdAbout = 2005;
constexpr UINT kCmdExit = 2006;

/**
 * @brief 将 UTF-8 短文案转换为 Win32 宽字符串（仅用于托盘气泡提示）
 *
 * @param utf8 UTF-8 文本视图
 * @return std::wstring 宽字符串
 */
std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
    return wide;
}

}  // namespace

TrayIcon::~TrayIcon() {
    Remove();
}

bool TrayIcon::Create(HWND ownerWindow, TrayCallbacks callbacks) {
    Remove();
    ownerWindow_ = ownerWindow;
    callbacks_ = std::move(callbacks);
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

    // 按系统当前托盘小图标像素尺寸加载嵌入的多尺寸应用图标，无资源时回退系统默认图标
    const int iconW = GetSystemMetrics(SM_CXSMICON);
    const int iconH = GetSystemMetrics(SM_CYSMICON);
    icon_ = static_cast<HICON>(LoadImageW(
        GetModuleHandleW(nullptr),
        MAKEINTRESOURCEW(IDI_QUICKCLIP_APP),
        IMAGE_ICON,
        iconW > 0 ? iconW : 16,
        iconH > 0 ? iconH : 16,
        LR_DEFAULTCOLOR));
    if (icon_ != nullptr) {
        ownsIcon_ = true;
    } else {
        icon_ = LoadIconW(nullptr, IDI_APPLICATION);
        ownsIcon_ = false;
    }
    return AddNotifyIcon();
}

bool TrayIcon::AddNotifyIcon() noexcept {
    if (ownerWindow_ == nullptr) {
        return false;
    }

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = ownerWindow_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kTrayCallbackMessage;
    nid.hIcon = icon_;
    const bool paused = callbacks_.isPaused ? callbacks_.isPaused() : false;
    wcsncpy_s(
        nid.szTip,
        _countof(nid.szTip),
        paused ? L"QuickClip（已暂停记录）" : L"QuickClip（正在记录）",
        _TRUNCATE);

    if (Shell_NotifyIconW(NIM_ADD, &nid) == FALSE) {
        return false;
    }

    added_ = true;
    return true;
}

void TrayIcon::Remove() noexcept {
    if (added_ && ownerWindow_ != nullptr) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(NOTIFYICONDATAW);
        nid.hWnd = ownerWindow_;
        nid.uID = kTrayIconId;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        added_ = false;
    }
    if (ownsIcon_ && icon_ != nullptr) {
        DestroyIcon(icon_);
    }
    icon_ = nullptr;
    ownsIcon_ = false;
    ownerWindow_ = nullptr;
}

void TrayIcon::UpdateTooltip(bool paused) noexcept {
    if (!added_ || ownerWindow_ == nullptr) {
        return;
    }

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = ownerWindow_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_TIP;
    wcsncpy_s(
        nid.szTip,
        _countof(nid.szTip),
        paused ? L"QuickClip（已暂停记录）" : L"QuickClip（正在记录）",
        _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::ShowBalloon(std::string_view titleUtf8, std::string_view messageUtf8, bool isWarning) noexcept {
    if (!added_ || ownerWindow_ == nullptr) {
        return;
    }

    const std::wstring wideTitle = Utf8ToWide(titleUtf8);
    const std::wstring wideMessage = Utf8ToWide(messageUtf8);

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = ownerWindow_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = isWarning ? NIIF_WARNING : NIIF_INFO;
    wcsncpy_s(nid.szInfoTitle, _countof(nid.szInfoTitle), wideTitle.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, _countof(nid.szInfo), wideMessage.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

bool TrayIcon::HandleWindowMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    (void)wParam;
    if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
        // Explorer 重启后自动重新注册托盘入口
        added_ = false;
        AddNotifyIcon();
        return true;
    }

    if (msg != kTrayCallbackMessage) {
        return false;
    }

    switch (LOWORD(lParam)) {
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
            if (callbacks_.onToggleWindow) {
                callbacks_.onToggleWindow();
            }
            return true;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
            ShowContextMenu();
            return true;
        default:
            return true;
    }
}

void TrayIcon::ShowContextMenu() {
    if (ownerWindow_ == nullptr) {
        return;
    }

    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }

    const bool paused = callbacks_.isPaused ? callbacks_.isPaused() : false;
    AppendMenuW(menu, MF_STRING, kCmdOpen, L"打开剪贴板");
    AppendMenuW(menu, MF_STRING, kCmdSettings, L"设置中心...");
    AppendMenuW(menu, MF_STRING, kCmdTogglePause, paused ? L"恢复记录" : L"暂停记录");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdClearUnpinned, L"清空历史（保留置顶）");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdAbout, L"关于 QuickClip...");
    AppendMenuW(menu, MF_STRING, kCmdExit, L"退出 QuickClip");

    POINT cursorPos{};
    GetCursorPos(&cursorPos);

    // 按 Win32 托盘菜单规范先置前台，确保点击空白处可自动收起菜单
    SetForegroundWindow(ownerWindow_);
    const UINT cmd = static_cast<UINT>(TrackPopupMenu(
        menu,
        TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
        cursorPos.x,
        cursorPos.y,
        0,
        ownerWindow_,
        nullptr));
    PostMessageW(ownerWindow_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
        case kCmdOpen:
            if (callbacks_.onToggleWindow) {
                callbacks_.onToggleWindow();
            }
            break;
        case kCmdSettings:
            if (callbacks_.onOpenSettings) {
                callbacks_.onOpenSettings();
            }
            break;
        case kCmdTogglePause:
            if (callbacks_.onTogglePause) {
                callbacks_.onTogglePause();
            }
            break;
        case kCmdClearUnpinned:
            if (callbacks_.onClearUnpinned) {
                callbacks_.onClearUnpinned();
            }
            break;
        case kCmdAbout:
            if (callbacks_.onOpenAbout) {
                callbacks_.onOpenAbout();
            } else if (callbacks_.onOpenSettings) {
                callbacks_.onOpenSettings();
            }
            break;
        case kCmdExit:
            if (callbacks_.onExit) {
                callbacks_.onExit();
            }
            break;
        default:
            break;
    }
}

}  // namespace quickclip::app
