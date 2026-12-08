/**
 * @file hotkey_manager.h
 * @brief 全局快捷键注册与冲突降级管理模块
 * @details 严格落实第二阶段设计文档 3.1 与 3.2：
 *          - 以 Win+V 为首选目标而非暴力吞掉所有 Win 键；
 *          - 检测系统冲突并在失败时自动回退注册备用组合（如 Ctrl+Alt+V），
 *            同时向界面与托盘暴露清晰冲突原因，保留托盘入口始终可用。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <windows.h>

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
 * @brief 快捷键注册结果状态
 */
struct HotkeyRegistrationResult {
    /** 是否成功注册了首选或备用快捷键 */
    bool registered = false;
    /** 是否因首选快捷键冲突而回退到了备用快捷键 */
    bool fellBackToSecondary = false;
    /** 最终生效的快捷键显示名称（未注册成功时为空） */
    std::string activeHotkey;
    /** 若发生冲突，记录脱敏冲突说明以便界面轻提示 */
    std::string statusNotice;
};

/**
 * @brief Win32 全局快捷键管理器
 */
class HotkeyManager {
public:
    /** 主唤出快捷键在 Win32 窗口中的固定 ID */
    static constexpr int kToggleWindowHotkeyId = 0x5143;

    /**
     * @brief 构造快捷键管理器
     */
    HotkeyManager() = default;

    /**
     * @brief 析构并确保注销全部已注册热键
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
     * @brief 向指定窗口注册首选快捷键，若冲突则自动尝试备用快捷键
     *
     * @param hwnd 接收 WM_HOTKEY 的目标窗口句柄
     * @param primaryHotkey 首选热键文本（默认 "Win+V"）
     * @param fallbackHotkey 备用热键文本（默认 "Ctrl+Alt+V"）
     * @return HotkeyRegistrationResult 注册与回退结果
     */
    HotkeyRegistrationResult RegisterWithFallback(HWND hwnd,
                                                  std::string_view primaryHotkey,
                                                  std::string_view fallbackHotkey);

    /**
     * @brief 注销当前窗口已注册的全局热键
     */
    void Unregister() noexcept;

    /**
     * @brief 获取当前实际生效的热键名称
     *
     * @return const std::string& 生效热键名称（未注册时为空）
     */
    const std::string& ActiveHotkey() const noexcept;

private:
    /** 绑定接收 WM_HOTKEY 的窗口句柄 */
    HWND hwnd_ = nullptr;
    /** 当前是否已注册有效热键 */
    bool registered_ = false;
    /** 当前已生效的热键显示名 */
    std::string activeHotkey_;
};

}  // namespace quickclip::hotkey
