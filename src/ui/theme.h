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
 * @brief M3 视图切换与界面过渡动画状态机（播完自动归零，不产生空闲重绘）
 */
class TransitionAnimator {
public:
    /** 动画刷新帧间隔（约 60fps） */
    static constexpr std::uint64_t kAnimFrameIntervalMs = 16ULL;

    /**
     * @brief 启动一次新的过渡动画
     *
     * @param nowMs 当前单调时钟毫秒值
     * @param durationMs 持续时长（毫秒，建议 160~240ms）
     * @param direction 滑动方向（+1 从右/下进场，-1 从左/上进场，0 仅淡入）
     */
    void Start(std::uint64_t nowMs, std::uint64_t durationMs, float direction = 1.0f) noexcept;

    /**
     * @brief 评估当前缓动进度（[0.0, 1.0]），若动画未结束则写入下帧唤醒时刻
     *
     * @param nowMs 当前单调时钟毫秒值
     * @param inOutNextDeadlineMs 渲染上下文的下一动画唤醒时刻（仅在更早时更新）
     * @return float M3 Emphasized Decelerate 缓动进度（1.0 表示已完成）
     */
    float Evaluate(std::uint64_t nowMs, std::uint64_t& inOutNextDeadlineMs) noexcept;

    /**
     * @brief 获取动画方向系数
     */
    float Direction() const noexcept { return direction_; }

    /**
     * @brief 查询动画当前是否仍在进行中
     */
    bool IsActive() const noexcept { return active_; }

private:
    bool active_ = false;
    std::uint64_t startMs_ = 0;
    std::uint64_t durationMs_ = 200ULL;
    float direction_ = 1.0f;
};

/**
 * @brief M3 点击轻涟漪状态（用于按钮/标签/卡片触感反馈）
 */
struct RippleState {
    bool active = false;
    ImVec2 originScreen{};
    float maxRadius = 48.0f;
    std::uint64_t startMs = 0;
    std::uint64_t durationMs = 240ULL;

    /**
     * @brief 在指定屏幕坐标触发一次 M3 涟漪
     */
    void Trigger(const ImVec2& screenPos, float radius, std::uint64_t nowMs, std::uint64_t duration = 240ULL) noexcept;

    /**
     * @brief 绘制当前涟漪并在未结束时请求下一动画帧
     */
    void DrawAndAdvance(ImDrawList* drawList,
                        const ImVec2& clipMin,
                        const ImVec2& clipMax,
                        const ImVec4& rippleColor,
                        std::uint64_t nowMs,
                        std::uint64_t& inOutNextDeadlineMs) noexcept;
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
    std::uint32_t settleFramesRemaining_ = 0;
    std::uint64_t nextDeadlineMs_ = 0;
    std::uint64_t presentCount_ = 0;
};

}  // namespace quickclip::ui
