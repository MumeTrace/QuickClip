/**
 * @file theme.cpp
 * @brief QuickClip 主题配色体系、窗口定位策略、壁纸裁剪计算与按需渲染调度实现
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "ui/theme.h"

#include <algorithm>
#include <cmath>

#ifdef _WIN32
#include <windows.h>
#endif

namespace quickclip::ui {

namespace {

/**
 * @brief 从 UTF-8 字节切片读取下一个 Unicode 码点并推进索引
 */
bool DecodeNextUtf8CodePoint(std::string_view text, std::size_t& pos, std::uint32_t& outCp) noexcept {
    if (pos >= text.size()) {
        return false;
    }
    const unsigned char b0 = static_cast<unsigned char>(text[pos]);
    if (b0 < 0x80U) {
        outCp = b0;
        pos += 1U;
        return true;
    }
    if ((b0 & 0xE0U) == 0xC0U && pos + 1U < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1U]);
        if ((b1 & 0xC0U) == 0x80U) {
            outCp = ((b0 & 0x1FU) << 6U) | (b1 & 0x3FU);
            pos += 2U;
            return true;
        }
    }
    if ((b0 & 0xF0U) == 0xE0U && pos + 2U < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1U]);
        const unsigned char b2 = static_cast<unsigned char>(text[pos + 2U]);
        if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U) {
            outCp = ((b0 & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
            pos += 3U;
            return true;
        }
    }
    if ((b0 & 0xF8U) == 0xF0U && pos + 3U < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[pos + 1U]);
        const unsigned char b2 = static_cast<unsigned char>(text[pos + 2U]);
        const unsigned char b3 = static_cast<unsigned char>(text[pos + 3U]);
        if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U && (b3 & 0xC0U) == 0x80U) {
            outCp = ((b0 & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U) | ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
            pos += 4U;
            return true;
        }
    }
    // 非法字节按单字节推进，防止死循环
    outCp = 0xFFFD;
    pos += 1U;
    return true;
}

/**
 * @brief 判断码点是否应依附于前一个基础字符构成同一字素簇（组合符、变体选择符、肤色修饰符、区域指示符等）
 */
bool IsGraphemeExtender(std::uint32_t cp) noexcept {
    // 组合附加符号（Combining Diacritical Marks / Extended / Supplement / Half Marks）
    if ((cp >= 0x0300U && cp <= 0x036FU) ||
        (cp >= 0x1AB0U && cp <= 0x1AFFU) ||
        (cp >= 0x1DC0U && cp <= 0x1DFFU) ||
        (cp >= 0x20D0U && cp <= 0x20FFU) ||
        (cp >= 0xFE20U && cp <= 0xFE2FU)) {
        return true;
    }
    // 变体选择符（VS1~VS16 及补充变体选择符）
    if ((cp >= 0xFE00U && cp <= 0xFE0FU) || (cp >= 0xE0100U && cp <= 0xE01EFU)) {
        return true;
    }
    // Emoji 肤色修饰符（Fitzpatrick）与标签字符
    if ((cp >= 0x1F3FBU && cp <= 0x1F3FFU) || (cp >= 0xE0020U && cp <= 0xE007FU)) {
        return true;
    }
    // 键帽组合符号
    if (cp == 0x20E3U) {
        return true;
    }
    return false;
}

}  // namespace

bool DetectSystemDarkTheme() noexcept {
#ifdef _WIN32
    DWORD value = 1;
    DWORD dataSize = sizeof(value);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &dataSize);
    if (status == ERROR_SUCCESS) {
        return value == 0;
    }
#endif
    return false;
}

bool DetectSystemHighContrast() noexcept {
#ifdef _WIN32
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(HIGHCONTRASTW);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(HIGHCONTRASTW), &hc, 0) != FALSE) {
        return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    }
#endif
    return false;
}

