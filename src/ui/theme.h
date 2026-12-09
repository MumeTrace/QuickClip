/**
 * @file theme.h
 * @brief QuickClip 主题配色体系、窗口定位策略、壁纸裁剪计算与按需渲染调度模块
 * @details 集中管理：
 *          1. 浅色 / 深色 / 跟随系统 / 高对比度主题调色板与 ImGui 样式同步；
 *          2. 跟随光标（边缘先翻转再夹紧）与屏幕居中定位计算（兼容负坐标多显示器）；
 *          3. 双窗口壁纸等比覆盖（cover）UV 裁剪计算（预览与真实绘制共用）；
 *          4. UTF-8 字素簇安全截断（保护组合附加符与 ZWJ 序列不被拆半）；
 *          5. 事件驱动按需渲染调度器（保证隐藏与静止期无连续 Present）。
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
 * @brief 统一的界面语义配色调色板（同时服务剪贴板主窗口与设置中心）
 */
struct UiThemePalette {
    /** 当前解析后是否为深色外观 */
    bool isDark = false;
    /** 当前是否处于系统高对比度模式 */
    bool isHighContrast = false;

    /** 主窗口基底背景色 */
    ImVec4 mainWindowBg{};
    /** 列表区域底色 */
    ImVec4 listBg{};
    /** 普通卡片背景色 */
    ImVec4 cardBg{};
    /** 选中卡片背景色 */
    ImVec4 cardSelectedBg{};
    /** 卡片默认边框色 */
    ImVec4 cardBorder{};
    /** 品牌高亮蓝（分类标签、选中框、热键标记） */
    ImVec4 brandBlue{};
    /** 品牌高亮蓝悬停底色 */
    ImVec4 brandBlueHoverBg{};
    /** 主正文文字颜色 */
    ImVec4 textPrimary{};
    /** 次要辅助文字颜色 */
    ImVec4 textMuted{};
    /** 置顶徽章背景与文字色 */
    ImVec4 pinBadgeBg{};
    ImVec4 pinBadgeText{};
    /** 危险/失效提示色 */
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

    /** 图标与按钮纯白文字 */
    ImVec4 onAccentText{};
    /** 顶栏齿轮/关闭图标常规颜色 */
    ImVec4 iconColor{};
    /** 图标悬停背景 */
    ImVec4 iconHoverBg{};
    /** 壁纸增强对比遮罩基础色（RGB 取当前主题基底，Alpha 由配置与高对比度共同决定） */
    ImVec4 wallpaperScrimBase{};
    /** Toast 轻提示气泡背景与边框色 */
    ImVec4 toastBg{};
    ImVec4 toastBorder{};
};

/**
 * @brief 窗口定位计算输出的屏幕坐标矩形（物理像素）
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
 * @brief 探测 Windows 系统当前是否处于深色应用主题
 *
 * @return true 系统使用深色应用主题；false 浅色或无法读取时默认浅色
 */
bool DetectSystemDarkTheme() noexcept;

/**
 * @brief 探测 Windows 系统当前是否开启了高对比度辅助功能
 *
 * @return true 系统已开启高对比度模式
 */
bool DetectSystemHighContrast() noexcept;

/**
 * @brief 根据用户主题模式、系统深浅色与高对比度状态解析最终调色板
 *
 * @param mode 用户配置的主题模式（System / Light / Dark）
 * @param systemDark 系统是否为深色主题
 * @param highContrast 系统是否开启高对比度模式
 * @return UiThemePalette 解析后的完整调色板
 */
UiThemePalette ResolveThemePalette(core::ThemeMode mode,
                                   bool systemDark,
                                   bool highContrast) noexcept;

/**
 * @brief 将调色板与当前 DPI 缩放同步应用到 Dear ImGui 全局样式
 *
 * @param palette 当前主题调色板
 * @param dpiScale 当前窗口 DPI 缩放倍率（1.0 = 96 DPI）
 */
void ApplyThemeToImGuiStyle(const UiThemePalette& palette, float dpiScale) noexcept;

