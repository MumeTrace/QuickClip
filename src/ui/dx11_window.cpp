/**
 * @file dx11_window.cpp
 * @brief Win32 + DirectX 11 + Dear ImGui 宿主窗口与事件驱动按需渲染循环实现
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "ui/dx11_window.h"

#include <dwmapi.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>

#include "app/single_instance.h"
#include "core/logger.h"
#include "resource.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace quickclip::ui {

namespace {

constexpr int kDefaultLogicalWidth = 360;
constexpr int kDefaultLogicalHeight = 520;
constexpr int kResizeBorderPx = 5;
constexpr float kSubtleWindowCornerLogicalPx = 6.0f;

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
constexpr DWORD kDwmUseImmersiveDarkMode = 20;
#else
constexpr DWORD kDwmUseImmersiveDarkMode = DWMWA_USE_IMMERSIVE_DARK_MODE;
#endif

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
constexpr DWORD kDwmWindowCornerPreference = 33;
constexpr DWORD kDwmCornerDoNotRound = 1;
constexpr DWORD kDwmCornerRound = 2;
#else
constexpr DWORD kDwmWindowCornerPreference = DWMWA_WINDOW_CORNER_PREFERENCE;
constexpr DWORD kDwmCornerDoNotRound = DWMWCP_DONOTROUND;
constexpr DWORD kDwmCornerRound = DWMWCP_ROUND;
#endif

/**
 * @brief 读取目标窗口的实时 DPI，若系统不支持则回退 96
 */
UINT QueryWindowDpi(HWND hwnd) noexcept {
    if (hwnd != nullptr) {
        const UINT dpi = GetDpiForWindow(hwnd);
        if (dpi >= 72U && dpi <= 480U) {
            return dpi;
        }
    }
    return 96U;
}

/**
 * @brief 根据逻辑尺寸、窗口样式与 DPI 计算包含非客户区的物理窗口像素尺寸
 */
SIZE ComputePhysicalWindowSize(int logicalW, int logicalH, DWORD style, DWORD exStyle, UINT dpi) noexcept {
    const float scale = static_cast<float>(dpi) / 96.0f;
    const int clientW = std::max(280, static_cast<int>(std::lround(static_cast<float>(logicalW) * scale)));
    const int clientH = std::max(320, static_cast<int>(std::lround(static_cast<float>(logicalH) * scale)));

    if ((style & WS_CAPTION) == 0) {
        // 无边框模式下 WM_NCCALCSIZE 让客户区占满整个外框，物理尺寸即客户区尺寸
        return SIZE{clientW, clientH};
    }

    RECT rc{0, 0, clientW, clientH};
    if (!AdjustWindowRectExForDpi(&rc, style, FALSE, exStyle, dpi)) {
        AdjustWindowRectEx(&rc, style, FALSE, exStyle);
    }
    return SIZE{rc.right - rc.left, rc.bottom - rc.top};
}

}  // namespace

Dx11Window::~Dx11Window() {
    Destroy();
}

std::uint64_t Dx11Window::NowMonotonicUs() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

std::uint64_t Dx11Window::NowMonotonicMs() noexcept {
    return NowMonotonicUs() / 1000ULL;
}

bool Dx11Window::Create(HINSTANCE instance,
                        WindowCallbacks callbacks,
                        const WindowAppearanceOptions& initialAppearance) {
    instance_ = instance;
    callbacks_ = std::move(callbacks);
    appearance_ = initialAppearance;
    logicalWidth_ = kDefaultLogicalWidth;
    logicalHeight_ = kDefaultLogicalHeight;

    systemDark_ = DetectSystemDarkTheme();
    highContrast_ = DetectSystemHighContrast();
    palette_ = ResolveThemePalette(appearance_.themeMode, systemDark_, highContrast_);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = &Dx11Window::WindowProc;
    wc.hInstance = instance_;
    wc.hIcon = static_cast<HICON>(LoadImageW(
        instance_,
        MAKEINTRESOURCEW(IDI_QUICKCLIP_APP),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXICON),
        GetSystemMetrics(SM_CYICON),
        LR_DEFAULTCOLOR | LR_SHARED));
    wc.hIconSm = static_cast<HICON>(LoadImageW(
        instance_,
        MAKEINTRESOURCEW(IDI_QUICKCLIP_APP),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR | LR_SHARED));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = app::SingleInstanceGuard::kMainWindowClassName;

    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    const bool tryComposition = appearance_.borderlessWindow;
    const DWORD style = tryComposition
                            ? (WS_POPUP | WS_MINIMIZEBOX)
                            : (WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX);
    const DWORD exStyle = tryComposition
                              ? (WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP)
                              : (WS_EX_TOPMOST | WS_EX_TOOLWINDOW);
    const SIZE initSize = ComputePhysicalWindowSize(logicalWidth_, logicalHeight_, style, exStyle, 96U);

    hwnd_ = CreateWindowExW(
        exStyle,
        app::SingleInstanceGuard::kMainWindowClassName,
        L"QuickClip 剪贴板历史",
        style,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        initSize.cx,
        initSize.cy,
        nullptr,
        nullptr,
        instance_,
        this);

    if (hwnd_ == nullptr) {
        return false;
    }

    noRedirectionBitmap_ = tryComposition;
    dpi_ = QueryWindowDpi(hwnd_);
    dpiScale_ = static_cast<float>(dpi_) / 96.0f;

    bool d3dReady = false;
    if (tryComposition) {
        d3dReady = CreateCompositionSwapChain(hwnd_);
        if (!d3dReady) {
            // 极老驱动不支持 DirectComposition 时，无感重建普通窗口并回退常规交换链
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
            noRedirectionBitmap_ = false;
            compositionActive_ = false;
            const DWORD fbStyle = WS_POPUP | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX;
            const DWORD fbExStyle = WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
            const SIZE fbSize = ComputePhysicalWindowSize(logicalWidth_, logicalHeight_, fbStyle, fbExStyle, dpi_);
            hwnd_ = CreateWindowExW(
                fbExStyle,
                app::SingleInstanceGuard::kMainWindowClassName,
                L"QuickClip 剪贴板历史",
                fbStyle,
                CW_USEDEFAULT,
                CW_USEDEFAULT,
                fbSize.cx,
                fbSize.cy,
                nullptr,
                nullptr,
                instance_,
                this);
            if (hwnd_ == nullptr) {
                return false;
            }
            d3dReady = CreateDeviceD3D(hwnd_);
        }
    } else {
        d3dReady = CreateDeviceD3D(hwnd_);
    }

    if (!d3dReady) {
        Destroy();
        return false;
    }

    ApplyWindowStyleAndFrame();
    SetWindowSize(logicalWidth_, logicalHeight_);
    ApplyWindowOpacity();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    // 禁用 ImGui 内置键盘焦点导航，由主界面统一接管方向键、Enter 与 Esc
    io.IniFilename = nullptr;

    ApplyThemeToImGuiStyle(palette_, dpiScale_);
    LoadFontsForScale(dpiScale_);
    styleNeedsApply_ = false;
    fontsNeedRebuild_ = false;

    if (!ImGui_ImplWin32_Init(hwnd_) || !ImGui_ImplDX11_Init(d3dDevice_, d3dDeviceContext_)) {
        Destroy();
        return false;
    }
    imguiInitialized_ = true;

    // 启动即完成字体 GPU 上传并释放 CPU 侧 TTF 原文件与 RGBA32 像素拷贝，再修剪后台驱动缓存
    if (ImGui_ImplDX11_CreateDeviceObjects()) {
        ReleaseFontCpuBuffers();
    }

    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
    scheduler_.SetVisible(false);
    TrimGraphicsMemory();
    return true;
}