UiThemePalette ResolveThemePalette(core::ThemeMode mode,
                                   bool systemDark,
                                   bool highContrast) noexcept {
    UiThemePalette p;
    p.isHighContrast = highContrast;
    if (mode == core::ThemeMode::Dark) {
        p.isDark = true;
    } else if (mode == core::ThemeMode::Light) {
        p.isDark = false;
    } else {
        p.isDark = systemDark;
    }

    if (highContrast) {
        // 高对比度模式优先保障文字与边框清晰可辨识
        p.isDark = true;
        p.mainWindowBg = ImVec4(0.02f, 0.02f, 0.02f, 1.00f);
        p.listBg = ImVec4(0.05f, 0.05f, 0.05f, 1.00f);
        p.cardBg = ImVec4(0.08f, 0.08f, 0.08f, 1.00f);
        p.cardSelectedBg = ImVec4(0.00f, 0.20f, 0.45f, 1.00f);
        p.cardBorder = ImVec4(0.95f, 0.95f, 0.95f, 1.00f);
        p.brandBlue = ImVec4(0.35f, 0.80f, 1.00f, 1.00f);
        p.brandBlueHoverBg = ImVec4(0.12f, 0.25f, 0.42f, 1.00f);
        p.textPrimary = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
        p.textMuted = ImVec4(0.88f, 0.88f, 0.20f, 1.00f);
        p.pinBadgeBg = ImVec4(0.00f, 0.38f, 0.32f, 1.00f);
        p.pinBadgeText = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
        p.dangerText = ImVec4(1.00f, 0.45f, 0.45f, 1.00f);
        p.dangerBg = ImVec4(0.32f, 0.04f, 0.04f, 1.00f);
        p.warningText = ImVec4(1.00f, 0.88f, 0.20f, 1.00f);
        p.activeDotColor = ImVec4(0.20f, 1.00f, 0.45f, 1.00f);
        p.focusOutline = ImVec4(1.00f, 0.92f, 0.00f, 1.00f);
        p.unfocusedOutline = ImVec4(0.75f, 0.75f, 0.75f, 1.00f);

        p.settingsPageBg = ImVec4(0.02f, 0.02f, 0.02f, 1.00f);
        p.settingsCardBg = ImVec4(0.07f, 0.07f, 0.07f, 1.00f);
        p.settingsCardBorder = ImVec4(0.95f, 0.95f, 0.95f, 1.00f);
        p.settingsInputBorder = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
        p.settingsNavActiveBg = ImVec4(0.00f, 0.35f, 0.65f, 1.00f);
        p.settingsNavActiveText = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
        p.settingsPrimaryBtnBg = ImVec4(0.00f, 0.42f, 0.36f, 1.00f);
        p.settingsPrimaryBtnHover = ImVec4(0.00f, 0.55f, 0.48f, 1.00f);
        p.settingsPrimaryBtnActive = ImVec4(0.00f, 0.30f, 0.25f, 1.00f);
        p.settingsOutputAccent = ImVec4(0.45f, 1.00f, 0.82f, 1.00f);

        p.onAccentText = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
        p.iconColor = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
        p.iconHoverBg = ImVec4(0.22f, 0.22f, 0.22f, 1.00f);
        p.wallpaperScrimBase = ImVec4(0.00f, 0.00f, 0.00f, 1.00f);
        p.toastBg = ImVec4(0.06f, 0.06f, 0.06f, 0.98f);
        p.toastBorder = ImVec4(1.00f, 0.92f, 0.00f, 1.00f);
        return p;
    }

    if (p.isDark) {
        p.mainWindowBg = ImVec4(0.098f, 0.114f, 0.141f, 1.00f);       // #191D24
        p.listBg = ImVec4(0.075f, 0.090f, 0.114f, 1.00f);             // #13171D
        p.cardBg = ImVec4(0.129f, 0.153f, 0.188f, 1.00f);             // #212730
        p.cardSelectedBg = ImVec4(0.145f, 0.220f, 0.345f, 1.00f);     // #253858
        p.cardBorder = ImVec4(0.220f, 0.259f, 0.314f, 1.00f);         // #384250
        p.brandBlue = ImVec4(0.329f, 0.565f, 1.000f, 1.00f);          // #5490FF
        p.brandBlueHoverBg = ImVec4(0.165f, 0.227f, 0.337f, 1.00f);
        p.textPrimary = ImVec4(0.918f, 0.937f, 0.961f, 1.00f);        // #EAEFF5
        p.textMuted = ImVec4(0.616f, 0.675f, 0.745f, 1.00f);          // #9DACBE
        p.pinBadgeBg = ImVec4(0.106f, 0.278f, 0.255f, 1.00f);         // #1B4741
        p.pinBadgeText = ImVec4(0.569f, 0.918f, 0.859f, 1.00f);       // #91EADB
        p.dangerText = ImVec4(0.961f, 0.486f, 0.506f, 1.00f);         // #F57C81
        p.dangerBg = ImVec4(0.278f, 0.125f, 0.141f, 1.00f);
        p.warningText = ImVec4(0.980f, 0.745f, 0.314f, 1.00f);        // #FABE50
        p.activeDotColor = ImVec4(0.220f, 0.800f, 0.640f, 1.00f);
        p.focusOutline = ImVec4(0.329f, 0.565f, 1.000f, 1.00f);
        p.unfocusedOutline = ImVec4(0.240f, 0.275f, 0.330f, 1.00f);

        p.settingsPageBg = ImVec4(0.086f, 0.106f, 0.133f, 1.00f);     // #161B22
        p.settingsCardBg = ImVec4(0.125f, 0.153f, 0.188f, 1.00f);     // #202730
        p.settingsCardBorder = ImVec4(0.220f, 0.267f, 0.318f, 1.00f);
        p.settingsInputBorder = ImVec4(0.310f, 0.373f, 0.435f, 1.00f);
        p.settingsNavActiveBg = ImVec4(0.110f, 0.286f, 0.263f, 1.00f);
        p.settingsNavActiveText = ImVec4(0.620f, 0.933f, 0.882f, 1.00f);
        p.settingsPrimaryBtnBg = ImVec4(0.114f, 0.486f, 0.439f, 1.00f);
        p.settingsPrimaryBtnHover = ImVec4(0.145f, 0.565f, 0.510f, 1.00f);
        p.settingsPrimaryBtnActive = ImVec4(0.090f, 0.400f, 0.360f, 1.00f);
        p.settingsOutputAccent = ImVec4(0.510f, 0.890f, 0.827f, 1.00f);

        p.onAccentText = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
        p.iconColor = ImVec4(0.863f, 0.894f, 0.933f, 1.00f);
        p.iconHoverBg = ImVec4(0.200f, 0.240f, 0.300f, 1.00f);
        p.wallpaperScrimBase = ImVec4(0.075f, 0.090f, 0.114f, 1.00f);
        p.toastBg = ImVec4(0.145f, 0.180f, 0.224f, 0.96f);
        p.toastBorder = ImVec4(0.329f, 0.565f, 1.000f, 0.90f);
        return p;
    }

    // 默认浅色主题（蓝绿高亮体系）
    p.mainWindowBg = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);           // #FFFFFF
    p.listBg = ImVec4(0.969f, 0.976f, 0.988f, 1.00f);                 // #F7F9FC
    p.cardBg = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);                 // #FFFFFF
    p.cardSelectedBg = ImVec4(0.933f, 0.961f, 1.000f, 1.00f);         // #EEF5FF
    p.cardBorder = ImVec4(0.875f, 0.902f, 0.933f, 1.00f);             // #DFE6EE
    p.brandBlue = ImVec4(0.149f, 0.435f, 1.000f, 1.00f);              // #266FFF
    p.brandBlueHoverBg = ImVec4(0.925f, 0.957f, 1.000f, 1.00f);
    p.textPrimary = ImVec4(0.118f, 0.184f, 0.251f, 1.00f);            // #1E2F40
    p.textMuted = ImVec4(0.420f, 0.478f, 0.541f, 1.00f);              // #6B7A8A
    p.pinBadgeBg = ImVec4(0.839f, 0.929f, 0.914f, 1.00f);             // #D6EDE9
    p.pinBadgeText = ImVec4(0.027f, 0.345f, 0.306f, 1.00f);           // #07584E
    p.dangerText = ImVec4(0.569f, 0.184f, 0.208f, 1.00f);             // #912F35
    p.dangerBg = ImVec4(0.992f, 0.925f, 0.925f, 1.00f);
    p.warningText = ImVec4(0.750f, 0.350f, 0.050f, 1.00f);
    p.activeDotColor = ImVec4(0.078f, 0.396f, 0.357f, 1.00f);
    p.focusOutline = ImVec4(0.149f, 0.435f, 1.000f, 0.85f);
    p.unfocusedOutline = ImVec4(0.800f, 0.840f, 0.880f, 1.00f);

    p.settingsPageBg = ImVec4(0.957f, 0.969f, 0.980f, 1.00f);         // #F4F7FA
    p.settingsCardBg = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);         // #FFFFFF
    p.settingsCardBorder = ImVec4(0.863f, 0.894f, 0.906f, 1.00f);     // #DCE4E7
    p.settingsInputBorder = ImVec4(0.667f, 0.737f, 0.769f, 1.00f);    // #AABCC4
    p.settingsNavActiveBg = ImVec4(0.839f, 0.929f, 0.914f, 1.00f);    // #D6EDE9
    p.settingsNavActiveText = ImVec4(0.027f, 0.345f, 0.306f, 1.00f);  // #07584E
    p.settingsPrimaryBtnBg = ImVec4(0.078f, 0.396f, 0.357f, 1.00f);   // #14655B
    p.settingsPrimaryBtnHover = ImVec4(0.059f, 0.329f, 0.298f, 1.00f);
    p.settingsPrimaryBtnActive = ImVec4(0.043f, 0.267f, 0.239f, 1.00f);
    p.settingsOutputAccent = ImVec4(0.094f, 0.369f, 0.333f, 1.00f);   // #185E55

    p.onAccentText = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
    p.iconColor = ImVec4(0.090f, 0.110f, 0.140f, 1.00f);
    p.iconHoverBg = ImVec4(0.933f, 0.953f, 0.980f, 1.00f);
    p.wallpaperScrimBase = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
    p.toastBg = ImVec4(0.980f, 0.992f, 1.000f, 0.96f);
    p.toastBorder = ImVec4(0.149f, 0.435f, 1.000f, 0.65f);
    return p;
}

