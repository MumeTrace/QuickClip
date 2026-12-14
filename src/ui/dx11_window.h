/**
 * @file dx11_window.h
 * @brief Win32 + DirectX 11 + Dear ImGui 宿主窗口与事件驱动按需渲染循环封装
 * @details 负责：
 *          1. 创建并管理应用主窗口，支持无边框/圆角/阴影/透明度与主题深浅色动态切换；
 *          2. 响应 WM_DPICHANGED 与跨显示器拖动，按建议矩形重布局并重建清晰字体图集；
 *          3. 响应系统主题与高对比度变更（WM_SETTINGCHANGE）；
 *          4. 基于 RenderScheduler 执行事件驱动按需渲染：隐藏/最小化完全阻塞，静止无定时需求时不连续 Present，
 *             遮挡时低频探测恢复，D3D11 设备丢失时安全释放并重建纹理后请求首帧。
 * @author MumeTrace
 * @date 2026-12-09
 */

#pragma once

#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_3.h>
#include <windows.h>

#include <cstdint>
#include <deque>
#include <functional>

#include "core/models.h"
#include "ui/theme.h"

namespace quickclip::ui {

/**
 * @brief 宿主窗口外观与定位可配置项
 */
struct WindowAppearanceOptions {
    /** 主题模式（跟随系统 / 浅色 / 深色） */
    core::ThemeMode themeMode = core::ThemeMode::System;
    /** 窗口弹出定位策略（跟随光标 / 屏幕居中） */
    core::WindowPositionMode positionMode = core::WindowPositionMode::NearCursor;
    /** 窗口不透明度（0.65 ~ 1.0，1.0 表示关闭透明） */
    float windowOpacity = 1.0f;
    /** 是否启用窗口圆角与阴影 */
    bool enableWindowShadow = true;
    /** 是否启用无边框样式（保留顶栏拖拽与可点击关闭入口） */
    bool borderlessWindow = true;
};

/**
 * @brief 单帧渲染传递给上层视图的只读上下文
 */
struct FrameRenderContext {
    /** 输入法是否正处于组合未提交态 */
    bool imeComposing = false;
    /** 窗口当前是否处于前台激活焦点态 */
    bool windowFocused = true;
    /** 当前是否启用了无边框模式（决定是否显示自绘顶栏拖拽与关闭按钮） */
    bool borderless = true;
    /** 当前是否启用了 DirectComposition 逐像素透明外框合成 */
    bool compositionTransparent = false;
    /** 当前是否启用了窗口柔和投影与微圆角 */
    bool windowShadowEnabled = true;
    /** 透明外框为外投影预留的四向内缩像素（非透明或关闭阴影时为 0） */
    float frameInsetLeft = 0.0f;
    float frameInsetTop = 0.0f;
    float frameInsetRight = 0.0f;
    float frameInsetBottom = 0.0f;
    /** 窗口主体外缘微圆角半径（物理像素，默认 6px * dpiScale，关闭阴影时为 0） */
    float windowCornerRadius = 0.0f;
    /** 当前窗口 DPI 缩放倍率（1.0 = 96 DPI） */
    float dpiScale = 1.0f;
    /** 当前解析后的语义调色板 */
    const UiThemePalette* palette = nullptr;
    /** 当前高精度单调时钟微秒值（QueryPerformanceCounter / steady_clock） */
    std::uint64_t nowUs = 0;
    /** 当前单调时钟毫秒值 */
    std::uint64_t nowMs = 0;
    /** 与上一渲染帧之间的真实时间间隔（秒，限幅至 [0.001, 0.050]，供帧率无关阻尼动画使用） */
    float dtSec = 1.0f / 60.0f;
    /** 视图可置为 true 表示仍有连续平滑动画在播放，宿主将直通硬件 VSync 满帧驱动，播完自动归零 */
    bool hasActiveAnimation = false;
    /** 视图可写入下一次低频定时到期时刻（毫秒，如 Toast 自动消隐，0 表示无定时需求） */
    std::uint64_t requestedNextDeadlineMs = 0;
};

/**
 * @brief 宿主窗口事件回调集合
 */
struct WindowCallbacks {
    /** 渲染单帧 ImGui 内容 */
    std::function<void(FrameRenderContext& ctx)> onRender;
    /** 单帧 DrawData 提交与 Present 结束后回调（用于安全释放本帧退役的 GPU 纹理） */
    std::function<void()> onFrameFinished;
    /** 处理 Win32 原生消息（供托盘、热键、单实例激活等模块拦截） */
    std::function<bool(UINT msg, WPARAM wParam, LPARAM lParam)> onCustomMessage;
    /** 窗口即将显示时回调（用于刷新历史列表与重置搜索焦点） */
    std::function<void()> onBeforeShow;
    /** 窗口即将隐藏时回调（用于停止后台缩略图排队任务） */
    std::function<void()> onBeforeHide;
    /** 查询当前是否存在模态确认框或原生文件选择框（用于阻止失焦误隐藏） */
    std::function<bool()> hasActiveModal;
    /** D3D11 设备丢失即将重建前回调（通知上层释放所有 GPU 纹理，不改变配置） */
    std::function<void()> onDeviceLost;
    /** D3D11 设备重建完成后回调（通知上层按需重新上传纹理） */
    std::function<void(ID3D11Device* newDevice)> onDeviceRestored;
};

/**
 * @brief Win32 + DirectX 11 + Dear ImGui 宿主窗口管理器
 */
class Dx11Window {
public:
    /** 跨线程通知主窗口数据或后台纹理已变更的自定义消息 */
    static constexpr UINT kHistoryUpdatedMessage = WM_APP + 102;

