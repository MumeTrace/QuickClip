/**
 * @file dx11_window.h
 * @brief Win32 + DirectX 11 + Dear ImGui 宿主窗口与渲染循环封装
 * @details 负责创建应用主窗口、初始化 D3D11 设备与交换链、加载中文字体、
 *          分发全局热键/托盘/单实例激活/IME 组合态消息，并在窗口隐藏时阻塞休眠避免无效 Present。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <d3d11.h>
#include <windows.h>

#include <functional>

namespace quickclip::ui {

/**
 * @brief 宿主窗口事件回调集合
 */
struct WindowCallbacks {
    /** 渲染单帧 ImGui 内容（参数为当前是否正处于输入法组合态） */
    std::function<void(bool imeComposing)> onRender;
    /** 处理 Win32 原生消息（供托盘、热键、单实例激活等模块拦截） */
    std::function<bool(UINT msg, WPARAM wParam, LPARAM lParam)> onCustomMessage;
    /** 窗口即将显示时回调（用于刷新历史列表与重置搜索焦点） */
    std::function<void()> onBeforeShow;
    /** 窗口即将隐藏时回调（用于停止后台缩略图排队任务） */
    std::function<void()> onBeforeHide;
    /** 查询当前是否存在模态确认框（用于阻止失焦误隐藏） */
    std::function<bool()> hasActiveModal;
};

/**
 * @brief Win32 + DirectX 11 + Dear ImGui 宿主窗口管理器
 */
class Dx11Window {
public:
    /** 跨线程通知主窗口数据已变更的自定义消息 */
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
     * @return true 创建并初始化成功
     */
    bool Create(HINSTANCE instance, WindowCallbacks callbacks);

    /**
     * @brief 显式释放 ImGui、D3D11 设备资源并销毁主窗口（用于保证有序退出）
     */
    void Destroy() noexcept;

    /**
     * @brief 运行主消息与按需渲染循环，直至收到 WM_QUIT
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
     * @brief 获取主窗口是否当前可见
     *
     * @return true 窗口可见
     */
    bool IsVisible() const noexcept;

    /**
     * @brief 获取主窗口原生 Win32 句柄
     *
     * @return HWND 主窗口句柄
     */
    HWND Handle() const noexcept;

    /**
     * @brief 获取当前 DirectX 11 设备指针（仅限渲染线程调用）
     *
     * @return ID3D11Device* D3D11 设备指针
     */
    ID3D11Device* Device() const noexcept;

    /**
     * @brief 获取本次唤出前记录的前台目标窗口句柄
     *
     * @return HWND 前台目标窗口句柄（可能为空）
     */
    HWND PreviousForegroundWindow() const noexcept;

    /**
     * @brief 跨线程安全通知主窗口历史数据已更新并需要重绘
     */
    void NotifyDataChanged() noexcept;

    /**
     * @brief 动态调整主窗口尺寸并确保不超出当前显示器工作区（切换历史/设置视图时调用）
     *
     * @param width 目标窗口总宽度（像素）
     * @param height 目标窗口总高度（像素）
     */
    void SetWindowSize(int width, int height) noexcept;

    /**
     * @brief 更新窗口标题栏文本
     *
     * @param title 宽字符标题
     */
    void SetTitle(const wchar_t* title) noexcept;

private:
    /**
     * @brief 静态窗口过程转发入口
     */
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    /**
     * @brief 实例级消息处理
     */
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    /**
     * @brief 创建 DirectX 11 设备、上下文与交换链
     *
     * @param hwnd 目标窗口句柄
     * @return true 初始化成功
     */
    bool CreateDeviceD3D(HWND hwnd);

    /**
     * @brief 释放 DirectX 11 设备与交换链资源
     */
    void CleanupDeviceD3D() noexcept;

    /**
     * @brief 创建渲染目标视图（RTV）
     */
    void CreateRenderTarget();

    /**
     * @brief 释放渲染目标视图（RTV）
     */
    void CleanupRenderTarget() noexcept;

    /**
     * @brief 加载系统中文与基础字体，避免列表中文乱码
     */
    void LoadFonts();

    /**
     * @brief 执行单帧 ImGui 布局、渲染与 Present
     */
    void RenderFrame();

    /**
     * @brief 将窗口定位到鼠标所在显示器的工作区内并防止边缘溢出
     */
    void PositionNearCursor() noexcept;

    /** 应用实例句柄 */
    HINSTANCE instance_ = nullptr;
    /** 主窗口句柄 */
    HWND hwnd_ = nullptr;
    /** 唤出前的前台目标窗口句柄 */
    HWND previousForegroundWindow_ = nullptr;
    /** 窗口事件回调 */
    WindowCallbacks callbacks_;

    /** DirectX 11 设备与渲染管线对象 */
    ID3D11Device* d3dDevice_ = nullptr;
    ID3D11DeviceContext* d3dDeviceContext_ = nullptr;
    IDXGISwapChain* swapChain_ = nullptr;
    ID3D11RenderTargetView* mainRenderTargetView_ = nullptr;

    /** ImGui 是否已初始化 */
    bool imguiInitialized_ = false;
    /** 窗口当前可见状态 */
    bool visible_ = false;
    /** 输入法是否处于组合未提交态（组合期间 Enter 不触发粘贴） */
    bool imeComposing_ = false;
    /** 窗口尺寸变更待应用宽高 */
    UINT pendingResizeWidth_ = 0;
    UINT pendingResizeHeight_ = 0;
    /** 是否需要触发一帧重绘 */
    bool dirty_ = true;
};

}  // namespace quickclip::ui