void Dx11Window::Destroy() noexcept {
    if (imguiInitialized_) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        imguiInitialized_ = false;
    }

    CleanupDeviceD3D();

    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    visible_ = false;
    scheduler_.SetVisible(false);
}

int Dx11Window::RunMessageLoop() {
    MSG msg{};
    bool running = true;

    while (running) {
        // 窗口隐藏或最小化时完全阻塞在 GetMessageW 上，0 忙轮询、0 Present
        if (!visible_ || (hwnd_ != nullptr && IsIconic(hwnd_) != FALSE)) {
            scheduler_.SetMinimized(hwnd_ != nullptr && IsIconic(hwnd_) != FALSE);
            const BOOL ret = GetMessageW(&msg, nullptr, 0, 0);
            if (ret <= 0) {
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }

        // 先排空本轮队列内的全部 Win32 消息，将连续输入/尺寸/数据变更合并到同一帧处理
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE) != FALSE) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if (!running) {
            break;
        }

        if (!visible_ || (hwnd_ != nullptr && IsIconic(hwnd_) != FALSE)) {
            continue;
        }

        // 1. D3D11 设备丢失时尝试自动重建并请求首帧，不中断监听与存储
        if (scheduler_.IsDeviceLost()) {
            if (!RecoverDeviceD3D()) {
                MsgWaitForMultipleObjects(0, nullptr, FALSE, RenderScheduler::kOccludedProbeIntervalMs, QS_ALLINPUT);
                continue;
            }
        }

        // 2. 交换链处于遮挡态时仅低频探测恢复，不提交绘制帧
        if (scheduler_.IsOccluded() && swapChain_ != nullptr) {
            const HRESULT testHr = swapChain_->Present(0, DXGI_PRESENT_TEST);
            if (testHr == DXGI_STATUS_OCCLUDED) {
                MsgWaitForMultipleObjects(0, nullptr, FALSE, RenderScheduler::kOccludedProbeIntervalMs, QS_ALLINPUT);
                continue;
            }
            if (testHr == DXGI_ERROR_DEVICE_REMOVED || testHr == DXGI_ERROR_DEVICE_RESET) {
                scheduler_.OnDeviceLost();
                continue;
            }
            scheduler_.SetOccluded(false);
        }

        // 3. 处理挂起的交换链尺寸调整
        if (pendingResizeWidth_ != 0 && pendingResizeHeight_ != 0 && swapChain_ != nullptr) {
            CleanupRenderTarget();
            const HRESULT resizeHr = swapChain_->ResizeBuffers(
                0, pendingResizeWidth_, pendingResizeHeight_, DXGI_FORMAT_UNKNOWN, 0);
            pendingResizeWidth_ = 0;
            pendingResizeHeight_ = 0;
            if (resizeHr == DXGI_ERROR_DEVICE_REMOVED || resizeHr == DXGI_ERROR_DEVICE_RESET) {
                scheduler_.OnDeviceLost();
                continue;
            }
            CreateRenderTarget();
            scheduler_.MarkDirty();
        }

        // 4. 仅在 dirty、连续动画、输入收敛帧或定时到期时才执行 NewFrame -> Render -> Present
        const std::uint64_t nowUs = NowMonotonicUs();
        const std::uint64_t nowMs = nowUs / 1000ULL;
        if (scheduler_.ShouldRenderNow(nowMs)) {
            RenderFrame(nowUs);
        }

        // 在 ImGui 帧完全结束后安全执行延后动作（如视图切换、改变样式、原生选图对话框）
        if (!pendingUiActions_.empty()) {
            FlushPendingUiActions();
            continue;
        }

        // 5. 计算下一轮阻塞等待时长：静止且无动画/光标闪烁需求时为 INFINITE（零连续 Present）
        const std::uint32_t waitMs = scheduler_.ComputeWaitTimeoutMs(NowMonotonicMs());
        if (waitMs > 0U && PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE) == FALSE) {
            const DWORD timeout = (waitMs == RenderScheduler::kWaitInfinite) ? INFINITE : static_cast<DWORD>(waitMs);
            MsgWaitForMultipleObjectsEx(0, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
    }

    return static_cast<int>(msg.wParam);
}

void Dx11Window::RequestQuit() noexcept {
    PostQuitMessage(0);
}