    /**
     * @brief 构造未初始化的窗口管理器
     */
    Dx11Window() = default;

    /**
     * @brief 析构并释放 D3D11、ImGui 与 Win32 窗口资源
     */
    ~Dx11Window();

    Dx11Window(const Dx11Window&) = delete;
    Dx11Window& operator=(const Dx11Window&) = delete;

    /**
     * @brief 创建 Win32 主窗口并初始化 DirectX 11 与 Dear ImGui 上下文
     *
     * @param instance 应用实例句柄
     * @param callbacks 窗口事件回调集合
     * @param initialAppearance 初始外观与定位配置
     * @return true 创建并初始化成功
     */
    bool Create(HINSTANCE instance,
                WindowCallbacks callbacks,
                const WindowAppearanceOptions& initialAppearance = {});

    /**
     * @brief 显式释放 ImGui、D3D11 设备资源并销毁主窗口
     */
    void Destroy() noexcept;

    /**
     * @brief 运行事件驱动的主消息与按需渲染循环，直至收到 WM_QUIT
     *
     * @return int 程序退出码
     */
    int RunMessageLoop();

    /**
     * @brief 请求退出消息循环
     */
    void RequestQuit() noexcept;

    /**
     * @brief 唤出主窗口并记住唤出前的前台目标窗口（用于后续自动粘贴）
     */
    void ShowAndFocus();

    /**
     * @brief 隐藏主窗口（不修改系统剪贴板）
     */
    void Hide() noexcept;

    /**
     * @brief 切换主窗口显示/隐藏状态
     */
    void ToggleVisibility();

    /**
     * @brief 实时应用外观配置（主题、弹出策略、不透明度、圆角阴影与无边框模式）
     */
    void ApplyAppearance(const WindowAppearanceOptions& options) noexcept;

    /**
     * @brief 触发原生标题栏拖动，支持无边框模式下的跨屏自由移动与系统 DPI 自动切换
     */
    void BeginNativeDrag() noexcept;

    /**
     * @brief 获取主窗口是否当前可见
     */
    bool IsVisible() const noexcept;

    /**
     * @brief 查询当前是否正处于 RenderFrame 帧渲染与提交期间（用于防止帧内提前释放 GPU 资源）
     */
    bool IsInRenderFrame() const noexcept { return inRenderFrame_; }

    /**
     * @brief 获取主窗口原生 Win32 句柄
     */
    HWND Handle() const noexcept;

    /**
     * @brief 获取当前 DirectX 11 设备指针（仅限渲染线程调用）
     */
    ID3D11Device* Device() const noexcept;

    /**
     * @brief 获取本次唤出前记录的前台目标窗口句柄
     */
    HWND PreviousForegroundWindow() const noexcept;

