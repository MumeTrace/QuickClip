/**
 * @file theme.h
 * @brief QuickClip Material Design 3 主题体系、玻璃拟态绘制、窗口定位、壁纸裁剪与按需渲染调度模块
 * @details 集中管理：
 *          1. M3 浅色 / 深色 / 跟随系统 / 高对比度语义调色板与 ImGui 样式同步；
 *          2. 玻璃卡片、顶部高光描边、圆角毛玻璃 Tooltip 与 M3 轻涟漪辅助绘制；
 *          3. M3 Emphasized Decelerate 缓动与视图/标签滑动动画状态机（播完自动归零，不产生空闲 Present）；
 *          4. 跟随光标（边缘先翻转再夹紧）与屏幕居中定位计算（兼容负坐标多显示器）；
 *          5. 双窗口壁纸等比覆盖（cover）UV 裁剪计算与 UTF-8 字素簇安全截断；
 *          6. 事件驱动按需渲染调度器（隐藏与静止期无连续 Present）。
 * @author MumeTrace
 * @date 2026-12-09
 */

#pragma once

#include <imgui.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "core/models.h"

namespace quickclip::ui {

/**
 * @brief 统一的 Material Design 3 + 玻璃拟态语义调色板
 */
struct UiThemePalette {
    /** 当前解析后是否为深色外观 */
    bool isDark = false;
    /** 当前是否处于系统高对比度模式 */
    bool isHighContrast = false;

    /** 主窗口基底背景色（M3 Surface） */
    ImVec4 mainWindowBg{};
    /** 列表区域底色（M3 Surface Container Low） */
    ImVec4 listBg{};
    /** 普通卡片背景色（M3 Surface Container） */
    ImVec4 cardBg{};
    /** 选中卡片背景色（M3 Primary Container） */
    ImVec4 cardSelectedBg{};
    /** 卡片默认边框色（M3 Outline Variant） */
    ImVec4 cardBorder{};
    /** M3 Primary 品牌强调色 */
    ImVec4 brandBlue{};
    /** Primary 悬停 Tonal 底色 */
    ImVec4 brandBlueHoverBg{};
    /** 主正文文字颜色（M3 On Surface） */
    ImVec4 textPrimary{};
    /** 次要辅助文字颜色（M3 On Surface Variant） */
    ImVec4 textMuted{};
    /** 置顶徽章背景与文字色（M3 Secondary Container） */
    ImVec4 pinBadgeBg{};
    ImVec4 pinBadgeText{};
    /** 危险/失效提示色（M3 Error / Error Container） */
    ImVec4 dangerText{};
    ImVec4 dangerBg{};
    /** 警告/暂停提示色 */
    ImVec4 warningText{};
    /** 正常记录指示绿 */
    ImVec4 activeDotColor{};
    /** 窗口焦点外框色（无边框模式下区分激活/失焦状态） */
    ImVec4 focusOutline{};
    ImVec4 unfocusedOutline{};

    /** 设置页背景与卡片语义色 */
    ImVec4 settingsPageBg{};
    ImVec4 settingsCardBg{};
    ImVec4 settingsCardBorder{};
    ImVec4 settingsInputBorder{};
    ImVec4 settingsNavActiveBg{};
    ImVec4 settingsNavActiveText{};
    ImVec4 settingsPrimaryBtnBg{};
    ImVec4 settingsPrimaryBtnHover{};
    ImVec4 settingsPrimaryBtnActive{};
    ImVec4 settingsOutputAccent{};