void ApplyThemeToImGuiStyle(const UiThemePalette& palette, float dpiScale) noexcept {
    if (palette.isDark) {
        ImGui::StyleColorsDark();
    } else {
        ImGui::StyleColorsLight();
    }

    ImGuiStyle freshStyle;
    if (palette.isDark) {
        ImGui::StyleColorsDark(&freshStyle);
    } else {
        ImGui::StyleColorsLight(&freshStyle);
    }

    freshStyle.WindowPadding = ImVec2(10.0f, 10.0f);
    freshStyle.FramePadding = ImVec2(10.0f, 6.0f);
    freshStyle.CellPadding = ImVec2(6.0f, 4.0f);
    freshStyle.ItemSpacing = ImVec2(8.0f, 8.0f);
    freshStyle.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    freshStyle.ScrollbarSize = 7.0f;
    freshStyle.WindowBorderSize = 0.0f;
    freshStyle.ChildBorderSize = 1.0f;
    freshStyle.PopupBorderSize = 1.0f;
    freshStyle.FrameBorderSize = 1.0f;

    freshStyle.WindowRounding = 0.0f;
    freshStyle.ChildRounding = 8.0f;
    freshStyle.FrameRounding = 6.0f;
    freshStyle.PopupRounding = 10.0f;
    freshStyle.ScrollbarRounding = 4.0f;
    freshStyle.GrabRounding = 4.0f;

    const float clampedScale = std::clamp(dpiScale, 1.0f, 3.0f);
    if (clampedScale > 1.001f) {
        freshStyle.ScaleAllSizes(clampedScale);
    }

    ImVec4* colors = freshStyle.Colors;
    colors[ImGuiCol_Text] = palette.textPrimary;
    colors[ImGuiCol_TextDisabled] = palette.textMuted;
    colors[ImGuiCol_WindowBg] = palette.mainWindowBg;
    colors[ImGuiCol_ChildBg] = palette.cardBg;
    colors[ImGuiCol_PopupBg] = palette.settingsCardBg;
    colors[ImGuiCol_Border] = palette.settingsCardBorder;
    colors[ImGuiCol_FrameBg] = palette.cardBg;
    colors[ImGuiCol_FrameBgHovered] = palette.brandBlueHoverBg;
    colors[ImGuiCol_FrameBgActive] = palette.cardSelectedBg;
    colors[ImGuiCol_Button] = palette.cardBg;
    colors[ImGuiCol_ButtonHovered] = palette.brandBlueHoverBg;
    colors[ImGuiCol_ButtonActive] = palette.cardSelectedBg;
    colors[ImGuiCol_Header] = palette.cardSelectedBg;
    colors[ImGuiCol_HeaderHovered] = palette.brandBlueHoverBg;
    colors[ImGuiCol_HeaderActive] = palette.cardSelectedBg;
    colors[ImGuiCol_CheckMark] = palette.settingsPrimaryBtnBg;
    colors[ImGuiCol_SliderGrab] = palette.settingsPrimaryBtnBg;
    colors[ImGuiCol_SliderGrabActive] = palette.settingsPrimaryBtnHover;
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_ScrollbarGrab] = palette.isDark ? ImVec4(0.32f, 0.36f, 0.42f, 1.00f)
                                                    : ImVec4(0.82f, 0.85f, 0.88f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabHovered] = palette.isDark ? ImVec4(0.45f, 0.50f, 0.58f, 1.00f)
                                                           : ImVec4(0.68f, 0.72f, 0.77f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabActive] = palette.brandBlue;
    colors[ImGuiCol_Separator] = palette.settingsCardBorder;
    colors[ImGuiCol_ModalWindowDimBg] = palette.isDark ? ImVec4(0.02f, 0.03f, 0.05f, 0.62f)
                                                       : ImVec4(0.063f, 0.161f, 0.216f, 0.40f);

    ImGui::GetStyle() = freshStyle;
}