    /**
     * @brief 获取当前解析后的语义调色板
     */
    const UiThemePalette& CurrentPalette() const noexcept { return palette_; }

    /**
     * @brief 获取当前窗口 DPI 缩放倍率（1.0 = 96 DPI）
     */
    float DpiScale() const noexcept { return dpiScale_; }

    /**
     * @brief 跨线程安全通知主窗口历史数据或后台纹理已更新并请求重绘
     */
    void NotifyDataChanged() noexcept;

    /**
     * @brief 标记当前窗口需要重绘一帧（仅限主线程调用）
     */
    void RequestRedraw() noexcept;

    /**
     * @brief 将视图切换、样式重建或原生文件对话框延后到当前帧结束后安全执行，避免在 ImGui 帧内重入窗口过程
     */
    void PostUiAction(std::function<void()> action);

    /**
     * @brief 按逻辑像素尺寸调整主窗口大小（自动乘以当前 DPI 缩放并在工作区内夹紧）
     *
     * @param logicalWidth 目标逻辑宽度（96 DPI 下像素）
     * @param logicalHeight 目标逻辑高度（96 DPI 下像素）
     */
    void SetWindowSize(int logicalWidth, int logicalHeight) noexcept;

    /**
     * @brief 更新窗口标题栏文本
     *
     * @param title 宽字符标题
     */
    void SetTitle(const wchar_t* title) noexcept;

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool CreateDeviceD3D(HWND hwnd);
    bool CreateCompositionSwapChain(HWND hwnd);
    void CleanupDeviceD3D() noexcept;
    bool RecoverDeviceD3D();
    void CreateRenderTarget();
    void CleanupRenderTarget() noexcept;
    void ComputeShadowInsetsPx(int& left, int& top, int& right, int& bottom) const noexcept;

    void LoadFontsForScale(float dpiScale);
    void ReleaseFontCpuBuffers() noexcept;
    void TrimGraphicsMemory() noexcept;
    void RefreshSystemThemeAndDwm() noexcept;
    void ApplyWindowStyleAndFrame() noexcept;
    void ApplyWindowOpacity() noexcept;
    void RenderFrame(std::uint64_t nowUs);
    void FlushPendingUiActions();
    void ResetStuckMouseButtons() noexcept;
    void PositionWindowForShow() noexcept;
    static std::uint64_t NowMonotonicUs() noexcept;
    static std::uint64_t NowMonotonicMs() noexcept;

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND previousForegroundWindow_ = nullptr;
    WindowCallbacks callbacks_;
    WindowAppearanceOptions appearance_{};
    UiThemePalette palette_{};

    ID3D11Device* d3dDevice_ = nullptr;
    ID3D11DeviceContext* d3dDeviceContext_ = nullptr;
    IDXGISwapChain* swapChain_ = nullptr;
    ID3D11RenderTargetView* mainRenderTargetView_ = nullptr;
    IDCompositionDevice* dcompDevice_ = nullptr;
    IDCompositionTarget* dcompTarget_ = nullptr;
    IDCompositionVisual* dcompVisual_ = nullptr;
    IDCompositionEffectGroup* dcompEffectGroup_ = nullptr;
    bool compositionActive_ = false;
    bool noRedirectionBitmap_ = false;

    bool imguiInitialized_ = false;
    bool visible_ = false;
    bool inRenderFrame_ = false;
    bool windowFocused_ = false;
    bool imeComposing_ = false;
    bool systemDark_ = false;
    bool highContrast_ = false;
    bool fontsNeedRebuild_ = false;
    bool styleNeedsApply_ = true;

    UINT dpi_ = 96U;
    float dpiScale_ = 1.0f;
    int logicalWidth_ = 360;
    int logicalHeight_ = 520;
    UINT pendingResizeWidth_ = 0;
    UINT pendingResizeHeight_ = 0;
    std::uint64_t lastFrameUs_ = 0;

    RenderScheduler scheduler_;
    /** 延后到单帧渲染完成后的安全主线程动作队列 */
    std::deque<std::function<void()>> pendingUiActions_;
};

}  // namespace quickclip::ui
