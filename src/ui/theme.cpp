/**
 * @file theme.cpp
 * @brief QuickClip Material Design 3 主题体系、玻璃拟态绘制、窗口定位、壁纸裁剪与按需渲染调度实现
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
    outCp = 0xFFFD;
    pos += 1U;
    return true;
}

bool IsGraphemeExtender(std::uint32_t cp) noexcept {
    if ((cp >= 0x0300U && cp <= 0x036FU) ||
        (cp >= 0x1AB0U && cp <= 0x1AFFU) ||
        (cp >= 0x1DC0U && cp <= 0x1DFFU) ||
        (cp >= 0x20D0U && cp <= 0x20FFU) ||
        (cp >= 0xFE20U && cp <= 0xFE2FU)) {
        return true;
    }
    if ((cp >= 0xFE00U && cp <= 0xFE0FU) || (cp >= 0xE0100U && cp <= 0xE01EFU)) {
        return true;
    }
    if ((cp >= 0x1F3FBU && cp <= 0x1F3FFU) || (cp >= 0xE0020U && cp <= 0xE007FU)) {
        return true;
    }
    if (cp == 0x20E3U) {
        return true;
    }
    return false;
}

}  // namespace

float EaseM3EmphasizedDecelerate(float t) noexcept {
    const float clamped = std::clamp(t, 0.0f, 1.0f);
    // 逼近 Material Design 3 Emphasized Decelerate（起步迅捷、落位柔和）
    const float inv = 1.0f - clamped;
    return 1.0f - inv * inv * inv * inv;
}

void TransitionAnimator::Start(std::uint64_t nowUs, std::uint64_t durationMs, float direction) noexcept {
    armed_ = false;
    active_ = (durationMs > 0ULL);
    startUs_ = nowUs;
    durationUs_ = std::max<std::uint64_t>(1000ULL, durationMs * 1000ULL);
    direction_ = direction;
}

void TransitionAnimator::ArmOnNextFrame(std::uint64_t durationMs, float direction) noexcept {
    armed_ = (durationMs > 0ULL);
    active_ = false;
    startUs_ = 0;
    durationUs_ = std::max<std::uint64_t>(1000ULL, durationMs * 1000ULL);
    direction_ = direction;
}

float TransitionAnimator::Evaluate(std::uint64_t nowUs, bool& inOutHasActiveAnimation) noexcept {
    if (armed_) {
        armed_ = false;
        active_ = true;
        startUs_ = nowUs;
        inOutHasActiveAnimation = true;
        return 0.0f;
    }
    if (!active_) {
        return 1.0f;
    }
    if (nowUs <= startUs_) {
        inOutHasActiveAnimation = true;
        return 0.0f;
    }
    const std::uint64_t elapsed = nowUs - startUs_;
    if (elapsed >= durationUs_) {
        active_ = false;
        return 1.0f;
    }
    inOutHasActiveAnimation = true;
    const float linear = static_cast<float>(elapsed) / static_cast<float>(durationUs_);
    return EaseM3EmphasizedDecelerate(linear);
}

float SmoothFloat::Step(float newTarget,
                        float dtSec,
                        float speed,
                        float epsilon,
                        bool& inOutHasActiveAnimation) noexcept {
    target = newTarget;
    if (!initialized) {
        current = newTarget;
        initialized = true;
        return current;
    }
    const float diff = target - current;
    if (std::fabs(diff) <= epsilon) {
        current = target;
        return current;
    }
    const float clampedDt = std::clamp(dtSec, 0.001f, 0.050f);
    const float alpha = 1.0f - std::exp(-speed * clampedDt);
    current += diff * alpha;
    if (std::fabs(target - current) <= epsilon) {
        current = target;
    } else {
        inOutHasActiveAnimation = true;
    }
    return current;
}

void RippleState::Trigger(const ImVec2& screenPos,
                          float radius,
                          std::uint64_t nowUs,
                          std::uint64_t durationMs) noexcept {
    active = true;
    originScreen = screenPos;
    maxRadius = std::max(18.0f, radius);
    startUs = nowUs;
    durationUs = std::max<std::uint64_t>(80000ULL, durationMs * 1000ULL);
}

void RippleState::DrawAndAdvance(ImDrawList* drawList,
                                 const ImVec2& clipMin,
                                 const ImVec2& clipMax,
                                 const ImVec4& rippleColor,
                                 std::uint64_t nowUs,
                                 bool& inOutHasActiveAnimation) noexcept {
    if (!active || drawList == nullptr) {
        return;
    }
    const std::uint64_t elapsed = (nowUs > startUs) ? (nowUs - startUs) : 0ULL;
    if (elapsed >= durationUs) {
        active = false;
        return;
    }

    const float t = static_cast<float>(elapsed) / static_cast<float>(durationUs);
    const float eased = EaseM3EmphasizedDecelerate(t);
    const float radius = maxRadius * (0.20f + 0.80f * eased);
    ImVec4 col = rippleColor;
    col.w *= (1.0f - t) * (1.0f - 0.3f * t);

    drawList->PushClipRect(clipMin, clipMax, true);
    drawList->AddCircleFilled(originScreen, radius, ImGui::ColorConvertFloat4ToU32(col), 32);
    drawList->PopClipRect();

    inOutHasActiveAnimation = true;
}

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
        p.isDark = true;
        p.mainWindowBg = ImVec4(0.02f, 0.02f, 0.02f, 1.00f);
        p.listBg = ImVec4(0.05f, 0.05f, 0.05f, 1.00f);
        p.cardBg = ImVec4(0.08f, 0.08f, 0.08f, 1.00f);
        p.cardSelectedBg = ImVec4(0.00f, 0.22f, 0.48f, 1.00f);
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
        p.glassSurfaceTint = ImVec4(0.05f, 0.05f, 0.05f, 0.92f);
        p.glassRimHighlight = ImVec4(1.00f, 1.00f, 1.00f, 0.95f);
        p.glassShadowColor = ImVec4(0.00f, 0.00f, 0.00f, 0.40f);
        p.tooltipGlassBg = ImVec4(0.04f, 0.04f, 0.04f, 0.98f);
        p.tooltipGlassBorder = ImVec4(1.00f, 0.92f, 0.00f, 1.00f);
        p.tooltipKbdBg = ImVec4(0.18f, 0.18f, 0.18f, 1.00f);
        p.tooltipKbdText = ImVec4(1.00f, 0.95f, 0.35f, 1.00f);
        p.rippleColor = ImVec4(1.00f, 1.00f, 0.40f, 0.26f);
        p.toastBg = ImVec4(0.06f, 0.06f, 0.06f, 0.98f);
        p.toastBorder = ImVec4(1.00f, 0.92f, 0.00f, 1.00f);
        return p;
    }

    if (p.isDark) {
        // Material Design 3 Dark Tonal Surfaces + Frosted Glass
        p.mainWindowBg = ImVec4(0.067f, 0.082f, 0.114f, 1.00f);       // #11151D
        p.listBg = ImVec4(0.094f, 0.114f, 0.157f, 1.00f);             // #181D28
        p.cardBg = ImVec4(0.125f, 0.153f, 0.208f, 1.00f);             // #202735
        p.cardSelectedBg = ImVec4(0.145f, 0.239f, 0.420f, 1.00f);     // #253D6B M3 Primary Container
        p.cardBorder = ImVec4(0.243f, 0.290f, 0.376f, 0.72f);         // #3E4A60
        p.brandBlue = ImVec4(0.561f, 0.706f, 1.000f, 1.00f);          // #8FB4FF M3 Dark Primary
        p.brandBlueHoverBg = ImVec4(0.184f, 0.247f, 0.369f, 0.90f);
        p.textPrimary = ImVec4(0.910f, 0.933f, 0.976f, 1.00f);        // #E8EEF9
        p.textMuted = ImVec4(0.667f, 0.722f, 0.808f, 1.00f);          // #AAB8CE
        p.pinBadgeBg = ImVec4(0.110f, 0.298f, 0.275f, 1.00f);         // #1C4C46
        p.pinBadgeText = ImVec4(0.616f, 0.929f, 0.875f, 1.00f);       // #9DEDDF
        p.dangerText = ImVec4(1.000f, 0.561f, 0.588f, 1.00f);         // #FF8F96
        p.dangerBg = ImVec4(0.329f, 0.133f, 0.157f, 0.90f);
        p.warningText = ImVec4(1.000f, 0.773f, 0.365f, 1.00f);
        p.activeDotColor = ImVec4(0.298f, 0.859f, 0.698f, 1.00f);
        p.focusOutline = ImVec4(0.561f, 0.706f, 1.000f, 0.72f);
        p.unfocusedOutline = ImVec4(0.280f, 0.330f, 0.420f, 0.55f);

        p.settingsPageBg = ImVec4(0.067f, 0.086f, 0.118f, 1.00f);     // #11161E
        p.settingsCardBg = ImVec4(0.122f, 0.153f, 0.204f, 1.00f);     // #1F2734
        p.settingsCardBorder = ImVec4(0.247f, 0.298f, 0.380f, 0.72f);
        p.settingsInputBorder = ImVec4(0.345f, 0.412f, 0.506f, 0.85f);
        p.settingsNavActiveBg = ImVec4(0.145f, 0.251f, 0.431f, 0.92f);
        p.settingsNavActiveText = ImVec4(0.847f, 0.906f, 1.000f, 1.00f);
        p.settingsPrimaryBtnBg = ImVec4(0.259f, 0.482f, 0.941f, 1.00f);
        p.settingsPrimaryBtnHover = ImVec4(0.345f, 0.561f, 0.980f, 1.00f);
        p.settingsPrimaryBtnActive = ImVec4(0.200f, 0.400f, 0.850f, 1.00f);
        p.settingsOutputAccent = ImVec4(0.569f, 0.910f, 0.851f, 1.00f);

        p.onAccentText = ImVec4(0.043f, 0.082f, 0.165f, 1.00f);
        p.iconColor = ImVec4(0.875f, 0.910f, 0.969f, 1.00f);
        p.iconHoverBg = ImVec4(0.212f, 0.263f, 0.353f, 0.85f);
        p.wallpaperScrimBase = ImVec4(0.055f, 0.071f, 0.102f, 1.00f);
        p.glassSurfaceTint = ImVec4(0.114f, 0.141f, 0.192f, 0.72f);
        p.glassRimHighlight = ImVec4(0.820f, 0.886f, 1.000f, 0.26f);
        p.glassShadowColor = ImVec4(0.000f, 0.000f, 0.000f, 0.28f);
        p.tooltipGlassBg = ImVec4(0.102f, 0.129f, 0.180f, 0.92f);
        p.tooltipGlassBorder = ImVec4(0.561f, 0.706f, 1.000f, 0.42f);
        p.tooltipKbdBg = ImVec4(0.200f, 0.255f, 0.353f, 0.95f);
        p.tooltipKbdText = ImVec4(0.847f, 0.914f, 1.000f, 1.00f);
        p.rippleColor = ImVec4(0.561f, 0.706f, 1.000f, 0.28f);
        p.toastBg = ImVec4(0.129f, 0.169f, 0.231f, 0.92f);
        p.toastBorder = ImVec4(0.561f, 0.706f, 1.000f, 0.65f);
        return p;
    }

    // Material Design 3 Light Tonal Surfaces + Frosted Glass
    p.mainWindowBg = ImVec4(0.961f, 0.973f, 0.996f, 1.00f);           // #F5F8FE M3 Surface
    p.listBg = ImVec4(0.925f, 0.945f, 0.984f, 1.00f);                 // #ECF1FB Surface Container Low
    p.cardBg = ImVec4(0.992f, 0.996f, 1.000f, 1.00f);                 // #FDFEFF Surface Container Lowest
    p.cardSelectedBg = ImVec4(0.863f, 0.910f, 1.000f, 1.00f);         // #DCE8FF Primary Container
    p.cardBorder = ImVec4(0.808f, 0.851f, 0.918f, 0.85f);             // #CED9EA Outline Variant
    p.brandBlue = ImVec4(0.184f, 0.388f, 0.922f, 1.00f);              // #2F63EB M3 Primary
    p.brandBlueHoverBg = ImVec4(0.902f, 0.937f, 1.000f, 0.92f);
    p.textPrimary = ImVec4(0.098f, 0.133f, 0.204f, 1.00f);            // #192234 M3 On Surface
    p.textMuted = ImVec4(0.365f, 0.424f, 0.514f, 1.00f);              // #5D6C83 On Surface Variant
    p.pinBadgeBg = ImVec4(0.816f, 0.933f, 0.910f, 1.00f);             // #D0EEE8 Secondary Container
    p.pinBadgeText = ImVec4(0.031f, 0.345f, 0.302f, 1.00f);           // #08584D On Secondary Container
    p.dangerText = ImVec4(0.722f, 0.173f, 0.216f, 1.00f);             // #B82C37 M3 Error
    p.dangerBg = ImVec4(1.000f, 0.914f, 0.922f, 0.94f);               // #FFE9EB Error Container
    p.warningText = ImVec4(0.749f, 0.369f, 0.047f, 1.00f);
    p.activeDotColor = ImVec4(0.067f, 0.467f, 0.400f, 1.00f);
    p.focusOutline = ImVec4(0.184f, 0.388f, 0.922f, 0.62f);
    p.unfocusedOutline = ImVec4(0.760f, 0.810f, 0.880f, 0.70f);

    p.settingsPageBg = ImVec4(0.949f, 0.965f, 0.992f, 1.00f);         // #F2F6FD
    p.settingsCardBg = ImVec4(0.992f, 0.996f, 1.000f, 1.00f);         // #FDFEFF
    p.settingsCardBorder = ImVec4(0.816f, 0.859f, 0.922f, 0.82f);
    p.settingsInputBorder = ImVec4(0.678f, 0.745f, 0.835f, 0.90f);
    p.settingsNavActiveBg = ImVec4(0.843f, 0.898f, 1.000f, 0.95f);    // #D7E5FF M3 Nav Pill
    p.settingsNavActiveText = ImVec4(0.082f, 0.227f, 0.620f, 1.00f);  // #153A9E
    p.settingsPrimaryBtnBg = ImVec4(0.184f, 0.388f, 0.922f, 1.00f);   // #2F63EB
    p.settingsPrimaryBtnHover = ImVec4(0.141f, 0.329f, 0.847f, 1.00f);
    p.settingsPrimaryBtnActive = ImVec4(0.106f, 0.275f, 0.753f, 1.00f);
    p.settingsOutputAccent = ImVec4(0.067f, 0.420f, 0.365f, 1.00f);

    p.onAccentText = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
    p.iconColor = ImVec4(0.165f, 0.216f, 0.306f, 1.00f);
    p.iconHoverBg = ImVec4(0.886f, 0.925f, 0.992f, 0.90f);
    p.wallpaperScrimBase = ImVec4(0.969f, 0.980f, 1.000f, 1.00f);
    p.glassSurfaceTint = ImVec4(0.988f, 0.992f, 1.000f, 0.72f);
    p.glassRimHighlight = ImVec4(1.000f, 1.000f, 1.000f, 0.78f);
    p.glassShadowColor = ImVec4(0.082f, 0.145f, 0.290f, 0.10f);
    p.tooltipGlassBg = ImVec4(0.122f, 0.157f, 0.227f, 0.92f);         // M3 Inverse Surface Tooltip
    p.tooltipGlassBorder = ImVec4(1.000f, 1.000f, 1.000f, 0.22f);
    p.tooltipKbdBg = ImVec4(1.000f, 1.000f, 1.000f, 0.16f);
    p.tooltipKbdText = ImVec4(0.945f, 0.969f, 1.000f, 1.00f);
    p.rippleColor = ImVec4(0.184f, 0.388f, 0.922f, 0.22f);
    p.toastBg = ImVec4(0.984f, 0.992f, 1.000f, 0.94f);
    p.toastBorder = ImVec4(0.184f, 0.388f, 0.922f, 0.55f);
    return p;
}

void ApplyThemeToImGuiStyle(const UiThemePalette& palette, float dpiScale) noexcept {
    ImGuiStyle freshStyle;
    if (palette.isDark) {
        ImGui::StyleColorsDark(&freshStyle);
    } else {
        ImGui::StyleColorsLight(&freshStyle);
    }

    // Material Design 3 柔和间距与大圆角几何（Tooltip 与弹窗自动继承 10px 圆角）
    freshStyle.WindowPadding = ImVec2(10.0f, 10.0f);
    freshStyle.FramePadding = ImVec2(12.0f, 7.0f);
    freshStyle.CellPadding = ImVec2(6.0f, 4.0f);
    freshStyle.ItemSpacing = ImVec2(8.0f, 8.0f);
    freshStyle.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    freshStyle.ScrollbarSize = 6.0f;
    freshStyle.WindowBorderSize = 1.0f;
    freshStyle.ChildBorderSize = 1.0f;
    freshStyle.PopupBorderSize = 1.0f;
    freshStyle.FrameBorderSize = 1.0f;

    freshStyle.WindowRounding = 10.0f;
    freshStyle.ChildRounding = 12.0f;
    freshStyle.FrameRounding = 10.0f;
    freshStyle.PopupRounding = 12.0f;
    freshStyle.ScrollbarRounding = 99.0f;
    freshStyle.GrabRounding = 99.0f;
    freshStyle.GrabMinSize = 14.0f;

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
    colors[ImGuiCol_SliderGrab] = palette.brandBlue;
    colors[ImGuiCol_SliderGrabActive] = palette.settingsPrimaryBtnHover;
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    colors[ImGuiCol_ScrollbarGrab] = palette.isDark ? ImVec4(0.36f, 0.42f, 0.52f, 0.65f)
                                                    : ImVec4(0.68f, 0.74f, 0.84f, 0.70f);
    colors[ImGuiCol_ScrollbarGrabHovered] = palette.isDark ? ImVec4(0.50f, 0.58f, 0.72f, 0.85f)
                                                           : ImVec4(0.50f, 0.58f, 0.72f, 0.85f);
    colors[ImGuiCol_ScrollbarGrabActive] = palette.brandBlue;
    colors[ImGuiCol_Separator] = palette.settingsCardBorder;
    colors[ImGuiCol_ModalWindowDimBg] = palette.isDark ? ImVec4(0.02f, 0.03f, 0.06f, 0.58f)
                                                       : ImVec4(0.075f, 0.125f, 0.220f, 0.34f);

    ImGui::GetStyle() = freshStyle;
}

void DrawGlassTooltip(const UiThemePalette& palette,
                      float dpiScale,
                      const char* label,
                      const char* shortcutHint) {
    if (label == nullptr || label[0] == '\0') {
        return;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f * dpiScale, 6.0f * dpiScale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, palette.tooltipGlassBg);
    ImGui::PushStyleColor(ImGuiCol_Border, palette.tooltipGlassBorder);

    if (ImGui::BeginTooltip()) {
        const ImVec2 winPos = ImGui::GetWindowPos();
        const ImVec2 winSize = ImGui::GetWindowSize();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        // 顶部柔和玻璃高光细线，提升悬浮立体质感
        dl->AddLine(
            ImVec2(winPos.x + 8.0f * dpiScale, winPos.y + 1.0f),
            ImVec2(winPos.x + winSize.x - 8.0f * dpiScale, winPos.y + 1.0f),
            ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.28f)),
            1.0f);

        const ImVec4 textColor = palette.isHighContrast ? palette.textPrimary : ImVec4(0.96f, 0.98f, 1.00f, 1.00f);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 labelSz = ImGui::CalcTextSize(label);
        const bool hasShortcut = (shortcutHint != nullptr && shortcutHint[0] != '\0');

        if (!hasShortcut) {
            dl->AddText(origin, ImGui::ColorConvertFloat4ToU32(textColor), label);
            ImGui::Dummy(labelSz);
        } else {
            const float gap = 8.0f * dpiScale;
            const ImVec2 keySz = ImGui::CalcTextSize(shortcutHint);
            const ImVec2 pad(7.0f * dpiScale, 2.5f * dpiScale);
            const float pillW = keySz.x + pad.x * 2.0f;
            const float pillH = keySz.y + pad.y * 2.0f;
            const float rowH = std::max(labelSz.y, pillH);

            // 左右文字与胶囊按同一行高垂直居中对齐，保证文字基线齐平且上下留白对称
            const float labelY = std::floor(origin.y + (rowH - labelSz.y) * 0.5f);
            dl->AddText(ImVec2(origin.x, labelY), ImGui::ColorConvertFloat4ToU32(textColor), label);

            const ImVec2 pillMin(origin.x + labelSz.x + gap, std::floor(origin.y + (rowH - pillH) * 0.5f));
            const ImVec2 pillMax(pillMin.x + pillW, pillMin.y + pillH);
            dl->AddRectFilled(pillMin, pillMax, ImGui::ColorConvertFloat4ToU32(palette.tooltipKbdBg), 6.0f * dpiScale);
            dl->AddRect(pillMin, pillMax, ImGui::ColorConvertFloat4ToU32(palette.tooltipGlassBorder), 6.0f * dpiScale);
            const float keyY = std::floor(pillMin.y + (pillH - keySz.y) * 0.5f);
            dl->AddText(ImVec2(pillMin.x + pad.x, keyY),
                        ImGui::ColorConvertFloat4ToU32(palette.tooltipKbdText),
                        shortcutHint);

            ImGui::Dummy(ImVec2(labelSz.x + gap + pillW, rowH));
        }

        ImGui::EndTooltip();
    }

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

void DrawWindowOuterShadow(ImDrawList* drawList,
                           const ImVec2& bodyMin,
                           const ImVec2& bodyMax,
                           float cornerRadius,
                           float dpiScale,
                           bool focused,
                           const UiThemePalette& palette) noexcept {
    if (drawList == nullptr || palette.isHighContrast) {
        return;
    }

    // 6 层柔和扩散阴影，略微向下偏移模拟自然悬浮层次（失焦时减弱深度）
    const float focusScale = focused ? 1.0f : 0.62f;
    const float darkBoost = palette.isDark ? 1.18f : 0.92f;
    static constexpr float kSpreadPx[6] = {9.5f, 7.2f, 5.2f, 3.6f, 2.2f, 1.0f};
    static constexpr float kOffsetYPx[6] = {3.2f, 2.5f, 1.8f, 1.2f, 0.7f, 0.3f};
    static constexpr float kBaseAlpha[6] = {0.022f, 0.032f, 0.044f, 0.058f, 0.074f, 0.095f};

    for (int i = 0; i < 6; ++i) {
        const float spread = kSpreadPx[i] * dpiScale;
        const float dy = kOffsetYPx[i] * dpiScale;
        const float alpha = std::clamp(kBaseAlpha[i] * focusScale * darkBoost, 0.0f, 0.24f);
        const ImVec2 sMin(bodyMin.x - spread, bodyMin.y - spread * 0.72f + dy);
        const ImVec2 sMax(bodyMax.x + spread, bodyMax.y + spread * 0.95f + dy);
        const float r = (cornerRadius > 0.5f) ? (cornerRadius + spread * 0.65f) : (spread * 0.45f);
        drawList->AddRectFilled(
            sMin,
            sMax,
            ImGui::ColorConvertFloat4ToU32(ImVec4(0.01f, 0.02f, 0.04f, alpha)),
            r);
    }
}

void DrawWindowRefinedBorder(ImDrawList* drawList,
                             const ImVec2& bodyMin,
                             const ImVec2& bodyMax,
                             float cornerRadius,
                             bool focused,
                             bool hasWallpaper,
                             const UiThemePalette& palette) noexcept {
    if (drawList == nullptr) {
        return;
    }

    if (palette.isHighContrast) {
        drawList->AddRect(
            ImVec2(bodyMin.x + 0.5f, bodyMin.y + 0.5f),
            ImVec2(bodyMax.x - 0.5f, bodyMax.y - 0.5f),
            ImGui::ColorConvertFloat4ToU32(focused ? palette.focusOutline : palette.unfocusedOutline),
            cornerRadius,
            0,
            focused ? 1.5f : 1.0f);
        return;
    }

    // 1. 最外圈 1px 细腻对比边，确保在浅色/亮色桌面背景下边界依然干净利落
    const ImVec4 outerEdge = (palette.isDark || hasWallpaper)
                                 ? ImVec4(0.02f, 0.03f, 0.06f, focused ? 0.52f : 0.34f)
                                 : ImVec4(0.08f, 0.12f, 0.20f, focused ? 0.20f : 0.12f);
    drawList->AddRect(
        ImVec2(bodyMin.x + 0.5f, bodyMin.y + 0.5f),
        ImVec2(bodyMax.x - 0.5f, bodyMax.y - 0.5f),
        ImGui::ColorConvertFloat4ToU32(outerEdge),
        cornerRadius,
        0,
        1.0f);

    // 2. 内缩 1px 的微光玻璃折射边，替代原先突兀的亮蓝直角框
    const ImVec4 innerRim = (palette.isDark || hasWallpaper)
                                ? ImVec4(1.00f, 1.00f, 1.00f, focused ? 0.18f : 0.09f)
                                : ImVec4(1.00f, 1.00f, 1.00f, focused ? 0.72f : 0.45f);
    const float innerR = std::max(0.0f, cornerRadius - 1.0f);
    drawList->AddRect(
        ImVec2(bodyMin.x + 1.5f, bodyMin.y + 1.5f),
        ImVec2(bodyMax.x - 1.5f, bodyMax.y - 1.5f),
        ImGui::ColorConvertFloat4ToU32(innerRim),
        innerR,
        0,
        1.0f);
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
            continuousAnimation_ = false;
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

void RenderScheduler::SetContinuousAnimation(bool active) noexcept {
    continuousAnimation_ = active;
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
    if (dirty_ || continuousAnimation_ || settleFramesRemaining_ > 0U) {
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
    if (dirty_ || continuousAnimation_ || settleFramesRemaining_ > 0U) {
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