PopupWindowPoint ComputePopupWindowPosition(core::WindowPositionMode mode,
                                            int cursorX,
                                            int cursorY,
                                            int workLeft,
                                            int workTop,
                                            int workRight,
                                            int workBottom,
                                            int windowWidth,
                                            int windowHeight,
                                            int cursorOffsetPx) noexcept {
    const int workW = std::max(1, workRight - workLeft);
    const int workH = std::max(1, workBottom - workTop);
    const int effW = std::clamp(windowWidth, 1, workW);
    const int effH = std::clamp(windowHeight, 1, workH);

    int x = workLeft;
    int y = workTop;

    if (mode == core::WindowPositionMode::ScreenCenter) {
        x = workLeft + (workW - effW) / 2;
        y = workTop + (workH - effH) / 2;
    } else {
        // 优先放在光标右下方；超出工作区边界时先翻转到光标左/上方，再夹紧
        x = cursorX + cursorOffsetPx;
        y = cursorY + cursorOffsetPx;

        if (x + effW > workRight) {
            x = cursorX - effW - cursorOffsetPx;
        }
        if (y + effH > workBottom) {
            y = cursorY - effH - cursorOffsetPx;
        }
    }

    const int maxX = workRight - effW;
    const int maxY = workBottom - effH;
    x = std::clamp(x, workLeft, std::max(workLeft, maxX));
    y = std::clamp(y, workTop, std::max(workTop, maxY));

    return PopupWindowPoint{x, y};
}