    /** 图标与按钮高对比前景色（M3 On Primary） */
    ImVec4 onAccentText{};
    /** 顶栏齿轮/关闭图标常规颜色 */
    ImVec4 iconColor{};
    /** 图标悬停背景 */
    ImVec4 iconHoverBg{};
    /** 壁纸增强对比遮罩基础色 */
    ImVec4 wallpaperScrimBase{};
    /** 玻璃表面磨砂 tint（有壁纸时叠加在模糊背景上） */
    ImVec4 glassSurfaceTint{};
    /** 玻璃高光描边色（模拟玻璃折射亮边） */
    ImVec4 glassRimHighlight{};
    /** 玻璃轻投影颜色 */
    ImVec4 glassShadowColor{};
    /** 毛玻璃 Tooltip 基底与边框、快捷键药丸颜色 */
    ImVec4 tooltipGlassBg{};
    ImVec4 tooltipGlassBorder{};
    ImVec4 tooltipKbdBg{};
    ImVec4 tooltipKbdText{};
    /** M3 点击轻涟漪颜色 */
    ImVec4 rippleColor{};
    /** Toast 轻提示气泡背景与边框色 */
    ImVec4 toastBg{};
    ImVec4 toastBorder{};
};

/**
 * @brief 窗口定位计算输出的屏幕坐标点（物理像素）
 */
struct PopupWindowPoint {
    int x = 0;
    int y = 0;
};

/**
 * @brief 壁纸等比覆盖裁剪计算输出的纹理 UV 坐标（保证落在 [0, 1] 内且无拉伸）
 */
struct CoverCropUv {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
};

/**
 * @brief M3 视图切换与界面过渡动画状态机（微秒级时钟，支持延迟首帧起播，播完自动归零）
 */
class TransitionAnimator {
public:
    /**
     * @brief 启动一次新的过渡动画（立即计时）
     *
     * @param nowUs 当前单调时钟微秒值
     * @param durationMs 持续时长（毫秒，建议 180~280ms）
     * @param direction 方向系数
     */
    void Start(std::uint64_t nowUs, std::uint64_t durationMs, float direction = 1.0f) noexcept;

    /**
     * @brief 预约在下一渲染首帧才正式起播，避免 ResizeBuffers 消耗前几帧造成跳变
     *
     * @param durationMs 持续时长（毫秒）
     * @param direction 方向系数
     */
    void ArmOnNextFrame(std::uint64_t durationMs, float direction = 1.0f) noexcept;

    /**
     * @brief 评估当前缓动进度（[0.0, 1.0]），未结束时置 inOutHasActiveAnimation = true 以满帧 VSync 渲染
     *
     * @param nowUs 当前单调时钟微秒值
     * @param inOutHasActiveAnimation 渲染上下文连续动画标志
     * @return float M3 Emphasized Decelerate 缓动进度（1.0 表示已完成）
     */
    float Evaluate(std::uint64_t nowUs, bool& inOutHasActiveAnimation) noexcept;

    /**
     * @brief 获取动画方向系数
     */
    float Direction() const noexcept { return direction_; }

    /**
     * @brief 查询动画当前是否仍在进行或已预约
     */
    bool IsActive() const noexcept { return active_ || armed_; }

private:
    bool active_ = false;
    bool armed_ = false;
    std::uint64_t startUs_ = 0;
    std::uint64_t durationUs_ = 240000ULL;
    float direction_ = 1.0f;
};

/**
 * @brief 连续可打断的指数阻尼平滑值（适合滑块胶囊、悬停渐变、卡片选中跟随与平滑滚动）
 * @details 基于真实帧间隔 dt（秒）按 1 - exp(-speed * dt) 推进，天然帧率无关（60/120/144Hz 曲线完全一致），
 *          误差小于 epsilon 时自动吸附目标并停止请求动画帧，保持静止零功耗。
 */
struct SmoothFloat {
    float current = 0.0f;
    float target = 0.0f;
    bool initialized = false;

    /**
     * @brief 立即将当前值与目标值同步（无动画，用于首次初始化）
     */
    void Snap(float value) noexcept {
        current = value;
        target = value;
        initialized = true;
    }