/**
 * @brief 计算主窗口在目标显示器工作区内的安全弹出坐标
 * @details 跟随光标模式靠近右/下边缘时先翻转到光标另一侧，再夹紧至工作区内部（避开任务栏并支持负坐标副屏）；
 *          居中模式在目标工作区内居中并夹紧。
 *
 * @param mode 弹出位置策略
 * @param cursorX 光标屏幕 X（物理像素）
 * @param cursorY 光标屏幕 Y（物理像素）
 * @param workLeft 目标显示器工作区左边界
 * @param workTop 目标显示器工作区顶边界
 * @param workRight 目标显示器工作区右边界
 * @param workBottom 目标显示器工作区底边界
 * @param windowWidth 窗口总宽度（物理像素）
 * @param windowHeight 窗口总高度（物理像素）
 * @param cursorOffsetPx 光标偏移距离（物理像素，默认 12）
 * @return PopupWindowPoint 夹紧后的窗口左上角坐标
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
 *
 * @param imageWidth 源图宽度（像素）
 * @param imageHeight 源图高度（像素）
 * @param targetWidth 目标绘制区宽度（逻辑或物理像素，仅取比例）
 * @param targetHeight 目标绘制区高度
 * @param centerX 归一化水平裁剪中心（[0, 1]）
 * @param centerY 归一化垂直裁剪中心（[0, 1]）
 * @param zoom 缩放倍率（[1.0, 4.0]）
 * @return CoverCropUv 裁剪后的纹理 UV 区间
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
 * @details 仅用于 UI 卡片摘要展示，不修改存储层保存的原文。
 *
 * @param utf8Text 待截断的 UTF-8 文本
 * @param maxGraphemes 允许保留的最大字素簇数量
 * @param maxLines 允许保留的最大行数（默认 2 行）
 * @return std::string 截断后的展示文本（超长时附加 "..."）
 */
std::string TruncateUtf8GraphemeSafe(std::string_view utf8Text,
                                     std::size_t maxGraphemes,
                                     std::size_t maxLines = 2U);

/**
 * @brief 按需事件驱动渲染调度状态机
 * @details 统一决策何时执行 NewFrame -> Render -> Present 与何时阻塞等待：
 *          - 隐藏或最小化时不提交帧（调用方阻塞于 GetMessageW）；
 *          - 交换链被遮挡时进入低频探测周期（150ms），不提交重绘；
 *          - 静止且无动画/光标闪烁/Toast 定时需求时返回无限等待超时，避免后台空转。
 */
class RenderScheduler {
public:
    /** 无限等待常量（毫秒） */
    static constexpr std::uint32_t kWaitInfinite = 0xFFFFFFFFU;
    /** 遮挡状态低频探测间隔（毫秒） */
    static constexpr std::uint32_t kOccludedProbeIntervalMs = 150U;
    /** 输入后为确保悬停、AutoResize 布局与弹窗状态收敛而补画的额外帧数 */
    static constexpr std::uint32_t kPostInputSettleFrames = 4U;

    /**
     * @brief 更新窗口可见状态；变为可见时立即请求首帧
     */
    void SetVisible(bool visible) noexcept;

    /**
     * @brief 更新窗口最小化状态；恢复时立即请求首帧
     */
    void SetMinimized(bool minimized) noexcept;

    /**
     * @brief 更新交换链遮挡状态；解除遮挡时请求重绘
     */
    void SetOccluded(bool occluded) noexcept;

    /**
     * @brief 标记数据、DPI、主题或窗口尺寸变更，需要重绘一帧
     */
    void MarkDirty() noexcept;

    /**
     * @brief 标记收到键鼠/IME 输入事件，除本帧外补画收敛帧
     */
    void MarkInputEvent() noexcept;

    /**
     * @brief 登记下一动画或轻提示到期时刻（毫秒单调时钟，0 表示无定时需求）
     */
    void SetNextAnimationDeadlineMs(std::uint64_t deadlineMs) noexcept;

    /**
     * @brief 标记 D3D11 设备丢失（暂停绘制直至重建完成）
     */
    void OnDeviceLost() noexcept;

    /**
     * @brief 标记 D3D11 设备重建恢复并请求首帧重绘
     */
    void OnDeviceRestored() noexcept;

    /**
     * @brief 判断当前时刻是否应当执行一次完整渲染提交
     *
     * @param nowMs 当前单调时钟毫秒值
     * @return true 需要绘制一帧；false 保持静止
     */
    bool ShouldRenderNow(std::uint64_t nowMs) const noexcept;

    /**
     * @brief 在开始单帧渲染前消费当前脏标记（不抹除渲染过程中新产生的脏标记）
     */
    void BeginFrame() noexcept;

    /**
     * @brief 通知本帧已完成 Present，累加帧计数并递减收敛帧
     *
     * @param nowMs 当前单调时钟毫秒值
     */
    void OnFramePresented(std::uint64_t nowMs) noexcept;

    /**
     * @brief 计算本轮空闲等待 Win32 消息的最大超时时间（毫秒）
     *
     * @param nowMs 当前单调时钟毫秒值
     * @return std::uint32_t 超时毫秒数（kWaitInfinite 表示无限期阻塞等待）
     */
    std::uint32_t ComputeWaitTimeoutMs(std::uint64_t nowMs) const noexcept;

    /**
     * @brief 获取累计已提交的帧数（用于低功耗验收统计）
     */
    std::uint64_t PresentCount() const noexcept { return presentCount_; }

    /**
     * @brief 查询是否处于遮挡探测态
     */
    bool IsOccluded() const noexcept { return occluded_; }

    /**
     * @brief 查询是否处于设备丢失态
     */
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