CoverCropUv ComputeCoverCropUv(std::uint32_t imageWidth,
                               std::uint32_t imageHeight,
                               float targetWidth,
                               float targetHeight,
                               float centerX,
                               float centerY,
                               float zoom) noexcept {
    CoverCropUv uv;
    if (imageWidth == 0U || imageHeight == 0U || targetWidth <= 0.5f || targetHeight <= 0.5f) {
        return uv;
    }

    const float imgAspect = static_cast<float>(imageWidth) / static_cast<float>(imageHeight);
    const float dstAspect = targetWidth / targetHeight;

    // 等比覆盖（cover）：先截取与目标画幅等比的最大子区域，不做拉伸
    float baseVisW = 1.0f;
    float baseVisH = 1.0f;
    if (imgAspect > dstAspect) {
        baseVisW = dstAspect / imgAspect;
        baseVisH = 1.0f;
    } else {
        baseVisW = 1.0f;
        baseVisH = imgAspect / dstAspect;
    }

    const float clampedZoom = std::clamp(zoom, 1.0f, 4.0f);
    const float visW = std::clamp(baseVisW / clampedZoom, 0.01f, 1.0f);
    const float visH = std::clamp(baseVisH / clampedZoom, 0.01f, 1.0f);

    const float cx = std::clamp(centerX, 0.0f, 1.0f);
    const float cy = std::clamp(centerY, 0.0f, 1.0f);

    float u0 = cx - visW * 0.5f;
    float v0 = cy - visH * 0.5f;

    // 限制在 [0, 1] 图片边界内，防止露白边
    u0 = std::clamp(u0, 0.0f, 1.0f - visW);
    v0 = std::clamp(v0, 0.0f, 1.0f - visH);

    uv.u0 = u0;
    uv.v0 = v0;
    uv.u1 = std::min(1.0f, u0 + visW);
    uv.v1 = std::min(1.0f, v0 + visH);
    return uv;
}