void Dx11Window::ShowAndFocus() {
    if (hwnd_ == nullptr) {
        return;
    }

    // 仅在窗口由隐藏变为显示前记录外部前台窗口，避免误把自身记录为粘贴目标
    HWND currentForeground = GetForegroundWindow();
    if (currentForeground != nullptr && currentForeground != hwnd_) {
        previousForegroundWindow_ = currentForeground;
    }

    if (callbacks_.onBeforeShow) {
        callbacks_.onBeforeShow();
    }

    PositionWindowForShow();
    ShowWindow(hwnd_, SW_SHOW);

    // 若因前台锁导致 SetForegroundWindow 首次失败，短时附着当前前台线程输入队列完成置前并立即分离
    if (!SetForegroundWindow(hwnd_)) {
        HWND fg = GetForegroundWindow();
        const DWORD fgThread = (fg != nullptr) ? GetWindowThreadProcessId(fg, nullptr) : 0;
        const DWORD selfThread = GetCurrentThreadId();
        if (fgThread != 0 && fgThread != selfThread) {
            AttachThreadInput(selfThread, fgThread, TRUE);
            BringWindowToTop(hwnd_);
            SetForegroundWindow(hwnd_);
            AttachThreadInput(selfThread, fgThread, FALSE);
        }
    }
    SetActiveWindow(hwnd_);
    SetFocus(hwnd_);
    if (imguiInitialized_) {
        // 确保窗口重新唤出后 ImGui 焦点态同步恢复，避免 AppFocusLost 残留清空键盘输入
        ImGui::GetIO().AddFocusEvent(true);
    }
    visible_ = true;
    windowFocused_ = true;
    scheduler_.SetMinimized(false);
    scheduler_.SetVisible(true);
    // 窗口原本已可见时（如历史页与设置页互切）同样补足输入收敛帧，确保 AutoResize 卡片完成定型
    scheduler_.MarkInputEvent();
}

void Dx11Window::Hide() noexcept {
    if (hwnd_ == nullptr || !visible_) {
        return;
    }
    // 禁止在 ImGui 渲染帧尚未提交前同步隐藏与销毁纹理，自动延后到本帧 Present 结束后执行
    if (inRenderFrame_) {
        PostUiAction([this]() { Hide(); });
        return;
    }
    if (d3dDeviceContext_ != nullptr) {
        // 先解除管线对渲染目标与着色器资源的绑定，再通知上层释放 GPU 纹理
        d3dDeviceContext_->ClearState();
    }
    if (callbacks_.onBeforeHide) {
        callbacks_.onBeforeHide();
    }
    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
    windowFocused_ = false;
    imeComposing_ = false;
    scheduler_.SetVisible(false);
    // 窗口退入后台托盘时通知显卡驱动回收临时显存与驱动缓存
    TrimGraphicsMemory();
}

void Dx11Window::ToggleVisibility() {
    if (visible_) {
        Hide();
    } else {
        ShowAndFocus();
    }
}

void Dx11Window::ApplyAppearance(const WindowAppearanceOptions& options) noexcept {
    const bool borderChanged = (appearance_.borderlessWindow != options.borderlessWindow);
    const bool shadowChanged = (appearance_.enableWindowShadow != options.enableWindowShadow);
    const bool opacityChanged = (std::fabs(appearance_.windowOpacity - options.windowOpacity) > 0.001f);
    appearance_ = options;
    appearance_.windowOpacity = std::clamp(appearance_.windowOpacity, 0.65f, 1.0f);

    RefreshSystemThemeAndDwm();

    if (hwnd_ != nullptr) {
        if (borderChanged || shadowChanged) {
            ApplyWindowStyleAndFrame();
            SetWindowSize(logicalWidth_, logicalHeight_);
        }
        if (opacityChanged) {
            ApplyWindowOpacity();
        }
    }
    styleNeedsApply_ = true;
    scheduler_.MarkDirty();
}

void Dx11Window::BeginNativeDrag() noexcept {
    if (hwnd_ == nullptr) {
        return;
    }
    // 延后到当前 ImGui 帧结束之后再进入系统模态拖动，防止帧内重入及吞掉 WM_LBUTTONUP 锁死点击
    PostUiAction([this]() {
        if (hwnd_ == nullptr || !visible_) {
            return;
        }
        ReleaseCapture();
        SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        ResetStuckMouseButtons();
        scheduler_.MarkInputEvent();
    });
}

void Dx11Window::PostUiAction(std::function<void()> action) {
    if (!action) {
        return;
    }
    pendingUiActions_.push_back(std::move(action));
    scheduler_.MarkInputEvent();
}

void Dx11Window::FlushPendingUiActions() {
    while (!pendingUiActions_.empty()) {
        auto action = std::move(pendingUiActions_.front());
        pendingUiActions_.pop_front();
        if (action) {
            action();
        }
    }
    // 原生对话框或窗口样式变更结束后，同步复位物理上已松开的鼠标按键，防止 ImGui 假卡住
    ResetStuckMouseButtons();
}

void Dx11Window::ResetStuckMouseButtons() noexcept {
    if (!imguiInitialized_ || hwnd_ == nullptr) {
        return;
    }
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
        ImGui_ImplWin32_WndProcHandler(hwnd_, WM_LBUTTONUP, 0, 0);
    }
    if ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) == 0) {
        ImGui_ImplWin32_WndProcHandler(hwnd_, WM_RBUTTONUP, 0, 0);
    }
}

bool Dx11Window::IsVisible() const noexcept {
    return visible_;
}

HWND Dx11Window::Handle() const noexcept {
    return hwnd_;
}

ID3D11Device* Dx11Window::Device() const noexcept {
    return d3dDevice_;
}

HWND Dx11Window::PreviousForegroundWindow() const noexcept {
    return previousForegroundWindow_;
}

void Dx11Window::NotifyDataChanged() noexcept {
    if (hwnd_ != nullptr) {
        PostMessageW(hwnd_, kHistoryUpdatedMessage, 0, 0);
    }
}

void Dx11Window::RequestRedraw() noexcept {
    scheduler_.MarkInputEvent();
}

void Dx11Window::ComputeShadowInsetsPx(int& left, int& top, int& right, int& bottom) const noexcept {
    if (compositionActive_ && appearance_.enableWindowShadow) {
        left = std::max(8, static_cast<int>(std::lround(10.0f * dpiScale_)));
        right = left;
        top = std::max(6, static_cast<int>(std::lround(8.0f * dpiScale_)));
        bottom = std::max(10, static_cast<int>(std::lround(14.0f * dpiScale_)));
    } else {
        left = 0;
        top = 0;
        right = 0;
        bottom = 0;
    }
}

