/**
 * @file dx11_window.cpp
 * @brief Win32 + DirectX 11 + Dear ImGui 宿主窗口与渲染循环实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "ui/dx11_window.h"

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <filesystem>

#include "app/single_instance.h"
#include "core/logger.h"

// Dear ImGui Win32 后端消息处理函数前向声明
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace quickclip::ui {

namespace {

/** 主窗口初始客户区宽度（逻辑像素） */
constexpr int kDefaultWindowWidth = 360;
/** 主窗口初始客户区高度（逻辑像素） */
constexpr int kDefaultWindowHeight = 520;

/**
 * @brief 初始化 Dear ImGui 全局基础视觉样式（圆角、间距、滚动条与浅色主题基底）
 */
void ApplyPrototypeBaseStyle() {
    ImGui::StyleColorsLight();
    ImGuiStyle& style = ImGui::GetStyle();

    style.WindowPadding = ImVec2(10.0f, 10.0f);
    style.FramePadding = ImVec2(10.0f, 6.0f);
    style.CellPadding = ImVec2(6.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 8.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    style.ScrollbarSize = 7.0f;
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;

    style.WindowRounding = 0.0f;
    style.ChildRounding = 8.0f;
    style.FrameRounding = 6.0f;
    style.PopupRounding = 10.0f;
    style.ScrollbarRounding = 4.0f;
    style.GrabRounding = 4.0f;

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_Text] = ImVec4(0.098f, 0.204f, 0.275f, 1.00f);          // #193446
    colors[ImGuiCol_TextDisabled] = ImVec4(0.325f, 0.420f, 0.475f, 1.00f);  // #536B79
    colors[ImGuiCol_WindowBg] = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);      // #FFFFFF
    colors[ImGuiCol_ChildBg] = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);       // #FFFFFF
    colors[ImGuiCol_PopupBg] = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);       // #FFFFFF
    colors[ImGuiCol_Border] = ImVec4(0.863f, 0.894f, 0.906f, 1.00f);        // #DCE4E7
    colors[ImGuiCol_FrameBg] = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);       // #FFFFFF
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.957f, 0.973f, 0.988f, 1.00f);
    colors[ImGuiCol_FrameBgActive] = ImVec4(0.925f, 0.957f, 0.996f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.933f, 0.961f, 0.996f, 1.00f);
    colors[ImGuiCol_ButtonActive] = ImVec4(0.867f, 0.922f, 0.996f, 1.00f);
    colors[ImGuiCol_Header] = ImVec4(0.918f, 0.953f, 1.000f, 1.00f);
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.949f, 0.973f, 1.000f, 1.00f);
    colors[ImGuiCol_HeaderActive] = ImVec4(0.875f, 0.929f, 1.000f, 1.00f);
    colors[ImGuiCol_CheckMark] = ImVec4(0.078f, 0.396f, 0.357f, 1.00f);     // #14655B
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.871f, 0.878f, 0.886f, 1.00f); // #DEE0E2
    colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.70f, 0.74f, 0.78f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.55f, 0.60f, 0.65f, 1.00f);
    colors[ImGuiCol_Separator] = ImVec4(0.812f, 0.855f, 0.878f, 1.00f);     // #CFDAE0
    colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.063f, 0.161f, 0.216f, 0.40f);  // #10293766
}

}  // namespace

Dx11Window::~Dx11Window() {
    Destroy();
}