    /**
     * @brief 更新目标值并按真实帧间隔平滑推进；尚未收敛时置 inOutHasActiveAnimation = true
     *
     * @param newTarget 新目标值
     * @param dtSec 本帧真实时间间隔（秒）
     * @param speed 阻尼响应速度（典型值 14~22，越大越敏捷）
     * @param epsilon 收敛吸附阈值
     * @param inOutHasActiveAnimation 连续动画标志
     * @return float 当前平滑值
     */
    float Step(float newTarget,
               float dtSec,
               float speed,
               float epsilon,
               bool& inOutHasActiveAnimation) noexcept;
};

/**
 * @brief M3 点击轻涟漪状态（微秒时钟 + 帧率无关扩散）
 */
struct RippleState {
    bool active = false;
    ImVec2 originScreen{};
    float maxRadius = 48.0f;
    std::uint64_t startUs = 0;
    std::uint64_t durationUs = 260000ULL;

    void Trigger(const ImVec2& screenPos, float radius, std::uint64_t nowUs, std::uint64_t durationMs = 260ULL) noexcept;

    void DrawAndAdvance(ImDrawList* drawList,
                        const ImVec2& clipMin,
                        const ImVec2& clipMax,
                        const ImVec4& rippleColor,
                        std::uint64_t nowUs,
                        bool& inOutHasActiveAnimation) noexcept;
};

/**
 * @brief Material Design 3 Emphasized Decelerate 缓动曲线（输入 [0, 1]，输出 [0, 1]）
 */
float EaseM3EmphasizedDecelerate(float t) noexcept;

/**
 * @brief 探测 Windows 系统当前是否处于深色应用主题
 */
bool DetectSystemDarkTheme() noexcept;

/**
 * @brief 探测 Windows 系统当前是否开启了高对比度辅助功能
 */
bool DetectSystemHighContrast() noexcept;

/**
 * @brief 根据用户主题模式、系统深浅色与高对比度状态解析最终 M3 调色板
 */
UiThemePalette ResolveThemePalette(core::ThemeMode mode,
                                   bool systemDark,
                                   bool highContrast) noexcept;

/**
 * @brief 将 M3 调色板与当前 DPI 缩放同步应用到 Dear ImGui 全局样式
 */
void ApplyThemeToImGuiStyle(const UiThemePalette& palette, float dpiScale) noexcept;

/**
 * @brief 绘制统一美化的 M3 毛玻璃 Tooltip（支持可选快捷键胶囊标签，如 "隐藏窗口" + "Esc"）
 *
 * @param palette 当前主题调色板
 * @param dpiScale 当前 DPI 缩放倍率
 * @param label 主提示文案
 * @param shortcutHint 可选快捷键标签（为空时不绘制药丸）
 */
void DrawGlassTooltip(const UiThemePalette& palette,
                      float dpiScale,
                      const char* label,
                      const char* shortcutHint = nullptr);

/**
 * @brief 在 DirectComposition 透明外框留白区绘制柔和多层悬浮投影（不依赖 Win10 粗糙系统边框）
 *
 * @param drawList 目标底层绘制列表（通常为 GetBackgroundDrawList）
 * @param bodyMin 窗口主体内容区左上角屏幕坐标
 * @param bodyMax 窗口主体内容区右下角屏幕坐标
 * @param cornerRadius 窗口主体微圆角半径（像素）
 * @param dpiScale 当前 DPI 缩放倍率
 * @param focused 窗口当前是否处于激活焦点态
 * @param palette 当前主题调色板
 */
void DrawWindowOuterShadow(ImDrawList* drawList,
                           const ImVec2& bodyMin,
                           const ImVec2& bodyMax,
                           float cornerRadius,
                           float dpiScale,
                           bool focused,
                           const UiThemePalette& palette) noexcept;

/**
 * @brief 绘制贴合窗口微圆角的细腻 1px 玻璃描边与外缘对比细线（替代突兀直角粗框）
 *
 * @param drawList 目标前景绘制列表（通常为 GetForegroundDrawList）
 * @param bodyMin 窗口主体内容区左上角屏幕坐标
 * @param bodyMax 窗口主体内容区右下角屏幕坐标
 * @param cornerRadius 窗口主体微圆角半径（像素）
 * @param focused 窗口当前是否处于激活焦点态
 * @param hasWallpaper 当前窗口是否绘制了自定义壁纸
 * @param palette 当前主题调色板
 */
void DrawWindowRefinedBorder(ImDrawList* drawList,
                             const ImVec2& bodyMin,
                             const ImVec2& bodyMax,
                             float cornerRadius,
                             bool focused,
                             bool hasWallpaper,
                             const UiThemePalette& palette) noexcept;

/**
 * @brief 计算主窗口在目标显示器工作区内的安全弹出坐标
 */
PopupWindowPoint ComputePopupWindowPosition(core::WindowPositionMode mode,
                                            int cursorX,
                                            int cursorY,
                                            int workLeft,
                                            int workTop,
                                            int workRight,
                                            int workBottom,
                                            int windowWidth,
                                            int windowHeight,
                                            int cursorOffsetPx = 12) noexcept;

/**
 * @brief 按目标窗口画幅比例计算壁纸等比覆盖（cover）UV 裁剪区域
 * @details 预览框与实际窗口背景渲染共用此函数，保证裁剪结果一致、不拉伸且始终限制在 [0, 1] 边界内。
 */
CoverCropUv ComputeCoverCropUv(std::uint32_t imageWidth,
                               std::uint32_t imageHeight,
                               float targetWidth,
                               float targetHeight,
                               float centerX,
                               float centerY,
                               float zoom) noexcept;

/**
 * @brief 在不拆分 UTF-8 码点、组合附加符与 ZWJ 表情序列的前提下截断列表展示摘要
 */
std::string TruncateUtf8GraphemeSafe(std::string_view utf8Text,
                                     std::size_t maxGraphemes,
                                     std::size_t maxLines = 2U);

/**
 * @brief 按需事件驱动渲染调度状态机
 */
class RenderScheduler {
public:
    /** 无限等待常量（毫秒） */
    static constexpr std::uint32_t kWaitInfinite = 0xFFFFFFFFU;
    /** 遮挡状态低频探测间隔（毫秒） */
    static constexpr std::uint32_t kOccludedProbeIntervalMs = 150U;
    /** 输入后为确保悬停、AutoResize 布局与弹窗状态收敛而补画的额外帧数 */
    static constexpr std::uint32_t kPostInputSettleFrames = 4U;