void Dx11Window::SetWindowSize(int logicalWidth, int logicalHeight) noexcept {
    logicalWidth_ = std::max(280, logicalWidth);
    logicalHeight_ = std::max(320, logicalHeight);
    if (hwnd_ == nullptr) {
        return;
    }

    dpi_ = QueryWindowDpi(hwnd_);
    dpiScale_ = static_cast<float>(dpi_) / 96.0f;

    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
    SIZE phys = ComputePhysicalWindowSize(logicalWidth_, logicalHeight_, style, exStyle, dpi_);

    int insetL = 0;
    int insetT = 0;
    int insetR = 0;
    int insetB = 0;
    ComputeShadowInsetsPx(insetL, insetT, insetR, insetB);
    phys.cx += insetL + insetR;
    phys.cy += insetT + insetB;

    // 确保可见主体不超过当前所在显示器工作区尺寸
    HMONITOR monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(MONITORINFO);
    if (GetMonitorInfoW(monitor, &mi)) {
        const int maxW = std::max(300, static_cast<int>(mi.rcWork.right - mi.rcWork.left - 16)) + insetL + insetR;
        const int maxH = std::max(340, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top - 16)) + insetT + insetB;
        phys.cx = std::min<LONG>(phys.cx, maxW);
        phys.cy = std::min<LONG>(phys.cy, maxH);
    }

    SetWindowPos(hwnd_, nullptr, 0, 0, phys.cx, phys.cy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    scheduler_.MarkDirty();
}

void Dx11Window::SetTitle(const wchar_t* title) noexcept {
    if (hwnd_ != nullptr && title != nullptr) {
        SetWindowTextW(hwnd_, title);
    }
}