bool Dx11Window::Create(HINSTANCE instance, WindowCallbacks callbacks) {
    instance_ = instance;
    callbacks_ = std::move(callbacks);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = &Dx11Window::WindowProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = app::SingleInstanceGuard::kMainWindowClassName;

    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    const DWORD style = WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX;
    const DWORD exStyle = WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    RECT rc{0, 0, kDefaultWindowWidth, kDefaultWindowHeight};
    AdjustWindowRectEx(&rc, style, FALSE, exStyle);

    hwnd_ = CreateWindowExW(
        exStyle,
        app::SingleInstanceGuard::kMainWindowClassName,
        L"QuickClip 剪贴板历史",
        style,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        rc.right - rc.left,
        rc.bottom - rc.top,
        nullptr,
        nullptr,
        instance_,
        this);

    if (hwnd_ == nullptr) {
        return false;
    }

    if (!CreateDeviceD3D(hwnd_)) {
        Destroy();
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    // 禁用自动生成 imgui.ini，避免在程序目录写入配置
    io.IniFilename = nullptr;

    ApplyPrototypeBaseStyle();
    LoadFonts();

    if (!ImGui_ImplWin32_Init(hwnd_) || !ImGui_ImplDX11_Init(d3dDevice_, d3dDeviceContext_)) {
        Destroy();
        return false;
    }
    imguiInitialized_ = true;

    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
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
}

int Dx11Window::RunMessageLoop() {
    MSG msg{};
    bool running = true;

    while (running) {
        // 窗口隐藏时阻塞在 GetMessageW 上，避免后台空转与无意义 Present
        if (!visible_) {
            const BOOL ret = GetMessageW(&msg, nullptr, 0, 0);
            if (ret <= 0) {
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }

        // 窗口可见时先排空当前队列消息，再执行单帧绘制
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

        if (!visible_) {
            continue;
        }

        if (pendingResizeWidth_ != 0 && pendingResizeHeight_ != 0) {
            CleanupRenderTarget();
            swapChain_->ResizeBuffers(0, pendingResizeWidth_, pendingResizeHeight_, DXGI_FORMAT_UNKNOWN, 0);
            pendingResizeWidth_ = 0;
            pendingResizeHeight_ = 0;
            CreateRenderTarget();
            dirty_ = true;
        }

        RenderFrame();
        // 限制空闲时等待窗口消息（最多 33ms 响应光标闪烁），兼顾流畅与低功耗
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 33, QS_ALLINPUT);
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

    PositionNearCursor();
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
    visible_ = true;
    dirty_ = true;
}

void Dx11Window::Hide() noexcept {
    if (hwnd_ == nullptr) {
        return;
    }
    if (callbacks_.onBeforeHide) {
        callbacks_.onBeforeHide();
    }
    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
    imeComposing_ = false;
}

void Dx11Window::ToggleVisibility() {
    if (visible_) {
        Hide();
    } else {
        ShowAndFocus();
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

void Dx11Window::SetWindowSize(int width, int height) noexcept {
    if (hwnd_ == nullptr) {
        return;
    }
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
    RECT rc{0, 0, width, height};
    AdjustWindowRectEx(&rc, style, FALSE, exStyle);
    SetWindowPos(
        hwnd_,
        nullptr,
        0,
        0,
        rc.right - rc.left,
        rc.bottom - rc.top,
        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    dirty_ = true;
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
        dirty_ = true;
        return 0;
    }

    // 跟踪输入法组合状态，避免未提交前按 Enter 误触发粘贴
    if (msg == WM_IME_STARTCOMPOSITION) {
        imeComposing_ = true;
    } else if (msg == WM_IME_ENDCOMPOSITION) {
        imeComposing_ = false;
    }

    if (imguiInitialized_ && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam) != 0) {
        dirty_ = true;
        return 1;
    }

    switch (msg) {
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED) {
                pendingResizeWidth_ = static_cast<UINT>(LOWORD(lParam));
                pendingResizeHeight_ = static_cast<UINT>(HIWORD(lParam));
                dirty_ = true;
            }
            return 0;

        case WM_CLOSE:
            // 点击关闭按钮仅隐藏窗口，保持后台常驻监听
            Hide();
            return 0;

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && visible_) {
                // 弹出确认弹窗或输入法组合期间不主动失焦隐藏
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
            return 0;

        case kHistoryUpdatedMessage:
            dirty_ = true;
            return 0;

        case WM_DESTROY:
            visible_ = false;
            return 0;

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool Dx11Window::CreateDeviceD3D(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL featureLevels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL achievedLevel{};

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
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

    if (hr == DXGI_ERROR_UNSUPPORTED) {
        // 无硬件加速环境（如虚拟机/远程桌面）自动回退 WARP 软件渲染
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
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

void Dx11Window::LoadFonts() {
    ImGuiIO& io = ImGui::GetIO();

    // 优先加载 Windows 系统自带中文字体，确保繁简中文与界面标签清晰显示
    const std::filesystem::path candidates[] = {
        "C:/Windows/Fonts/msyh.ttc",
        "C:/Windows/Fonts/msyh.ttf",
        "C:/Windows/Fonts/simhei.ttf",
        "C:/Windows/Fonts/segoeui.ttf"
    };

    for (const auto& fontPath : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(fontPath, ec)) {
            const std::string pathStr = fontPath.string();
            if (io.Fonts->AddFontFromFileTTF(pathStr.c_str(), 18.0f, nullptr, io.Fonts->GetGlyphRangesChineseFull()) != nullptr) {
                return;
            }
        }
    }

    io.Fonts->AddFontDefault();
}

void Dx11Window::RenderFrame() {
    if (!imguiInitialized_ || swapChain_ == nullptr || mainRenderTargetView_ == nullptr) {
        return;
    }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    if (callbacks_.onRender) {
        callbacks_.onRender(imeComposing_);
    }

    ImGui::Render();
    const float clearColor[4] = {0.96f, 0.97f, 0.98f, 1.00f};
    d3dDeviceContext_->OMSetRenderTargets(1, &mainRenderTargetView_, nullptr);
    d3dDeviceContext_->ClearRenderTargetView(mainRenderTargetView_, clearColor);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    swapChain_->Present(1, 0);
    dirty_ = false;
}

void Dx11Window::PositionNearCursor() noexcept {
    POINT cursor{};
    GetCursorPos(&cursor);

    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(MONITORINFO);
    if (!GetMonitorInfoW(monitor, &mi)) {
        return;
    }

    RECT rect{};
    GetWindowRect(hwnd_, &rect);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;

    // 贴近光标弹出并在目标显示器工作区内夹紧防溢出，避开任务栏
    int x = cursor.x + 12;
    int y = cursor.y + 12;

    if (x + width > mi.rcWork.right) {
        x = cursor.x - width - 12;
    }
    if (y + height > mi.rcWork.bottom) {
        y = cursor.y - height - 12;
    }

    x = std::clamp(x, static_cast<int>(mi.rcWork.left), static_cast<int>(mi.rcWork.right - width));
    y = std::clamp(y, static_cast<int>(mi.rcWork.top), static_cast<int>(mi.rcWork.bottom - height));

    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
}

}  // namespace quickclip::ui