    void SetVisible(bool visible) noexcept;
    void SetMinimized(bool minimized) noexcept;
    void SetOccluded(bool occluded) noexcept;
    void MarkDirty() noexcept;
    void MarkInputEvent() noexcept;
    /** 标记当前是否存在连续高帧率动画（true 时直通 VSync 0 等待；false 时回归按需低功耗休眠） */
    void SetContinuousAnimation(bool active) noexcept;
    void SetNextAnimationDeadlineMs(std::uint64_t deadlineMs) noexcept;
    void OnDeviceLost() noexcept;
    void OnDeviceRestored() noexcept;

    bool ShouldRenderNow(std::uint64_t nowMs) const noexcept;
    void BeginFrame() noexcept;
    void OnFramePresented(std::uint64_t nowMs) noexcept;
    std::uint32_t ComputeWaitTimeoutMs(std::uint64_t nowMs) const noexcept;

    std::uint64_t PresentCount() const noexcept { return presentCount_; }
    bool IsOccluded() const noexcept { return occluded_; }
    bool IsDeviceLost() const noexcept { return deviceLost_; }

private:
    bool visible_ = false;
    bool minimized_ = false;
    bool occluded_ = false;
    bool deviceLost_ = false;
    bool dirty_ = true;
    bool continuousAnimation_ = false;
    std::uint32_t settleFramesRemaining_ = 0;
    std::uint64_t nextDeadlineMs_ = 0;
    std::uint64_t presentCount_ = 0;
};

}  // namespace quickclip::ui