LRESULT CALLBACK Dx11Window::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Dx11Window* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* createStruct = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<Dx11Window*>(createStruct->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<Dx11Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self != nullptr) {
        return self->HandleMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT Dx11Window::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // 优先交由应用级回调处理全局热键、托盘、单实例激活等自定义消息
    if (callbacks_.onCustomMessage && callbacks_.onCustomMessage(msg, wParam, lParam)) {
        scheduler_.MarkDirty();
        return 0;
    }

    // 跟踪输入法组合状态，避免未提交前按 Enter 误触发粘贴
    if (msg == WM_IME_STARTCOMPOSITION) {
        imeComposing_ = true;
        scheduler_.MarkInputEvent();
    } else if (msg == WM_IME_ENDCOMPOSITION) {
        imeComposing_ = false;
        scheduler_.MarkInputEvent();
    }

    // 键鼠/滚轮/输入消息统一驱动事件渲染，合并同轮事件并补画收敛帧
    switch (msg) {
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
        case WM_CHAR:
        case WM_IME_CHAR:
        case WM_IME_COMPOSITION:
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_MOUSELEAVE:
            scheduler_.MarkInputEvent();
            break;
        default:
            break;
    }

    if (imguiInitialized_ && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam) != 0) {
        return 1;
    }

    switch (msg) {
        case WM_NCCALCSIZE:
            // 无边框模式下移除标准非客户区边框，客户区铺满窗口
            if ((compositionActive_ || appearance_.borderlessWindow) && wParam == TRUE) {
                return 0;
            }
            break;

        case WM_NCHITTEST:
            if (compositionActive_ || appearance_.borderlessWindow) {
                RECT rc{};
                GetWindowRect(hwnd, &rc);
                int insetL = 0;
                int insetT = 0;
                int insetR = 0;
                int insetB = 0;
                ComputeShadowInsetsPx(insetL, insetT, insetR, insetB);

                const int bodyL = rc.left + insetL;
                const int bodyT = rc.top + insetT;
                const int bodyR = rc.right - insetR;
                const int bodyB = rc.bottom - insetB;
                const int x = GET_X_LPARAM(lParam);
                const int y = GET_Y_LPARAM(lParam);
                const int border = std::max(kResizeBorderPx, static_cast<int>(std::lround(5.0f * dpiScale_)));
                const int outerSlop = compositionActive_ ? std::max(3, border / 2) : 0;

                const bool left = (x >= bodyL - outerSlop && x < bodyL + border);
                const bool right = (x <= bodyR + outerSlop && x >= bodyR - border);
                const bool top = (y >= bodyT - outerSlop && y < bodyT + border);
                const bool bottom = (y <= bodyB + outerSlop && y >= bodyB - border);

                if (top && left) return HTTOPLEFT;
                if (top && right) return HTTOPRIGHT;
                if (bottom && left) return HTBOTTOMLEFT;
                if (bottom && right) return HTBOTTOMRIGHT;
                if (left && y >= bodyT - outerSlop && y <= bodyB + outerSlop) return HTLEFT;
                if (right && y >= bodyT - outerSlop && y <= bodyB + outerSlop) return HTRIGHT;
                if (top && x >= bodyL - outerSlop && x <= bodyR + outerSlop) return HTTOP;
                if (bottom && x >= bodyL - outerSlop && x <= bodyR + outerSlop) return HTBOTTOM;
                return HTCLIENT;
            }
            break;

        case WM_EXITSIZEMOVE:
        case WM_CAPTURECHANGED:
            ResetStuckMouseButtons();
            scheduler_.MarkInputEvent();
            break;

        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wParam);
            if (newDpi >= 72U && newDpi <= 480U) {
                dpi_ = newDpi;
                dpiScale_ = static_cast<float>(dpi_) / 96.0f;
                fontsNeedRebuild_ = true;
                styleNeedsApply_ = true;
            }
            if (lParam != 0) {
                const auto* suggested = reinterpret_cast<const RECT*>(lParam);
                SetWindowPos(
                    hwnd,
                    nullptr,
                    suggested->left,
                    suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
            }
            scheduler_.MarkDirty();
            return 0;
        }

        case WM_SETTINGCHANGE:
        case WM_THEMECHANGED:
            RefreshSystemThemeAndDwm();
            styleNeedsApply_ = true;
            scheduler_.MarkDirty();
            return 0;

        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) {
                scheduler_.SetMinimized(true);
            } else {
                scheduler_.SetMinimized(false);
                pendingResizeWidth_ = static_cast<UINT>(LOWORD(lParam));
                pendingResizeHeight_ = static_cast<UINT>(HIWORD(lParam));
                scheduler_.MarkDirty();
            }
            return 0;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            scheduler_.MarkDirty();
            return 0;
        }

        case WM_CLOSE:
            // 点击关闭按钮仅隐藏窗口，保持后台常驻监听
            Hide();
            return 0;

        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
            if (GetFocus() != hwnd) {
                SetFocus(hwnd);
            }
            break;

        case WM_ACTIVATE: {
            const bool active = (LOWORD(wParam) != WA_INACTIVE);
            windowFocused_ = active;
            scheduler_.MarkDirty();

            if (!active && visible_) {
                // 弹出确认弹窗、系统文件选择框或输入法组合期间不主动失焦隐藏
                const bool modalOpen = callbacks_.hasActiveModal && callbacks_.hasActiveModal();
                HWND newActive = reinterpret_cast<HWND>(lParam);
                DWORD newPid = 0;
                if (newActive != nullptr) {
                    GetWindowThreadProcessId(newActive, &newPid);
                }
                const bool sameProcess = (newPid != 0 && newPid == GetCurrentProcessId());
                if (!modalOpen && !imeComposing_ && !sameProcess) {
                    Hide();
                }
            }
            // 交回 DefWindowProcW 执行标准 SetFocus 流程，确保键盘与输入法正常绑定当前窗口
            break;
        }

        case kHistoryUpdatedMessage:
            scheduler_.MarkDirty();
            return 0;

        case WM_DESTROY:
            visible_ = false;
            scheduler_.SetVisible(false);
            return 0;

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool Dx11Window::CreateCompositionSwapChain(HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const UINT width = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    const UINT height = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));

    const D3D_FEATURE_LEVEL featureLevels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL achievedLevel{};

    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        featureLevels,
        2,
        D3D11_SDK_VERSION,
        &d3dDevice_,
        &achievedLevel,
        &d3dDeviceContext_);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            featureLevels,
            2,
            D3D11_SDK_VERSION,
            &d3dDevice_,
            &achievedLevel,
            &d3dDeviceContext_);
    }
    if (FAILED(hr) || d3dDevice_ == nullptr || d3dDeviceContext_ == nullptr) {
        CleanupDeviceD3D();
        return false;
    }

    IDXGIDevice* dxgiDevice = nullptr;
    IDXGIAdapter* dxgiAdapter = nullptr;
    IDXGIFactory2* dxgiFactory = nullptr;
    IDXGISwapChain1* swapChain1 = nullptr;

    auto releaseTemps = [&]() {
        if (swapChain1 != nullptr) swapChain1->Release();
        if (dxgiFactory != nullptr) dxgiFactory->Release();
        if (dxgiAdapter != nullptr) dxgiAdapter->Release();
        if (dxgiDevice != nullptr) dxgiDevice->Release();
    };

    if (FAILED(d3dDevice_->QueryInterface(IID_PPV_ARGS(&dxgiDevice))) ||
        FAILED(dxgiDevice->GetAdapter(&dxgiAdapter)) ||
        FAILED(dxgiAdapter->GetParent(IID_PPV_ARGS(&dxgiFactory)))) {
        releaseTemps();
        CleanupDeviceD3D();
        return false;
    }

    auto trySwapChain = [&](DXGI_SWAP_EFFECT effect) -> HRESULT {
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = width;
        sd.Height = height;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.Stereo = FALSE;
        sd.SampleDesc.Count = 1;
        sd.SampleDesc.Quality = 0;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.Scaling = DXGI_SCALING_STRETCH;
        sd.SwapEffect = effect;
        sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        return dxgiFactory->CreateSwapChainForComposition(d3dDevice_, &sd, nullptr, &swapChain1);
    };

    hr = trySwapChain(DXGI_SWAP_EFFECT_FLIP_DISCARD);
    if (FAILED(hr)) {
        hr = trySwapChain(DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL);
    }
    if (FAILED(hr) || swapChain1 == nullptr) {
        releaseTemps();
        CleanupDeviceD3D();
        return false;
    }

    swapChain_ = swapChain1;
    swapChain_->AddRef();

    if (FAILED(DCompositionCreateDevice(dxgiDevice, IID_PPV_ARGS(&dcompDevice_))) ||
        FAILED(dcompDevice_->CreateTargetForHwnd(hwnd, TRUE, &dcompTarget_)) ||
        FAILED(dcompDevice_->CreateVisual(&dcompVisual_)) ||
        FAILED(dcompVisual_->SetContent(swapChain_)) ||
        FAILED(dcompTarget_->SetRoot(dcompVisual_))) {
        releaseTemps();
        CleanupDeviceD3D();
        return false;
    }

    if (SUCCEEDED(dcompDevice_->CreateEffectGroup(&dcompEffectGroup_)) && dcompEffectGroup_ != nullptr) {
        dcompEffectGroup_->SetOpacity(std::clamp(appearance_.windowOpacity, 0.65f, 1.0f));
        dcompVisual_->SetEffect(dcompEffectGroup_);
    }

    if (FAILED(dcompDevice_->Commit())) {
        releaseTemps();
        CleanupDeviceD3D();
        return false;
    }

    releaseTemps();
    compositionActive_ = true;
    CreateRenderTarget();
    return mainRenderTargetView_ != nullptr;
}

bool Dx11Window::CreateDeviceD3D(HWND hwnd) {
    const D3D_FEATURE_LEVEL featureLevels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL achievedLevel{};

    auto tryCreate = [&](D3D_DRIVER_TYPE driverType, DXGI_SWAP_EFFECT swapEffect) -> HRESULT {
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount = 2;
        sd.BufferDesc.Width = 0;
        sd.BufferDesc.Height = 0;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferDesc.RefreshRate.Numerator = 0;
        sd.BufferDesc.RefreshRate.Denominator = 1;
        sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hwnd;
        sd.SampleDesc.Count = 1;
        sd.SampleDesc.Quality = 0;
        sd.Windowed = TRUE;
        sd.SwapEffect = swapEffect;

        return D3D11CreateDeviceAndSwapChain(
            nullptr,
            driverType,
            nullptr,
            0,
            featureLevels,
            2,
            D3D11_SDK_VERSION,
            &sd,
            &swapChain_,
            &d3dDevice_,
            &achievedLevel,
            &d3dDeviceContext_);
    };

    // 优先启用 Win10/11 现代低延迟 Flip 交换链（直连 DWM VSync），老环境自动回退 DISCARD / WARP
    HRESULT hr = tryCreate(D3D_DRIVER_TYPE_HARDWARE, DXGI_SWAP_EFFECT_FLIP_DISCARD);
    if (FAILED(hr)) {
        hr = tryCreate(D3D_DRIVER_TYPE_HARDWARE, DXGI_SWAP_EFFECT_DISCARD);
    }
    if (FAILED(hr)) {
        hr = tryCreate(D3D_DRIVER_TYPE_WARP, DXGI_SWAP_EFFECT_FLIP_DISCARD);
    }
    if (FAILED(hr)) {
        hr = tryCreate(D3D_DRIVER_TYPE_WARP, DXGI_SWAP_EFFECT_DISCARD);
    }

    if (FAILED(hr)) {
        core::Logger::Instance().Log(core::LogLevel::Error, {"ui", "D3D11_CREATE_FAILED", -1, hr});
        return false;
    }

    CreateRenderTarget();
    return mainRenderTargetView_ != nullptr;
}