std::string TruncateUtf8GraphemeSafe(std::string_view utf8Text,
                                     std::size_t maxGraphemes,
                                     std::size_t maxLines) {
    if (utf8Text.empty() || maxGraphemes == 0U || maxLines == 0U) {
        return {};
    }

    std::size_t pos = 0;
    std::size_t graphemeCount = 0;
    std::size_t lineCount = 1U;
    std::size_t lastSafeByteEnd = 0;
    bool truncated = false;
    bool prevWasZwj = false;
    bool inRegionalPair = false;

    while (pos < utf8Text.size()) {
        const std::size_t cpStart = pos;
        std::uint32_t cp = 0;
        if (!DecodeNextUtf8CodePoint(utf8Text, pos, cp)) {
            break;
        }

        // 处理换行与最大行数限制
        if (cp == '\n') {
            if (lineCount >= maxLines) {
                truncated = true;
                break;
            }
            ++lineCount;
            prevWasZwj = false;
            inRegionalPair = false;
            lastSafeByteEnd = pos;
            continue;
        }
        if (cp == '\r') {
            lastSafeByteEnd = pos;
            continue;
        }

        // ZWJ（U+200D）及其后紧跟的码点合并进当前字素簇
        if (cp == 0x200DU) {
            prevWasZwj = true;
            inRegionalPair = false;
            lastSafeByteEnd = pos;
            continue;
        }

        const bool isRegionalIndicator = (cp >= 0x1F1E6U && cp <= 0x1F1FFU);
        bool joinsCurrentCluster = false;
        if (prevWasZwj) {
            joinsCurrentCluster = true;
            prevWasZwj = false;
            inRegionalPair = false;
        } else if (IsGraphemeExtender(cp)) {
            joinsCurrentCluster = true;
        } else if (isRegionalIndicator && inRegionalPair) {
            // 两个区域指示符组成一面国旗 Emoji，作为一个字素簇
            joinsCurrentCluster = true;
            inRegionalPair = false;
        } else {
            inRegionalPair = isRegionalIndicator;
        }

        if (!joinsCurrentCluster) {
            if (graphemeCount >= maxGraphemes) {
                truncated = true;
                pos = cpStart;
                break;
            }
            ++graphemeCount;
        }
        lastSafeByteEnd = pos;
    }

    if (!truncated) {
        return std::string(utf8Text);
    }

    std::string out(utf8Text.substr(0, lastSafeByteEnd));
    while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' ')) {
        out.pop_back();
    }
    out.append("...");
    return out;
}

