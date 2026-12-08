/**
 * @file hotkey_manager.h
 * @brief 全局快捷键注册、Win+V 精准钩子接管与冲突降级管理模块
 * @details 严格落实需求文档与第二阶段设计文档 3.1 / 3.2：
 *          1. 首选尝试 RegisterHotKey；当 Win+V 被 Windows 自带剪贴板历史占用时，
 *             自动启用轻量级 WH_KEYBOARD_LL 低级键盘钩子精准接管 Win+V；
 *          2. 钩子仅拦截“仅按住 Win + 按下 V”的单一组合，绝不吞掉单独 Win 键或
 *             Win+E / Win+D / Win+Shift+S 等任何其他系统快捷键；
 *          3. 若钩子安装亦失败，自动回退注册备用组合（Ctrl+Alt+V）并输出明确冲突提示，
 *             同时保留系统托盘入口始终可用。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <windows.h>

#include <atomic>
#include <string>
#include <string_view>

namespace quickclip::hotkey {

/**
 * @brief 全局快捷键解析后的 Win32 组合键参数
 */
struct HotkeySpec {
    /** Win32 RegisterHotKey 修饰键掩码（如 MOD_WIN / MOD_CONTROL | MOD_ALT） */
    UINT modifiers = 0;
    /** 虚拟键码（如 'V'） */
    UINT virtualKey = 0;
    /** 规范化显示名称（如 "Win+V"） */
    std::string displayName;
};

/**
 * @brief 热键当前生效的实现模式
 */
enum class HotkeyMode {
    /** 未能注册任何全局热键（仅托盘可用） */
    None = 0,
    /** 通过标准 Win32 RegisterHotKey 注册生效 */
    RegisterHotKey = 1,
    /** 通过低级键盘钩子精准接管 Win+V（取缔系统自带剪贴板） */
    LowLevelWinVHook = 2
};

/**
 * @brief 快捷键注册结果状态
 */
struct HotkeyRegistrationResult {
    /** 是否成功接管或注册了首选/备用快捷键 */
    bool registered = false;
    /** 是否因首选快捷键冲突且钩子失败而回退到了备用快捷键 */
    bool fellBackToSecondary = false;
    /** 当前生效的热键实现模式 */
    HotkeyMode mode = HotkeyMode::None;
    /** 最终生效的快捷键显示名称（未注册成功时为空） */
    std::string activeHotkey;
    /** 给用户展示的状态或冲突提示文案（供界面与托盘气泡提示） */
    std::string statusNotice;
};

/**
 * @brief Win32 全局快捷键与精准 Win+V 钩子管理器
 */
class HotkeyManager {
public:
    /** 主唤出快捷键在 Win32 窗口中的固定 ID */
    static constexpr int kToggleWindowHotkeyId = 0x5143;

    /** 低级键盘钩子触发主窗口唤出时投递的自定义异步消息 */
    static constexpr UINT kHookTriggeredMessage = WM_APP + 103;

    /**
     * @brief 构造快捷键管理器
     */
    HotkeyManager() = default;

    /**
     * @brief 析构并确保卸载键盘钩子与注销全部热键
     */
    ~HotkeyManager();

    HotkeyManager(const HotkeyManager&) = delete;
    HotkeyManager& operator=(const HotkeyManager&) = delete;

    /**
     * @brief 将字符串形式的热键（如 "Win+V" / "Ctrl+Alt+V"）解析为 Win32 参数
     *
     * @param hotkeyText 热键配置文本
     * @param outSpec 解析输出结构
     * @return true 解析合法；false 格式不支持
     */
    static bool ParseHotkey(std::string_view hotkeyText, HotkeySpec& outSpec);

    /**
     * @brief 纯逻辑判定当前按键事件是否应作为 Win+V 被精准拦截（无窗口依赖，供单测验证）
     *
     * @param vkCode 当前触发的虚拟键码
     * @param isKeyDown true 按下事件；false 抬起事件
     * @param winDown 左/右 Win 键是否处于按下状态
     * @param ctrlDown Ctrl 键是否处于按下状态
     * @param altDown Alt 键是否处于按下状态
     * @param shiftDown Shift 键是否处于按下状态
     * @param isInjected 是否为程序注入事件
     * @return true 精准匹配纯 Win+V 按下，应拦截并唤出 QuickClip
     */
    static bool ShouldInterceptWinVPress(UINT vkCode,
                                         bool isKeyDown,
                                         bool winDown,
                                         bool ctrlDown,
                                         bool altDown,
                                         bool shiftDown,
                                         bool isInjected) noexcept;

    /**
     * @brief 向指定窗口注册首选快捷键；若 Win+V 与系统冲突则自动启用精准键盘钩子接管，
     *        若钩子也失败则回退注册备用快捷键
     *
     * @param hwnd 接收 WM_HOTKEY 或 kHookTriggeredMessage 的目标窗口句柄
     * @param primaryHotkey 首选热键文本（默认 "Win+V"）
     * @param fallbackHotkey 备用热键文本（默认 "Ctrl+Alt+V"）
     * @return HotkeyRegistrationResult 注册、接管与回退结果
     */
    HotkeyRegistrationResult RegisterWithFallback(HWND hwnd,
                                                  std::string_view primaryHotkey,
                                                  std::string_view fallbackHotkey);

    /**
     * @brief 注销当前窗口已注册的全局热键并卸载低级键盘钩子
     */
    void Unregister() noexcept;

    /**
     * @brief 获取当前实际生效的热键名称
     *
     * @return const std::string& 生效热键名称（未注册时为空）
     */
    const std::string& ActiveHotkey() const noexcept;

    /**
     * @brief 获取当前热键生效模式
     *
     * @return HotkeyMode 生效模式枚举
     */
    HotkeyMode Mode() const noexcept;

private:
    /**
     * @brief 低级键盘钩子静态回调（仅做极轻量判断与 PostMessage，绝不阻塞）
     */
    static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);

    /**
     * @brief 在拦截 Win+V 后注入一个无害屏蔽键，防止随后松开 Win 键时误弹出开始菜单
     */
    static void SuppressStartMenuOnWinRelease() noexcept;

    /** 绑定接收热键消息的窗口句柄 */
    HWND hwnd_ = nullptr;
    /** 是否已通过 RegisterHotKey 注册热键 */
    bool registeredHotKey_ = false;
    /** 低级键盘钩子句柄（仅当 Win+V 走钩子接管时非空） */
    HHOOK keyboardHook_ = nullptr;
    /** 当前生效模式 */
    HotkeyMode mode_ = HotkeyMode::None;
    /** 当前已生效的热键显示名 */
    std::string activeHotkey_;

    /** 供静态钩子回调访问的活跃实例指针 */
    static std::atomic<HotkeyManager*> sActiveHookOwner_;
    /** 记录本次是否已吞掉 Win+V 的按下事件，以便配套吞掉对应的 V 抬起 */
    std::atomic<bool> suppressNextVKeyUp_{false};
};

}  // namespace quickclip::hotkey