void Dx11Window::CleanupDeviceD3D() noexcept {
    CleanupRenderTarget();
    if (dcompEffectGroup_ != nullptr) {
        dcompEffectGroup_->Release();
        dcompEffectGroup_ = nullptr;
    }
    if (dcompVisual_ != nullptr) {
        dcompVisual_->Release();
        dcompVisual_ = nullptr;
    }
    if (dcompTarget_ != nullptr) {
        dcompTarget_->Release();
        dcompTarget_ = nullptr;
    }
    if (dcompDevice_ != nullptr) {
        dcompDevice_->Release();
        dcompDevice_ = nullptr;
    }
    compositionActive_ = false;

    if (swapChain_ != nullptr) {
        swapChain_->Release();
        swapChain_ = nullptr;
    }
    if (d3dDeviceContext_ != nullptr) {
        d3dDeviceContext_->Release();
        d3dDeviceContext_ = nullptr;
    }
    if (d3dDevice_ != nullptr) {
        d3dDevice_->Release();
        d3dDevice_ = nullptr;
    }
}

bool Dx11Window::RecoverDeviceD3D() {
    if (hwnd_ == nullptr) {
        return false;
    }

    core::Logger::Instance().Log(core::LogLevel::Warn, {"ui", "D3D11_DEVICE_RECOVERING", -1, 1});

    if (callbacks_.onDeviceLost) {
        callbacks_.onDeviceLost();
    }

    if (imguiInitialized_) {
        ImGui_ImplDX11_Shutdown();
    }
    CleanupDeviceD3D();

    const bool created = noRedirectionBitmap_ ? CreateCompositionSwapChain(hwnd_) : CreateDeviceD3D(hwnd_);
    if (!created) {
        return false;
    }

    if (imguiInitialized_) {
        if (!ImGui_ImplDX11_Init(d3dDevice_, d3dDeviceContext_)) {
            return false;
        }
        fontsNeedRebuild_ = true;
    }

    if (callbacks_.onDeviceRestored) {
        callbacks_.onDeviceRestored(d3dDevice_);
    }

    scheduler_.OnDeviceRestored();
    core::Logger::Instance().Log(core::LogLevel::Info, {"ui", "D3D11_DEVICE_RESTORED", -1, 1});
    return true;
}

void Dx11Window::CreateRenderTarget() {
    if (swapChain_ == nullptr || d3dDevice_ == nullptr) {
        return;
    }
    ID3D11Texture2D* backBuffer = nullptr;
    if (SUCCEEDED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) && backBuffer != nullptr) {
        d3dDevice_->CreateRenderTargetView(backBuffer, nullptr, &mainRenderTargetView_);
        backBuffer->Release();
    }
}

void Dx11Window::CleanupRenderTarget() noexcept {
    if (mainRenderTargetView_ != nullptr) {
        mainRenderTargetView_->Release();
        mainRenderTargetView_ = nullptr;
    }
}

void Dx11Window::LoadFontsForScale(float dpiScale) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    const float fontPx = std::clamp(std::round(16.5f * dpiScale), 13.0f, 44.0f);

    // 1. 优先加载中文清晰无衬线主字体（微软雅黑 / 黑体 / Segoe UI）
    const std::filesystem::path primaryCandidates[] = {
        "C:/Windows/Fonts/msyh.ttc",
        "C:/Windows/Fonts/msyh.ttf",
        "C:/Windows/Fonts/simhei.ttf",
        "C:/Windows/Fonts/segoeui.ttf"
    };

    ImFont* loadedPrimary = nullptr;
    for (const auto& fontPath : primaryCandidates) {
        std::error_code ec;
        if (std::filesystem::exists(fontPath, ec)) {
            ImFontConfig cfg;
            cfg.OversampleH = 2;
            cfg.OversampleV = 1;
            cfg.PixelSnapH = true;
            const std::string pathStr = fontPath.string();
            loadedPrimary =
                io.Fonts->AddFontFromFileTTF(pathStr.c_str(), fontPx, &cfg, io.Fonts->GetGlyphRangesChineseFull());
            if (loadedPrimary != nullptr) {
                break;
            }
        }
    }

    if (loadedPrimary == nullptr) {
        io.Fonts->AddFontDefault();
        return;
    }

    // 2. 按脚本/符号区间合并西文箭头、几何图形与常用 UI 符号回退字体（不改变存储原文）
    static const ImWchar kSymbolRanges[] = {
        0x2010, 0x206F,  // 常规标点与不可见格式占位符号
        0x2190, 0x21FF,  // 箭头
        0x25A0, 0x25FF,  // 几何图形
        0x2600, 0x27BF,  // 杂项与装饰符号
        0
    };
    const std::filesystem::path symbolCandidates[] = {
        "C:/Windows/Fonts/seguisym.ttf",
        "C:/Windows/Fonts/segoeui.ttf"
    };
    for (const auto& symPath : symbolCandidates) {
        std::error_code ec;
        if (std::filesystem::exists(symPath, ec)) {
            ImFontConfig mergeCfg;
            mergeCfg.MergeMode = true;
            mergeCfg.PixelSnapH = true;
            mergeCfg.OversampleH = 2;
            const std::string symStr = symPath.string();
            if (io.Fonts->AddFontFromFileTTF(symStr.c_str(), fontPx, &mergeCfg, kSymbolRanges) != nullptr) {
                break;
            }
        }
    }
}

