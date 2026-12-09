/**
 * @file hotkey_manager.cpp
 * @brief 全局快捷键注册、Win+V 独立线程低级钩子接管与冲突降级实现
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "hotkey/hotkey_manager.h"

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <mutex>
#include <sstream>

#include "core/exceptions.h"
#include "core/logger.h"

namespace quickclip::hotkey {

std::atomic<HotkeyManager*> HotkeyManager::sActiveHookOwner_{nullptr};

namespace {

/**
 * @brief 将 ASCII 令牌修剪空白并转为大写
 */
std::string NormalizeTokenUpper(std::string_view token) {
    std::size_t begin = 0;
    while (begin < token.size() && std::isspace(static_cast<unsigned char>(token[begin])) != 0) {
        ++begin;
    }
    std::size_t end = token.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(token[end - 1])) != 0) {
        --end;
    }

    std::string out(token.substr(begin, end - begin));
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char ch) {
        return static_cast<char>(std::toupper(ch));
    });
    return out;
}

/**
 * @brief 判断指定虚拟键当前是否处于异步按下状态
 */
bool IsKeyDownAsync(int vk) noexcept {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

}  // namespace

HotkeyManager::~HotkeyManager() {
    Unregister();
}

bool HotkeyManager::ParseHotkey(std::string_view hotkeyText, HotkeySpec& outSpec) {
    outSpec = HotkeySpec{};

    std::stringstream ss{std::string(hotkeyText)};
    std::string part;
    UINT mods = MOD_NOREPEAT;
    UINT vk = 0;

    while (std::getline(ss, part, '+')) {
        const std::string token = NormalizeTokenUpper(part);
        if (token.empty()) {
            continue;
        }
        if (token == "WIN" || token == "SUPER") {
            mods |= MOD_WIN;
        } else if (token == "CTRL" || token == "CONTROL") {
            mods |= MOD_CONTROL;
        } else if (token == "ALT") {
            mods |= MOD_ALT;
        } else if (token == "SHIFT") {
            mods |= MOD_SHIFT;
        } else if (token.size() == 1 && std::isalnum(static_cast<unsigned char>(token[0])) != 0) {
            vk = static_cast<UINT>(token[0]);
        } else {
            return false;
        }
    }

    // 必须至少包含一个修饰键和一个有效主键，禁止吞掉单键或单独 Win 键
    if ((mods & ~MOD_NOREPEAT) == 0 || vk == 0) {
        return false;
    }

    outSpec.modifiers = mods;
    outSpec.virtualKey = vk;
    outSpec.displayName = std::string(hotkeyText);
    return true;
}

bool HotkeyManager::EvaluateModifierDown(bool& trackedDown,
                                         std::uint64_t lastDownTickMs,
                                         std::uint64_t nowTickMs,
                                         bool asyncDown) noexcept {
    if (asyncDown) {
        return true;
    }
    if (!trackedDown) {
        return false;
    }
    // 快按连击时 GetAsyncKeyState 可能短时滞后；超过容忍窗口仍为未按下说明松键在提权窗口丢失，自动自愈
    const std::uint64_t elapsed = (nowTickMs >= lastDownTickMs) ? (nowTickMs - lastDownTickMs) : 0ULL;
    if (elapsed <= kFastTapGraceMs) {
        return true;
    }
    trackedDown = false;
    return false;
}

bool HotkeyManager::ShouldInterceptWinVPress(UINT vkCode,
                                             bool isKeyDown,
                                             bool winDown,
                                             bool ctrlDown,
                                             bool altDown,
                                             bool shiftDown,
                                             bool isInjected) noexcept {
    if (isInjected || !isKeyDown) {
        return false;
    }
    // 仅匹配“仅按住 Win + V”，不影响 Win+Shift+V、Ctrl+Win+V 或其他 Win 组合键
    return vkCode == 'V' && winDown && !ctrlDown && !altDown && !shiftDown;
}