void RenderScheduler::SetVisible(bool visible) noexcept {
    if (visible_ != visible) {
        visible_ = visible;
        if (visible_) {
            dirty_ = true;
            settleFramesRemaining_ = kPostInputSettleFrames;
        } else {
            settleFramesRemaining_ = 0;
            occluded_ = false;
        }
    }
}

void RenderScheduler::SetMinimized(bool minimized) noexcept {
    if (minimized_ != minimized) {
        minimized_ = minimized;
        if (!minimized_ && visible_) {
            dirty_ = true;
            settleFramesRemaining_ = 1U;
        }
    }
}

void RenderScheduler::SetOccluded(bool occluded) noexcept {
    if (occluded_ != occluded) {
        occluded_ = occluded;
        if (!occluded_ && visible_ && !minimized_) {
            dirty_ = true;
        }
    }
}

void RenderScheduler::MarkDirty() noexcept {
    dirty_ = true;
}

void RenderScheduler::MarkInputEvent() noexcept {
    dirty_ = true;
    settleFramesRemaining_ = std::max(settleFramesRemaining_, kPostInputSettleFrames);
}

void RenderScheduler::SetNextAnimationDeadlineMs(std::uint64_t deadlineMs) noexcept {
    nextDeadlineMs_ = deadlineMs;
}

void RenderScheduler::OnDeviceLost() noexcept {
    deviceLost_ = true;
}

void RenderScheduler::OnDeviceRestored() noexcept {
    deviceLost_ = false;
    occluded_ = false;
    if (visible_ && !minimized_) {
        dirty_ = true;
        settleFramesRemaining_ = 1U;
    }
}

bool RenderScheduler::ShouldRenderNow(std::uint64_t nowMs) const noexcept {
    if (!visible_ || minimized_ || occluded_ || deviceLost_) {
        return false;
    }
    if (dirty_ || settleFramesRemaining_ > 0U) {
        return true;
    }
    if (nextDeadlineMs_ != 0U && nowMs >= nextDeadlineMs_) {
        return true;
    }
    return false;
}

void RenderScheduler::BeginFrame() noexcept {
    dirty_ = false;
}

void RenderScheduler::OnFramePresented(std::uint64_t nowMs) noexcept {
    ++presentCount_;
    if (settleFramesRemaining_ > 0U) {
        --settleFramesRemaining_;
    }
    if (nextDeadlineMs_ != 0U && nowMs >= nextDeadlineMs_) {
        nextDeadlineMs_ = 0U;
    }
}

std::uint32_t RenderScheduler::ComputeWaitTimeoutMs(std::uint64_t nowMs) const noexcept {
    if (!visible_ || minimized_) {
        return kWaitInfinite;
    }
    if (occluded_ || deviceLost_) {
        return kOccludedProbeIntervalMs;
    }
    if (dirty_ || settleFramesRemaining_ > 0U) {
        return 0U;
    }
    if (nextDeadlineMs_ != 0U) {
        if (nowMs >= nextDeadlineMs_) {
            return 0U;
        }
        const std::uint64_t remaining = nextDeadlineMs_ - nowMs;
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(remaining, 60000ULL));
    }
    return kWaitInfinite;
}

}  // namespace quickclip::ui