void Dx11Window::ReleaseFontCpuBuffers() noexcept {
    if (!imguiInitialized_) {
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    if (io.Fonts != nullptr && io.Fonts->TexID != 0 && !io.Fonts->Locked &&
        (io.Fonts->TexPixelsRGBA32 != nullptr || io.Fonts->TexPixelsAlpha8 != nullptr ||
         !io.Fonts->ConfigData.empty())) {
        io.Fonts->ClearInputData();
        io.Fonts->ClearTexData();
    }
}

void Dx11Window::TrimGraphicsMemory() noexcept {
    if (d3dDeviceContext_ != nullptr) {
        // 按 Direct3D 11 规范在 Trim 前先 ClearState 解除管线引用，再 Flush 提交待处理指令
        d3dDeviceContext_->ClearState();
        d3dDeviceContext_->Flush();
    }
    if (d3dDevice_ != nullptr && d3dDevice_->GetDeviceRemovedReason() == S_OK) {
        IDXGIDevice3* dxgiDevice3 = nullptr;
        if (SUCCEEDED(d3dDevice_->QueryInterface(IID_PPV_ARGS(&dxgiDevice3))) && dxgiDevice3 != nullptr) {
            dxgiDevice3->Trim();
            dxgiDevice3->Release();
        }
    }
}

void Dx11Window::RefreshSystemThemeAndDwm() noexcept {
    systemDark_ = DetectSystemDarkTheme();
    highContrast_ = DetectSystemHighContrast();
    palette_ = ResolveThemePalette(appearance_.themeMode, systemDark_, highContrast_);

    if (hwnd_ != nullptr) {
        const BOOL useDark = palette_.isDark ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd_, kDwmUseImmersiveDarkMode, &useDark, sizeof(useDark));
    }
}

void Dx11Window::ApplyWindowStyleAndFrame() noexcept {
    if (hwnd_ == nullptr) {
        return;
    }

    if (noRedirectionBitmap_ || compositionActive_) {
        // DirectComposition 逐像素透明窗口保持纯粹 WS_POPUP，避免 Win10 DWM 渲染生硬杂边
        const DWORD targetStyle = WS_POPUP | WS_MINIMIZEBOX;
        const DWORD currentStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
        const DWORD visibleBit = currentStyle & WS_VISIBLE;
        if ((currentStyle & ~WS_VISIBLE) != targetStyle) {
            SetWindowLongPtrW(hwnd_, GWL_STYLE, static_cast<LONG_PTR>(targetStyle | visibleBit));
        }
        const BOOL useDark = palette_.isDark ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd_, kDwmUseImmersiveDarkMode, &useDark, sizeof(useDark));
        SetWindowPos(
            hwnd_,
            nullptr,
            0,
            0,
            0,
            0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        return;
    }

    const DWORD targetStyle = appearance_.borderlessWindow
                                  ? (WS_POPUP | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX)
                                  : (WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX);
    const DWORD currentStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    const DWORD visibleBit = currentStyle & WS_VISIBLE;
    if ((currentStyle & ~WS_VISIBLE) != targetStyle) {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, static_cast<LONG_PTR>(targetStyle | visibleBit));
    }

    const DWORD cornerPref = appearance_.enableWindowShadow ? kDwmCornerRound : kDwmCornerDoNotRound;
    DwmSetWindowAttribute(hwnd_, kDwmWindowCornerPreference, &cornerPref, sizeof(cornerPref));

    const MARGINS margins = (appearance_.borderlessWindow && appearance_.enableWindowShadow)
                                ? MARGINS{1, 1, 1, 1}
                                : MARGINS{0, 0, 0, 0};
    DwmExtendFrameIntoClientArea(hwnd_, &margins);

    const BOOL useDark = palette_.isDark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, kDwmUseImmersiveDarkMode, &useDark, sizeof(useDark));

    SetWindowPos(
        hwnd_,
        nullptr,
        0,
        0,
        0,
        0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void Dx11Window::ApplyWindowOpacity() noexcept {
    if (hwnd_ == nullptr) {
        return;
    }

    if (compositionActive_) {
        if (dcompEffectGroup_ != nullptr && dcompDevice_ != nullptr) {
            dcompEffectGroup_->SetOpacity(std::clamp(appearance_.windowOpacity, 0.65f, 1.0f));
            dcompDevice_->Commit();
        }
        return;
    }

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    if (appearance_.windowOpacity >= 0.995f) {
        if ((exStyle & WS_EX_LAYERED) != 0) {
            SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, exStyle & ~WS_EX_LAYERED);
        }
        return;
    }

    if ((exStyle & WS_EX_LAYERED) == 0) {
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, exStyle | WS_EX_LAYERED);
    }
    const BYTE alpha = static_cast<BYTE>(std::clamp(std::lround(appearance_.windowOpacity * 255.0f), 140L, 255L));
    SetLayeredWindowAttributes(hwnd_, 0, alpha, LWA_ALPHA);
}