void HotkeyManager::SuppressStartMenuOnWinRelease() noexcept {
    // 在钩子回调外注入未分配功能的虚拟键抬起事件，使 Windows 认为 Win 键参与了组合键，
    // 从而在随后松开 Win 键时不会误弹出开始菜单（单按 Win 键不会进入此路径）
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = 0xFF;
    input.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &input, sizeof(INPUT));
}

void HotkeyManager::ResetModifierTracking() noexcept {
    lWin_ = {};
    rWin_ = {};
    lCtrl_ = {};
    rCtrl_ = {};
    lAlt_ = {};
    rAlt_ = {};
    lShift_ = {};
    rShift_ = {};
}

LRESULT CALLBACK HotkeyManager::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && lParam != 0) {
        HotkeyManager* owner = sActiveHookOwner_.load(std::memory_order_acquire);
        if (owner != nullptr && owner->hwnd_ != nullptr) {
            const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
            const bool isKeyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
            const bool isKeyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
            const bool isInjected = (kb->flags & LLKHF_INJECTED) != 0;
            const std::uint64_t nowMs = GetTickCount64();

            // 1. 实时追踪物理修饰键按下/抬起，避免快按 Win+V 时 GetAsyncKeyState 更新滞后漏截
            if (!isInjected) {
                auto updateTracked = [&](TrackedKeyState& state) {
                    if (isKeyDown) {
                        state.down = true;
                        state.lastDownMs = nowMs;
                    } else if (isKeyUp) {
                        state.down = false;
                    }
                };

                switch (kb->vkCode) {
                    case VK_LWIN:
                        updateTracked(owner->lWin_);
                        if (isKeyUp) {
                            owner->suppressNextVKeyUp_.store(false, std::memory_order_release);
                        }
                        break;
                    case VK_RWIN:
                        updateTracked(owner->rWin_);
                        if (isKeyUp) {
                            owner->suppressNextVKeyUp_.store(false, std::memory_order_release);
                        }
                        break;
                    case VK_LCONTROL:
                        updateTracked(owner->lCtrl_);
                        break;
                    case VK_RCONTROL:
                        updateTracked(owner->rCtrl_);
                        break;
                    case VK_LMENU:
                        updateTracked(owner->lAlt_);
                        break;
                    case VK_RMENU:
                        updateTracked(owner->rAlt_);
                        break;
                    case VK_LSHIFT:
                        updateTracked(owner->lShift_);
                        break;
                    case VK_RSHIFT:
                        updateTracked(owner->rShift_);
                        break;
                    default:
                        break;
                }
            }

            // 2. 精准匹配纯 Win+V 按下与对应 V 抬起
            if (kb->vkCode == 'V') {
                if (isKeyDown) {
                    const bool lWinDown = EvaluateModifierDown(
                        owner->lWin_.down, owner->lWin_.lastDownMs, nowMs, IsKeyDownAsync(VK_LWIN));
                    const bool rWinDown = EvaluateModifierDown(
                        owner->rWin_.down, owner->rWin_.lastDownMs, nowMs, IsKeyDownAsync(VK_RWIN));
                    const bool winDown = lWinDown || rWinDown;

                    const bool ctrlDown =
                        EvaluateModifierDown(
                            owner->lCtrl_.down, owner->lCtrl_.lastDownMs, nowMs, IsKeyDownAsync(VK_LCONTROL)) ||
                        EvaluateModifierDown(
                            owner->rCtrl_.down, owner->rCtrl_.lastDownMs, nowMs, IsKeyDownAsync(VK_RCONTROL));
                    const bool altDown =
                        EvaluateModifierDown(
                            owner->lAlt_.down, owner->lAlt_.lastDownMs, nowMs, IsKeyDownAsync(VK_LMENU)) ||
                        EvaluateModifierDown(
                            owner->rAlt_.down, owner->rAlt_.lastDownMs, nowMs, IsKeyDownAsync(VK_RMENU));
                    const bool shiftDown =
                        EvaluateModifierDown(
                            owner->lShift_.down, owner->lShift_.lastDownMs, nowMs, IsKeyDownAsync(VK_LSHIFT)) ||
                        EvaluateModifierDown(
                            owner->rShift_.down, owner->rShift_.lastDownMs, nowMs, IsKeyDownAsync(VK_RSHIFT));

                    if (ShouldInterceptWinVPress(
                            kb->vkCode, true, winDown, ctrlDown, altDown, shiftDown, isInjected)) {
                        // 仅首次按下唤出，按住期间的重复按键静默吞掉；回调内不调用 SendInput 防止重入
                        if (!owner->suppressNextVKeyUp_.exchange(true, std::memory_order_acq_rel)) {
                            const DWORD hookTid = owner->hookThreadId_.load(std::memory_order_acquire);
                            if (hookTid != 0) {
                                PostThreadMessageW(hookTid, kThreadSuppressStartMenuMsg, 0, 0);
                            }
                            PostMessageW(owner->hwnd_, kHookTriggeredMessage, 0, 0);
                        }
                        return 1;
                    }
                } else if (isKeyUp && owner->suppressNextVKeyUp_.exchange(false, std::memory_order_acq_rel)) {
                    // 配套吞掉本次被拦截 Win+V 对应的 V 键抬起，避免目标窗口收到残留松键消息
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

bool HotkeyManager::StartHookThread() {
    StopHookThread();
    ResetModifierTracking();
    suppressNextVKeyUp_.store(false, std::memory_order_release);
    sActiveHookOwner_.store(this, std::memory_order_release);

    std::mutex readyMutex;
    std::condition_variable readyCv;
    bool ready = false;
    bool installed = false;

    hookThread_ = std::thread([this, &readyMutex, &readyCv, &ready, &installed]() {
        // 先强制创建本线程消息队列，确保 PostThreadMessageW 立即就绪
        MSG msg{};
        PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        const DWORD tid = GetCurrentThreadId();
        hookThreadId_.store(tid, std::memory_order_release);

        HHOOK hook = SetWindowsHookExW(
            WH_KEYBOARD_LL, &HotkeyManager::LowLevelKeyboardProc, GetModuleHandleW(nullptr), 0);

        {
            std::lock_guard<std::mutex> lock(readyMutex);
            installed = (hook != nullptr);
            ready = true;
        }
        readyCv.notify_one();

        if (hook == nullptr) {
            hookThreadId_.store(0, std::memory_order_release);
            return;
        }

        // 极简专用消息循环：不做任何渲染、磁盘 I/O 或弹窗，保证微秒级响应、永不超时被系统摘钩
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == kThreadSuppressStartMenuMsg) {
                SuppressStartMenuOnWinRelease();
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        UnhookWindowsHookEx(hook);
        hookThreadId_.store(0, std::memory_order_release);
    });

    {
        std::unique_lock<std::mutex> lock(readyMutex);
        readyCv.wait(lock, [&]() { return ready; });
    }

    if (!installed) {
        if (hookThread_.joinable()) {
            hookThread_.join();
        }
        HotkeyManager* expected = this;
        sActiveHookOwner_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
        return false;
    }
    return true;
}

void HotkeyManager::StopHookThread() noexcept {
    const DWORD tid = hookThreadId_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, WM_QUIT, 0, 0);
    }
    if (hookThread_.joinable()) {
        hookThread_.join();
    }
    hookThreadId_.store(0, std::memory_order_release);

    HotkeyManager* expected = this;
    sActiveHookOwner_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    suppressNextVKeyUp_.store(false, std::memory_order_release);
    ResetModifierTracking();
}

HotkeyRegistrationResult HotkeyManager::RegisterWithFallback(HWND hwnd,
                                                             std::string_view primaryHotkey,
                                                             std::string_view fallbackHotkey) {
    Unregister();
    HotkeyRegistrationResult result;

    if (hwnd == nullptr || !IsWindow(hwnd)) {
        result.statusNotice = "窗口未就绪，已保留系统托盘入口";
        return result;
    }

    HotkeySpec primarySpec;
    const bool primaryValid = ParseHotkey(primaryHotkey, primarySpec);

    // 1. 先尝试标准 RegisterHotKey（若系统未占用则零钩子开销）
    if (primaryValid &&
        RegisterHotKey(hwnd, kToggleWindowHotkeyId, primarySpec.modifiers, primarySpec.virtualKey) != FALSE) {
        hwnd_ = hwnd;
        registeredHotKey_ = true;
        mode_ = HotkeyMode::RegisterHotKey;
        activeHotkey_ = primarySpec.displayName;
        result.registered = true;
        result.mode = mode_;
        result.activeHotkey = activeHotkey_;
        result.statusNotice = "已通过系统热键绑定 " + activeHotkey_;
        core::Logger::Instance().Log(core::LogLevel::Info, {"hotkey", "PRIMARY_HOTKEY_REGISTERED", -1, 1});
        return result;
    }

    // 2. 若首选为 Win+V 且被 Windows 自带剪贴板历史占用，启用独立线程低级键盘钩子接管 Win+V
    const bool isWinV = primaryValid &&
                        (primarySpec.modifiers == (MOD_WIN | MOD_NOREPEAT)) &&
                        (primarySpec.virtualKey == 'V');
    if (isWinV) {
        hwnd_ = hwnd;
        if (StartHookThread()) {
            mode_ = HotkeyMode::LowLevelWinVHook;
            activeHotkey_ = "Win+V";
            result.registered = true;
            result.mode = mode_;
            result.activeHotkey = activeHotkey_;
            result.statusNotice = "已由独立线程接管 Win+V（覆盖系统剪贴板；管理员窗口因系统 UIPI 限制可能仍触发系统剪贴板）";
            core::Logger::Instance().Log(core::LogLevel::Info, {"hotkey", "WIN_V_HOOK_INSTALLED", -1, 1});
            return result;
        }

        hwnd_ = nullptr;
    }

    core::Logger::Instance().Log(
        core::LogLevel::Warn,
        {"hotkey", core::ErrorCodeToString(core::ErrorCode::HotkeyRegistrationFailed), -1, 1});

    // 3. 回退注册备用组合键（如 Ctrl+Alt+V）
    HotkeySpec fallbackSpec;
    if (ParseHotkey(fallbackHotkey, fallbackSpec) &&
        fallbackSpec.displayName != primarySpec.displayName &&
        RegisterHotKey(hwnd, kToggleWindowHotkeyId, fallbackSpec.modifiers, fallbackSpec.virtualKey) != FALSE) {
        hwnd_ = hwnd;
        registeredHotKey_ = true;
        mode_ = HotkeyMode::RegisterHotKey;
        activeHotkey_ = fallbackSpec.displayName;
        result.registered = true;
        result.fellBackToSecondary = true;
        result.mode = mode_;
        result.activeHotkey = activeHotkey_;
        result.statusNotice = std::string(primaryHotkey) + " 接管失败，已自动回退至 " + activeHotkey_ + "（也可从托盘打开）";
        core::Logger::Instance().Log(core::LogLevel::Info, {"hotkey", "FALLBACK_HOTKEY_REGISTERED", -1, 1});
        return result;
    }

    // 4. 所有热键均冲突时降级为仅保留托盘菜单入口
    result.registered = false;
    result.mode = HotkeyMode::None;
    result.statusNotice = "全局快捷键均冲突或被拦截，请通过系统托盘打开 QuickClip";
    return result;
}

void HotkeyManager::Unregister() noexcept {
    StopHookThread();

    if (registeredHotKey_ && hwnd_ != nullptr) {
        UnregisterHotKey(hwnd_, kToggleWindowHotkeyId);
        registeredHotKey_ = false;
    }
    hwnd_ = nullptr;
    mode_ = HotkeyMode::None;
    activeHotkey_.clear();
}

const std::string& HotkeyManager::ActiveHotkey() const noexcept {
    return activeHotkey_;
}

HotkeyMode HotkeyManager::Mode() const noexcept {
    return mode_;
}

}  // namespace quickclip::hotkey