void Dx11Window::RenderFrame(std::uint64_t nowUs) {
    if (!imguiInitialized_ || swapChain_ == nullptr || mainRenderTargetView_ == nullptr) {
        return;
    }

    struct ScopedRenderFrameFlag {
        bool& flag;
        explicit ScopedRenderFrameFlag(bool& target) noexcept : flag(target) { flag = true; }
        ~ScopedRenderFrameFlag() { flag = false; }
    };
    ScopedRenderFrameFlag frameGuard(inRenderFrame_);

    const std::uint64_t nowMs = nowUs / 1000ULL;
    float dtSec = 1.0f / 60.0f;
    if (lastFrameUs_ != 0ULL && nowUs > lastFrameUs_) {
        const float rawDt = static_cast<float>(nowUs - lastFrameUs_) / 1000000.0f;
        dtSec = std::clamp(rawDt, 0.001f, 0.050f);
    }
    lastFrameUs_ = nowUs;

    // 帧开始前消耗既有脏标记，确保渲染回调期间新触发的脏标记不会被帧末覆盖清零
    scheduler_.BeginFrame();

    if (fontsNeedRebuild_) {
        LoadFontsForScale(dpiScale_);
        ImGui_ImplDX11_InvalidateDeviceObjects();
        fontsNeedRebuild_ = false;
        styleNeedsApply_ = true;
    }
    if (styleNeedsApply_) {
        ApplyThemeToImGuiStyle(palette_, dpiScale_);
        styleNeedsApply_ = false;
    }

    ImGui_ImplDX11_NewFrame();
    ReleaseFontCpuBuffers();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    int insetL = 0;
    int insetT = 0;
    int insetR = 0;
    int insetB = 0;
    ComputeShadowInsetsPx(insetL, insetT, insetR, insetB);

    FrameRenderContext ctx;
    ctx.imeComposing = imeComposing_;
    ctx.windowFocused = windowFocused_;
    ctx.borderless = compositionActive_ ? true : appearance_.borderlessWindow;
    ctx.compositionTransparent = compositionActive_;
    ctx.windowShadowEnabled = appearance_.enableWindowShadow;
    ctx.frameInsetLeft = static_cast<float>(insetL);
    ctx.frameInsetTop = static_cast<float>(insetT);
    ctx.frameInsetRight = static_cast<float>(insetR);
    ctx.frameInsetBottom = static_cast<float>(insetB);
    ctx.windowCornerRadius =
        (compositionActive_ && appearance_.enableWindowShadow) ? (kSubtleWindowCornerLogicalPx * dpiScale_) : 0.0f;
    ctx.dpiScale = dpiScale_;
    ctx.palette = &palette_;
    ctx.nowUs = nowUs;
    ctx.nowMs = nowMs;
    ctx.dtSec = dtSec;
    ctx.hasActiveAnimation = false;
    ctx.requestedNextDeadlineMs = 0;

    if (callbacks_.onRender) {
        callbacks_.onRender(ctx);
    }

    // 连续动画或鼠标拖动期间开启 VSync 满帧驱动；播完自动关闭回归低功耗阻塞等待
    const ImGuiIO& io = ImGui::GetIO();
    const bool anyMouseDown = io.MouseDown[0] || io.MouseDown[1] || io.MouseDown[2];
    const bool continuousDrag = (windowFocused_ && anyMouseDown && ImGui::IsAnyItemActive());
    scheduler_.SetContinuousAnimation(ctx.hasActiveAnimation || continuousDrag);

    std::uint64_t nextDeadline = ctx.requestedNextDeadlineMs;
    if (!continuousDrag && !ctx.hasActiveAnimation && windowFocused_ && io.WantTextInput && ImGui::IsAnyItemActive()) {
        const std::uint64_t blinkDeadline = nowMs + 530ULL;
        if (nextDeadline == 0ULL || blinkDeadline < nextDeadline) {
            nextDeadline = blinkDeadline;
        }
    }
    scheduler_.SetNextAnimationDeadlineMs(nextDeadline);

    // 若 ImGui 输入事件队列因分帧滴流仍有剩余按键或字符，主动标记下一帧继续排空
    if (ImGuiContext* imguiCtx = ImGui::GetCurrentContext();
        imguiCtx != nullptr && !imguiCtx->InputEventsQueue.empty()) {
        scheduler_.MarkDirty();
    }

    ImGui::Render();
    const float clearColor[4] = {
        compositionActive_ ? 0.0f : palette_.mainWindowBg.x,
        compositionActive_ ? 0.0f : palette_.mainWindowBg.y,
        compositionActive_ ? 0.0f : palette_.mainWindowBg.z,
        compositionActive_ ? 0.0f : 1.00f
    };
    d3dDeviceContext_->OMSetRenderTargets(1, &mainRenderTargetView_, nullptr);
    d3dDeviceContext_->ClearRenderTargetView(mainRenderTargetView_, clearColor);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    const HRESULT presentHr = swapChain_->Present(1, 0);
    if (presentHr == DXGI_STATUS_OCCLUDED) {
        scheduler_.SetOccluded(true);
    } else if (presentHr == DXGI_ERROR_DEVICE_REMOVED || presentHr == DXGI_ERROR_DEVICE_RESET) {
        scheduler_.OnDeviceLost();
    } else {
        scheduler_.OnFramePresented(nowMs);
    }

    // DrawData 已提交且 Present 完成，此时释放本帧内退役的 GPU 纹理不会产生悬空指针
    if (callbacks_.onFrameFinished) {
        callbacks_.onFrameFinished();
    }
}

void Dx11Window::PositionWindowForShow() noexcept {
    POINT cursor{};
    GetCursorPos(&cursor);

    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(MONITORINFO);
    if (!GetMonitorInfoW(monitor, &mi)) {
        return;
    }

    // 先依据目标显示器的工作区与当前 DPI 计算窗口物理尺寸（防止超宽/超高）
    dpi_ = QueryWindowDpi(hwnd_);
    dpiScale_ = static_cast<float>(dpi_) / 96.0f;

    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
    SIZE bodyPhys = ComputePhysicalWindowSize(logicalWidth_, logicalHeight_, style, exStyle, dpi_);

    const int maxBodyW = std::max(300, static_cast<int>(mi.rcWork.right - mi.rcWork.left - 16));
    const int maxBodyH = std::max(340, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top - 16));
    bodyPhys.cx = std::min<LONG>(bodyPhys.cx, maxBodyW);
    bodyPhys.cy = std::min<LONG>(bodyPhys.cy, maxBodyH);

    int insetL = 0;
    int insetT = 0;
    int insetR = 0;
    int insetB = 0;
    ComputeShadowInsetsPx(insetL, insetT, insetR, insetB);

    const int offsetPx = std::max(8, static_cast<int>(std::lround(12.0f * dpiScale_)));
    const PopupWindowPoint pos = ComputePopupWindowPosition(
        appearance_.positionMode,
        cursor.x,
        cursor.y,
        mi.rcWork.left,
        mi.rcWork.top,
        mi.rcWork.right,
        mi.rcWork.bottom,
        bodyPhys.cx,
        bodyPhys.cy,
        offsetPx);

    SetWindowPos(
        hwnd_,
        HWND_TOPMOST,
        pos.x - insetL,
        pos.y - insetT,
        bodyPhys.cx + insetL + insetR,
        bodyPhys.cy + insetT + insetB,
        SWP_NOACTIVATE);
}

}  // namespace quickclip::ui
