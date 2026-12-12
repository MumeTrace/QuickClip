/**
 * @file settings_window.cpp
 * @brief QuickClip 原生 ImGui 设置中心视图控制器实现（Material Design 3 + 玻璃拟态 + 切换动画）
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "ui/settings_window.h"

#include <imgui.h>
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <unordered_set>

#include "core/config.h"

namespace quickclip::ui {

namespace {

constexpr float kNarrowLayoutThresholdLogicalPx = 560.0f;
constexpr std::uint64_t kOneMiB = 1024ULL * 1024ULL;

std::string FormatBytesForSettings(std::uint64_t bytes) {
    char buf[64]{};
    if (bytes < 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    } else if (bytes < kOneMiB) {
        std::snprintf(buf, sizeof(buf), "%.1f KiB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f MiB", static_cast<double>(bytes) / static_cast<double>(kOneMiB));
    }
    return std::string(buf);
}

ImVec4 LerpSettingsColor(const ImVec4& a, const ImVec4& b, float t) noexcept {
    const float k = std::clamp(t, 0.0f, 1.0f);
    return ImVec4(
        a.x + (b.x - a.x) * k,
        a.y + (b.y - a.y) * k,
        a.z + (b.z - a.z) * k,
        a.w + (b.w - a.w) * k);
}

ImVec4 SurfaceWithAlpha(ImVec4 c, bool hasWallpaper, float alpha) noexcept {
    if (hasWallpaper) {
        c.w = alpha;
    }
    return c;
}

void DrawWrappedColoredText(const ImVec4& color, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

void DrawCenteredClippedText(ImDrawList* dl,
                             const ImVec2& rectMin,
                             const ImVec2& rectMax,
                             const ImVec4& color,
                             const char* text) {
    if (dl == nullptr || text == nullptr) {
        return;
    }
    const ImVec2 sz = ImGui::CalcTextSize(text);
    const float x = rectMin.x + std::max(2.0f, ((rectMax.x - rectMin.x) - sz.x) * 0.5f);
    const float y = rectMin.y + std::max(1.0f, ((rectMax.y - rectMin.y) - sz.y) * 0.5f);
    dl->PushClipRect(rectMin, rectMax, true);
    dl->AddText(ImVec2(x, y), ImGui::ColorConvertFloat4ToU32(color), text);
    dl->PopClipRect();
}

/**
 * @brief 矢量绘制 GitHub Octocat 圆形徽标（高 DPI 无锯齿）
 */
void DrawGitHubOctocatIcon(ImDrawList* dl,
                           const ImVec2& center,
                           float radius,
                           ImU32 badgeColor,
                           ImU32 silhouetteColor) noexcept {
    if (dl == nullptr || radius <= 2.0f) {
        return;
    }

    // 外层圆形实心徽章底
    dl->AddCircleFilled(center, radius, badgeColor, 32);

    // 内部经典 Octocat 剪影：圆头 + 左右双猫耳 + 底部躯干 + 左侧小尾巴
    const ImVec2 headCenter(center.x, center.y - radius * 0.08f);
    const float headRx = radius * 0.46f;
    const float headRy = radius * 0.37f;
    dl->AddEllipseFilled(headCenter, ImVec2(headRx, headRy), silhouetteColor, 0.0f, 24);

    // 左猫耳
    dl->AddTriangleFilled(
        ImVec2(center.x - radius * 0.40f, center.y - radius * 0.20f),
        ImVec2(center.x - radius * 0.36f, center.y - radius * 0.62f),
        ImVec2(center.x - radius * 0.12f, center.y - radius * 0.40f),
        silhouetteColor);
    // 右猫耳
    dl->AddTriangleFilled(
        ImVec2(center.x + radius * 0.40f, center.y - radius * 0.20f),
        ImVec2(center.x + radius * 0.36f, center.y - radius * 0.62f),
        ImVec2(center.x + radius * 0.12f, center.y - radius * 0.40f),
        silhouetteColor);

    // 下半身肩部与躯干（贴合圆底形成 Invertocat 标志轮廓）
    dl->AddRectFilled(
        ImVec2(center.x - radius * 0.28f, center.y + radius * 0.22f),
        ImVec2(center.x + radius * 0.28f, center.y + radius * 0.96f),
        silhouetteColor,
        radius * 0.22f);

    // 左侧标志性小尾巴弧线
    dl->AddBezierCubic(
        ImVec2(center.x - radius * 0.24f, center.y + radius * 0.62f),
        ImVec2(center.x - radius * 0.56f, center.y + radius * 0.66f),
        ImVec2(center.x - radius * 0.58f, center.y + radius * 0.40f),
        ImVec2(center.x - radius * 0.72f, center.y + radius * 0.42f),
        silhouetteColor,
        std::max(1.4f, radius * 0.16f),
        12);
}

/**
 * @brief 开启 M3 毛玻璃内容卡片（启用 AlwaysUseWindowPadding 保证四周留白与内部文字自动换行）
 */
void BeginArticleCard(const char* id,
                      const UiThemePalette& palette,
                      float dpiScale,
                      const ImVec2& winMin,
                      const ImVec2& winMax,
                      const WallpaperTextureView& wpView,
                      const core::WallpaperConfig& wpCfg) {
    const float rounding = 14.0f * dpiScale;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, rounding);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * dpiScale, 15.0f * dpiScale));
    ImGui::BeginChild(
        id,
        ImVec2(0.0f, 0.0f),
        ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const ImVec2 cardMin = ImGui::GetWindowPos();
    const ImVec2 cardSize = ImGui::GetWindowSize();
    const ImVec2 cardMax(cardMin.x + cardSize.x, cardMin.y + cardSize.y);
    const bool hasWallpaper = wpView.ready && wpView.srv != nullptr;
    ImVec4 glassTint = SurfaceWithAlpha(palette.settingsCardBg, hasWallpaper, 0.74f);
    WallpaperManager::DrawGlassPanel(
        ImGui::GetWindowDrawList(),
        cardMin,
        cardMax,
        winMin,
        winMax,
        wpView,
        wpCfg,
        palette,
        glassTint,
        palette.settingsCardBorder,
        rounding,
        1.0f);

    // 卡片内部统一启用自动换行，防止任意文本顶出右边框
    ImGui::PushTextWrapPos(0.0f);
}

void EndArticleCard(float dpiScale) {
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
    ImGui::Dummy(ImVec2(0.0f, 10.0f * dpiScale));
}

bool DrawPrimaryButton(const char* label, const UiThemePalette& palette, float dpiScale) {
    ImGui::PushStyleColor(ImGuiCol_Button, palette.settingsPrimaryBtnBg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette.settingsPrimaryBtnHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.settingsPrimaryBtnActive);
    ImGui::PushStyleColor(ImGuiCol_Text, palette.onAccentText);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 18.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(15.0f * dpiScale, 7.5f * dpiScale));
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(4);
    return clicked;
}

bool DrawOutlinedButton(const char* label,
                        const UiThemePalette& palette,
                        float dpiScale,
                        bool danger = false,
                        bool hasWallpaper = false) {
    ImGui::PushStyleColor(ImGuiCol_Button, SurfaceWithAlpha(palette.settingsCardBg, hasWallpaper, 0.78f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, danger ? palette.dangerBg : palette.brandBlueHoverBg);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.cardSelectedBg);
    ImGui::PushStyleColor(ImGuiCol_Border, danger ? palette.dangerText : palette.settingsInputBorder);
    ImGui::PushStyleColor(ImGuiCol_Text, danger ? palette.dangerText : palette.textPrimary);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 18.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(13.0f * dpiScale, 7.0f * dpiScale));
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(5);
    return clicked;
}

}  // namespace

SettingsWindow::SettingsWindow(storage::SqliteStorage& storage, SettingsActions actions)
    : storage_(storage), actions_(std::move(actions)) {}

void SettingsWindow::SetWallpaperManager(WallpaperManager* wallpaperManager) noexcept {
    wallpaperManager_ = wallpaperManager;
}

const core::WallpaperConfig& SettingsWindow::AppliedWallpaperFor(WallpaperTarget target) const noexcept {
    return (target == WallpaperTarget::Clipboard) ? appliedClipboardWallpaper_ : appliedSettingsWallpaper_;
}

core::WallpaperConfig& SettingsWindow::AppliedWallpaperFor(WallpaperTarget target) noexcept {
    return (target == WallpaperTarget::Clipboard) ? appliedClipboardWallpaper_ : appliedSettingsWallpaper_;
}

void SettingsWindow::ResetWallpaperDraftFromTarget(WallpaperTarget target) {
    wallpaperTarget_ = target;
    draftWallpaper_ = AppliedWallpaperFor(target);
    draftSourcePath_.clear();
    if (wallpaperManager_ != nullptr) {
        wallpaperManager_->ClearDraftPreview();
    }
}

void SettingsWindow::SyncFromConfig(const core::AppConfig& config,
                                    std::string activeHotkey,
                                    std::string hotkeyNotice) {
    draftMaxCount_ = static_cast<int>(std::clamp<std::uint32_t>(config.maxHistoryCount, 1U, 100000U));
    appliedQuotaBytes_ = std::max<std::uint64_t>(config.maxCacheBytes, kOneMiB);
    draftQuotaMiB_ = static_cast<int>(std::clamp<std::uint64_t>(appliedQuotaBytes_ / kOneMiB, 1ULL, 65536ULL));
    paused_ = config.paused;
    strictMode_ = config.strictMode;
    launchAtStartup_ = config.launchAtStartup;
    primaryHotkeyIndex_ = (config.primaryHotkey == "Ctrl+Alt+V") ? 1 : 0;

    appearance_.themeMode = config.themeMode;
    appearance_.positionMode = config.windowPositionMode;
    appearance_.windowOpacity = std::clamp(config.windowOpacity, 0.65f, 1.0f);
    appearance_.enableWindowShadow = config.enableWindowShadow;
    appearance_.borderlessWindow = config.borderlessWindow;

    appliedClipboardWallpaper_ = config.clipboardWallpaper;
    appliedSettingsWallpaper_ = config.settingsWallpaper;
    ResetWallpaperDraftFromTarget(wallpaperTarget_);

    std::string joined;
    for (std::size_t i = 0; i < config.excludedApps.size(); ++i) {
        if (i > 0) {
            joined.push_back('\n');
        }
        joined.append(config.excludedApps[i]);
    }
    excludedAppsBuffer_.fill('\0');
    const std::size_t copyLen = std::min(joined.size(), excludedAppsBuffer_.size() - 1U);
    if (copyLen > 0) {
        std::memcpy(excludedAppsBuffer_.data(), joined.data(), copyLen);
    }

    const std::u8string u8Dir = config.dataDir.u8string();
    dataDirDisplay_.assign(reinterpret_cast<const char*>(u8Dir.data()), u8Dir.size());
    activeHotkey_ = std::move(activeHotkey);
    hotkeyNotice_ = std::move(hotkeyNotice);
    dirty_ = true;
}

void SettingsWindow::SyncLiveStatus(bool paused, std::string activeHotkey, std::string hotkeyNotice) {
    paused_ = paused;
    activeHotkey_ = std::move(activeHotkey);
    hotkeyNotice_ = std::move(hotkeyNotice);
}

void SettingsWindow::MarkDirty() noexcept {
    dirty_ = true;
}

void SettingsWindow::OpenDefaultTab() noexcept {
    OpenTab(SettingsTab::StorageAndLimits);
}

void SettingsWindow::OpenTab(SettingsTab tab) noexcept {
    activeTab_ = tab;
    navIndicatorPos_.Snap(static_cast<float>(static_cast<int>(tab)));
    bodyScrollActive_ = false;
    feedbackMessage_.clear();
    feedbackIsError_ = false;
    dirty_ = true;
}

void SettingsWindow::PlayEnterTransition(float direction) noexcept {
    const std::uint64_t duration = (std::fabs(direction) > 0.1f) ? 260ULL : 190ULL;
    enterTransition_.ArmOnNextFrame(duration, direction);
}

void SettingsWindow::SetDraftWallpaperSource(const std::filesystem::path& sourcePath) {
    if (sourcePath.empty()) {
        return;
    }
    draftSourcePath_ = sourcePath;
    draftWallpaper_.centerX = 0.5f;
    draftWallpaper_.centerY = 0.5f;
    draftWallpaper_.zoom = 1.0f;
    if (wallpaperManager_ != nullptr) {
        wallpaperManager_->RequestDraftPreviewFile(draftSourcePath_);
    }
    feedbackMessage_ = "已载入待预览图片，调整裁剪后点击“应用壁纸”生效。";
    feedbackIsError_ = false;
}

bool SettingsWindow::HasActiveModal() const noexcept {
    return nativeDialogOpen_ || activeModal_ != ConfirmModalKind::None || pendingModal_ != ConfirmModalKind::None;
}

std::vector<std::string> SettingsWindow::ParseExcludedAppsMultiline(std::string_view multilineText) {
    std::vector<std::string> result;
    std::unordered_set<std::string> seen;

    std::stringstream ss{std::string(multilineText)};
    std::string line;
    while (std::getline(ss, line)) {
        const std::string normalized = core::ConfigManager::NormalizeProcessName(line);
        if (!normalized.empty() && seen.insert(normalized).second) {
            result.push_back(normalized);
        }
    }
    return result;
}

bool SettingsWindow::DrawCloseWindowButton(const UiThemePalette& palette,
                                           float dpiScale,
                                           std::uint64_t nowUs,
                                           float dtSec,
                                           bool& hasActiveAnim) {
    const float btnSize = 28.0f * dpiScale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##close_settings_btn", ImVec2(btnSize, btnSize));
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();

    const float hoverT = closeHoverAnim_.Step((hovered || active) ? 1.0f : 0.0f, dtSec, 18.0f, 0.004f, hasActiveAnim);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 center(pos.x + btnSize * 0.5f, pos.y + btnSize * 0.5f);
    const float radius = btnSize * 0.5f;

    if (hoverT > 0.01f) {
        ImVec4 bg = palette.dangerBg;
        bg.w *= hoverT;
        const float r = radius * (0.72f + 0.28f * hoverT);
        dl->AddCircleFilled(center, r, ImGui::ColorConvertFloat4ToU32(bg), 28);
        ImVec4 rim = palette.dangerText;
        rim.w *= 0.65f * hoverT;
        dl->AddCircle(center, r - 0.5f, ImGui::ColorConvertFloat4ToU32(rim), 28, 0.9f);
    }

    const ImU32 crossCol = ImGui::ColorConvertFloat4ToU32(LerpSettingsColor(palette.iconColor, palette.dangerText, hoverT));
    const float arm = (4.6f + 0.4f * hoverT) * dpiScale;
    const float thickness = 1.8f * dpiScale;
    dl->AddLine(ImVec2(center.x - arm, center.y - arm), ImVec2(center.x + arm, center.y + arm), crossCol, thickness);
    dl->AddLine(ImVec2(center.x + arm, center.y - arm), ImVec2(center.x - arm, center.y + arm), crossCol, thickness);

    if (clicked) {
        ripple_.Trigger(center, btnSize * 1.15f, nowUs, 220ULL);
    }
    if (hovered) {
        DrawGlassTooltip(palette, dpiScale, "隐藏窗口", "Esc");
    }
    return clicked;
}

void SettingsWindow::Render(FrameRenderContext& ctx) {
    if (dirty_) {
        stats_ = storage_.GetStats();
        dirty_ = false;
    }

    const UiThemePalette fallbackPalette = ResolveThemePalette(core::ThemeMode::Light, false, false);
    const UiThemePalette& palette = (ctx.palette != nullptr) ? *ctx.palette : fallbackPalette;
    const float dpiScale = std::max(1.0f, ctx.dpiScale);

    // 微秒级首帧起播上浮淡入动画（不横向偏出右边框）
    const float enterT = enterTransition_.Evaluate(ctx.nowUs, ctx.hasActiveAnimation);
    const float enterAlpha = 0.15f + 0.85f * enterT;
    const float enterLiftY = (1.0f - enterT) * 14.0f * dpiScale;

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 bodyPos(viewport->WorkPos.x + ctx.frameInsetLeft, viewport->WorkPos.y + ctx.frameInsetTop);
    const ImVec2 bodySize(
        std::max(160.0f, viewport->WorkSize.x - ctx.frameInsetLeft - ctx.frameInsetRight),
        std::max(160.0f, viewport->WorkSize.y - ctx.frameInsetTop - ctx.frameInsetBottom));
    const float windowRounding = ctx.windowCornerRadius;

    if (ctx.compositionTransparent && ctx.windowShadowEnabled) {
        DrawWindowOuterShadow(
            ImGui::GetBackgroundDrawList(),
            bodyPos,
            ImVec2(bodyPos.x + bodySize.x, bodyPos.y + bodySize.y),
            windowRounding,
            dpiScale,
            ctx.windowFocused,
            palette);
    }

    ImGui::SetNextWindowPos(bodyPos);
    ImGui::SetNextWindowSize(bodySize);

    constexpr ImGuiWindowFlags kRootFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings;

    WallpaperTextureView wpView;
    if (wallpaperManager_ != nullptr && !appliedSettingsWallpaper_.fileName.empty()) {
        wpView = wallpaperManager_->GetTextureView(WallpaperSlot::Settings);
    }
    const bool hasWallpaper = wpView.ready && wpView.srv != nullptr;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, hasWallpaper ? ImVec4(0.0f, 0.0f, 0.0f, 0.0f) : palette.settingsPageBg);
    ImGui::PushStyleColor(ImGuiCol_Text, palette.textPrimary);
    ImGui::PushStyleColor(ImGuiCol_Border, palette.settingsInputBorder);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, windowRounding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * dpiScale, 14.0f * dpiScale));
    ImGui::Begin("QuickClipSettingsRoot", nullptr, kRootFlags);

    const ImVec2 winMin = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();
    const ImVec2 winMax(winMin.x + winSize.x, winMin.y + winSize.y);
    ImDrawList* bgDl = ImGui::GetWindowDrawList();
    if (hasWallpaper) {
        WallpaperManager::DrawWallpaperWithScrim(
            bgDl, winMin, winMax, wpView, appliedSettingsWallpaper_, palette, windowRounding);
    }

    GlassRenderContext glassCtx;
    glassCtx.winMin = winMin;
    glassCtx.winMax = winMax;
    glassCtx.wpView = wpView;
    glassCtx.nowUs = ctx.nowUs;

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, enterAlpha);
    if (enterLiftY > 0.25f) {
        ImGui::Dummy(ImVec2(0.0f, enterLiftY));
    }

    // 1. 顶部常驻 M3 顶栏：返回按钮、页面标题、无边框拖拽区、状态胶囊与关闭按钮
    if (DrawOutlinedButton("<返回剪贴板", palette, dpiScale, false, hasWallpaper)) {
        ripple_.Trigger(ImGui::GetMousePos(), 72.0f * dpiScale, ctx.nowUs, 260ULL);
        if (actions_.onBackToClipboard) {
            actions_.onBackToClipboard();
        }
    }
    ImGui::SameLine(0.0f, 12.0f * dpiScale);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(palette.textPrimary, "QuickClip");
    ImGui::SameLine(0.0f, 4.0f * dpiScale);
    ImGui::TextColored(palette.textMuted, "/ 设置中心");

    const char* statusText = paused_ ? "已暂停 · 本地" : "正在记录 · 本地";
    const ImVec2 statusTxtSz = ImGui::CalcTextSize(statusText);
    const float statusPillW = statusTxtSz.x + 28.0f * dpiScale;
    const float statusPillH = 26.0f * dpiScale;
    const float closeBtnReserve = ctx.borderless ? (36.0f * dpiScale) : 0.0f;
    const float rightStatusX = ImGui::GetWindowContentRegionMax().x - statusPillW - closeBtnReserve;

    if (ctx.borderless) {
        ImGui::SameLine(0.0f, 8.0f * dpiScale);
        const float dragW = rightStatusX - ImGui::GetCursorPosX() - 10.0f * dpiScale;
        if (dragW > 18.0f * dpiScale) {
            ImGui::InvisibleButton("##drag_bar_settings", ImVec2(dragW, 28.0f * dpiScale));
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f)) {
                if (actions_.onBeginDrag) {
                    actions_.onBeginDrag();
                }
            }
        }
    }

    if (rightStatusX > ImGui::GetCursorPosX() + 8.0f * dpiScale) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(rightStatusX);
    } else {
        ImGui::SameLine();
    }

    const ImVec2 statusPos = ImGui::GetCursorScreenPos();
    const ImVec2 statusMax(statusPos.x + statusPillW, statusPos.y + statusPillH);
    WallpaperManager::DrawGlassPanel(
        bgDl,
        statusPos,
        statusMax,
        winMin,
        winMax,
        wpView,
        appliedSettingsWallpaper_,
        palette,
        SurfaceWithAlpha(palette.settingsCardBg, hasWallpaper, 0.72f),
        palette.settingsCardBorder,
        statusPillH * 0.5f,
        1.0f);
    bgDl->PushClipRect(statusPos, statusMax, true);
    bgDl->AddCircleFilled(
        ImVec2(statusPos.x + 11.0f * dpiScale, statusPos.y + statusPillH * 0.5f),
        3.8f * dpiScale,
        ImGui::ColorConvertFloat4ToU32(paused_ ? palette.warningText : palette.activeDotColor));
    bgDl->AddText(
        ImVec2(statusPos.x + 20.0f * dpiScale, statusPos.y + (statusPillH - statusTxtSz.y) * 0.5f),
        ImGui::ColorConvertFloat4ToU32(paused_ ? palette.warningText : palette.textPrimary),
        statusText);
    bgDl->PopClipRect();
    ImGui::Dummy(ImVec2(statusPillW, statusPillH));

    if (ctx.borderless) {
        ImGui::SameLine(0.0f, 8.0f * dpiScale);
        if (DrawCloseWindowButton(palette, dpiScale, ctx.nowUs, ctx.dtSec, ctx.hasActiveAnimation)) {
            if (actions_.onHideWindow) {
                actions_.onHideWindow();
            }
        }
    }

    ImGui::Dummy(ImVec2(0.0f, 4.0f * dpiScale));
    ImGui::PushStyleColor(ImGuiCol_Separator, palette.settingsCardBorder);
    ImGui::Separator();
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0.0f, 8.0f * dpiScale));

    // 2. 响应式 M3 导航布局（滑动指示药丸 + 右侧内容切换微滑淡入）
    const float availableWidth = ImGui::GetContentRegionAvail().x;
    const bool isNarrow = availableWidth <= (kNarrowLayoutThresholdLogicalPx * dpiScale);
    static constexpr const char* kNavLabels[3] = {"存储与上限", "设置", "关于"};
    static constexpr SettingsTab kNavTabs[3] = {
        SettingsTab::StorageAndLimits,
        SettingsTab::GeneralAndPrivacy,
        SettingsTab::About
    };

    const int curNavIdx = static_cast<int>(activeTab_);
    const float visualNavIdx =
        navIndicatorPos_.Step(static_cast<float>(curNavIdx), ctx.dtSec, 18.0f, 0.002f, ctx.hasActiveAnimation);

    const float tabBodyT = tabBodyTransition_.Evaluate(ctx.nowUs, ctx.hasActiveAnimation);
    const float tabBodyAlpha = 0.20f + 0.80f * tabBodyT;
    const float tabBodyOffsetY = (1.0f - tabBodyT) * 12.0f * dpiScale;

    auto onSelectNavTab = [&](int nextIdx) {
        ripple_.Trigger(ImGui::GetMousePos(), 68.0f * dpiScale, ctx.nowUs, 260ULL);
        if (nextIdx != curNavIdx) {
            activeTab_ = kNavTabs[nextIdx];
            tabBodyTransition_.ArmOnNextFrame(220ULL, 1.0f);
            bodyScrollActive_ = false;
            bodyScrollY_.Snap(0.0f);
            feedbackMessage_.clear();
            feedbackIsError_ = false;
        }
    };

    auto driveSmoothBodyScroll = [&]() {
        const float currentScroll = ImGui::GetScrollY();
        const float maxScroll = ImGui::GetScrollMaxY();
        if (!bodyScrollY_.initialized || std::fabs(currentScroll - bodyScrollY_.current) > 2.5f) {
            bodyScrollY_.Snap(currentScroll);
            bodyScrollActive_ = false;
        }
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) {
            const float wheel = ImGui::GetIO().MouseWheel;
            if (std::fabs(wheel) > 0.001f) {
                bodyScrollY_.target = std::clamp(bodyScrollY_.target - wheel * 88.0f * dpiScale, 0.0f, maxScroll);
                bodyScrollActive_ = true;
            }
        }
        if (bodyScrollActive_) {
            const float clampedTarget = std::clamp(bodyScrollY_.target, 0.0f, maxScroll);
            const float nextY = bodyScrollY_.Step(clampedTarget, ctx.dtSec, 16.0f, 0.4f, ctx.hasActiveAnimation);
            ImGui::SetScrollY(nextY);
            if (std::fabs(nextY - clampedTarget) <= 0.4f) {
                bodyScrollActive_ = false;
            }
        }
    };

    auto renderActiveBody = [&]() {
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, enterAlpha * tabBodyAlpha);
        if (tabBodyOffsetY > 0.25f) {
            ImGui::Dummy(ImVec2(0.0f, tabBodyOffsetY));
        }
        if (activeTab_ == SettingsTab::StorageAndLimits) {
            RenderStorageTab(palette, dpiScale, glassCtx);
        } else if (activeTab_ == SettingsTab::GeneralAndPrivacy) {
            RenderGeneralTab(palette, dpiScale, glassCtx);
        } else {
            RenderAboutTab(palette, dpiScale, glassCtx);
        }
        ImGui::PopStyleVar(1);
    };

    const float footerReserve = 28.0f * dpiScale;

    if (isNarrow) {
        const float navH = 38.0f * dpiScale;
        const float innerPad = 3.0f * dpiScale;
        const ImVec2 navMin = ImGui::GetCursorScreenPos();
        const ImVec2 navMax(navMin.x + availableWidth, navMin.y + navH);
        WallpaperManager::DrawGlassPanel(
            bgDl,
            navMin,
            navMax,
            winMin,
            winMax,
            wpView,
            appliedSettingsWallpaper_,
            palette,
            SurfaceWithAlpha(palette.settingsCardBg, hasWallpaper, 0.62f),
            palette.settingsCardBorder,
            navH * 0.5f,
            1.0f);

        const float segW = std::max(60.0f, (availableWidth - innerPad * 2.0f) / 3.0f);
        const float segH = navH - innerPad * 2.0f;
        const ImVec2 pillMin(navMin.x + innerPad + visualNavIdx * segW, navMin.y + innerPad);
        const ImVec2 pillMax(pillMin.x + segW, pillMin.y + segH);
        bgDl->AddRectFilled(pillMin, pillMax, ImGui::ColorConvertFloat4ToU32(palette.settingsNavActiveBg), segH * 0.5f);

        for (int i = 0; i < 3; ++i) {
            const ImVec2 segMin(navMin.x + innerPad + static_cast<float>(i) * segW, navMin.y + innerPad);
            const ImVec2 segMax(segMin.x + segW, segMin.y + segH);
            ImGui::SetCursorScreenPos(segMin);
            ImGui::PushID(2000 + i);
            const bool clicked = ImGui::InvisibleButton("##nav_narrow", ImVec2(segW, segH));
            const bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();

            const bool selected = (curNavIdx == i);
            if (!selected && hovered) {
                bgDl->AddRectFilled(segMin, segMax, ImGui::ColorConvertFloat4ToU32(palette.brandBlueHoverBg), segH * 0.5f);
            }
            DrawCenteredClippedText(bgDl, segMin, segMax,
                                    selected ? palette.settingsNavActiveText : palette.textPrimary, kNavLabels[i]);
            if (clicked) {
                onSelectNavTab(i);
            }
        }
        ImGui::SetCursorScreenPos(ImVec2(navMin.x, navMax.y + 8.0f * dpiScale));

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(2.0f * dpiScale, 2.0f * dpiScale));
        ImGui::BeginChild("SettingsBodyNarrow",
                          ImVec2(0.0f, -footerReserve),
                          ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollWithMouse);
        driveSmoothBodyScroll();
        renderActiveBody();
        ImGui::EndChild();
        ImGui::PopStyleVar(1);
        ImGui::PopStyleColor();
    } else {
        const float navW = 152.0f * dpiScale;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::BeginChild("SettingsNavWide", ImVec2(navW, -footerReserve), false);

        const float itemH = 38.0f * dpiScale;
        const float itemGap = 6.0f * dpiScale;
        const float navPad = 6.0f * dpiScale;
        const ImVec2 navOrigin = ImGui::GetCursorScreenPos();
        const float minPanelH = itemH * 3.0f + itemGap * 2.0f + navPad * 2.0f;
        // 左侧导航毛玻璃面板拉满至与右侧内容区等高，构成标准 M3 侧边导航栏
        const float panelH = std::max(minPanelH, ImGui::GetContentRegionAvail().y - 2.0f * dpiScale);
        const ImVec2 navPanelMax(navOrigin.x + navW, navOrigin.y + panelH);
        ImDrawList* navDl = ImGui::GetWindowDrawList();

        WallpaperManager::DrawGlassPanel(
            navDl,
            navOrigin,
            navPanelMax,
            winMin,
            winMax,
            wpView,
            appliedSettingsWallpaper_,
            palette,
            SurfaceWithAlpha(palette.settingsCardBg, hasWallpaper, 0.64f),
            palette.settingsCardBorder,
            14.0f * dpiScale,
            1.0f);

        const float pillW = navW - navPad * 2.0f;
        const float pillY = navOrigin.y + navPad + visualNavIdx * (itemH + itemGap);
        const ImVec2 pillMin(navOrigin.x + navPad, pillY);
        const ImVec2 pillMax(pillMin.x + pillW, pillMin.y + itemH);
        navDl->AddRectFilled(pillMin, pillMax, ImGui::ColorConvertFloat4ToU32(palette.settingsNavActiveBg), itemH * 0.5f);
        navDl->AddRectFilled(
            ImVec2(pillMin.x + 5.0f * dpiScale, pillMin.y + 9.0f * dpiScale),
            ImVec2(pillMin.x + 8.5f * dpiScale, pillMax.y - 9.0f * dpiScale),
            ImGui::ColorConvertFloat4ToU32(palette.brandBlue),
            2.0f * dpiScale);

        for (int i = 0; i < 3; ++i) {
            const ImVec2 itemMin(navOrigin.x + navPad, navOrigin.y + navPad + static_cast<float>(i) * (itemH + itemGap));
            const ImVec2 itemMax(itemMin.x + pillW, itemMin.y + itemH);
            ImGui::SetCursorScreenPos(itemMin);
            ImGui::PushID(2100 + i);
            const bool clicked = ImGui::InvisibleButton("##nav_wide", ImVec2(pillW, itemH));
            const bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();

            const bool selected = (curNavIdx == i);
            if (!selected && hovered) {
                navDl->AddRectFilled(itemMin, itemMax, ImGui::ColorConvertFloat4ToU32(palette.brandBlueHoverBg), itemH * 0.5f);
            }
            const ImVec2 txtSz = ImGui::CalcTextSize(kNavLabels[i]);
            navDl->PushClipRect(itemMin, itemMax, true);
            navDl->AddText(
                ImVec2(itemMin.x + 18.0f * dpiScale, itemMin.y + (itemH - txtSz.y) * 0.5f),
                ImGui::ColorConvertFloat4ToU32(selected ? palette.settingsNavActiveText : palette.textPrimary),
                kNavLabels[i]);
            navDl->PopClipRect();
            if (clicked) {
                onSelectNavTab(i);
            }
        }

        // 侧边栏底部留白处放置淡雅版本号标识，平衡全高侧栏视觉重心
        const float versionAreaTop = navOrigin.y + minPanelH + 10.0f * dpiScale;
        const float versionLineH = ImGui::GetTextLineHeight();
        if (navPanelMax.y - versionAreaTop >= versionLineH + 14.0f * dpiScale) {
            const std::string verTag = std::string("QuickClip v") + QUICKCLIP_VERSION_STRING;
            const ImVec2 verMin(navOrigin.x + navPad, navPanelMax.y - versionLineH - 12.0f * dpiScale);
            const ImVec2 verMax(navPanelMax.x - navPad, navPanelMax.y - 8.0f * dpiScale);
            DrawCenteredClippedText(navDl, verMin, verMax, palette.textMuted, verTag.c_str());
        }
        ImGui::EndChild();

        ImGui::SameLine(0.0f, 16.0f * dpiScale);

        // 右侧滚动画布预留少量内边距并启用阻尼滚轮
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(2.0f * dpiScale, 2.0f * dpiScale));
        ImGui::BeginChild("SettingsBodyWide",
                          ImVec2(0.0f, -footerReserve),
                          ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoScrollWithMouse);
        driveSmoothBodyScroll();
        renderActiveBody();
        ImGui::EndChild();
        ImGui::PopStyleVar(1);
        ImGui::PopStyleColor();
    }

    // 3. 底部操作反馈区（自动换行不越界）
    if (!feedbackMessage_.empty()) {
        DrawWrappedColoredText(feedbackIsError_ ? palette.dangerText : palette.settingsOutputAccent,
                               feedbackMessage_.c_str());
    } else if (wpView.failed && !wpView.statusText.empty()) {
        DrawWrappedColoredText(palette.textMuted, ("[壁纸] " + wpView.statusText).c_str());
    }

    RenderConfirmModal(palette, dpiScale);

    if (activeModal_ == ConfirmModalKind::None && !ctx.imeComposing && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (actions_.onBackToClipboard) {
            actions_.onBackToClipboard();
        }
    }

    ripple_.DrawAndAdvance(
        ImGui::GetForegroundDrawList(), winMin, winMax, palette.rippleColor, ctx.nowUs, ctx.hasActiveAnimation);

    if (ctx.borderless) {
        DrawWindowRefinedBorder(
            ImGui::GetForegroundDrawList(),
            winMin,
            winMax,
            windowRounding,
            ctx.windowFocused,
            hasWallpaper,
            palette);
    }

    ImGui::PopStyleVar(1);  // enterAlpha
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(3);
}

void SettingsWindow::RenderStorageTab(const UiThemePalette& palette, float dpiScale, const GlassRenderContext& glass) {
    const bool hasWallpaper = glass.wpView.ready && glass.wpView.srv != nullptr;
    ImGui::TextColored(palette.textPrimary, "存储与上限");
    DrawWrappedColoredText(palette.textMuted, "管理保留的历史条数与本地缓存空间。");
    ImGui::Dummy(ImVec2(0.0f, 6.0f * dpiScale));

    BeginArticleCard("##card_usage", palette, dpiScale, glass.winMin, glass.winMax, glass.wpView, appliedSettingsWallpaper_);
    ImGui::TextColored(palette.textPrimary, "历史与缓存");
    ImGui::Spacing();

    const std::string usageLine =
        std::to_string(stats_.totalCount) + " 条历史 · " +
        std::to_string(stats_.pinnedCount) + " 条置顶 · " +
        FormatBytesForSettings(stats_.totalBytes) + " / " +
        FormatBytesForSettings(appliedQuotaBytes_);
    ImGui::TextWrapped("%s", usageLine.c_str());

    const float ratio = (appliedQuotaBytes_ > 0)
                            ? std::clamp(
                                  static_cast<float>(stats_.totalBytes) / static_cast<float>(appliedQuotaBytes_),
                                  0.0f,
                                  1.0f)
                            : 0.0f;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, palette.listBg);
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, palette.settingsPrimaryBtnBg);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 99.0f);
    ImGui::ProgressBar(ratio, ImVec2(-1.0f, 12.0f * dpiScale), "");
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);

    DrawWrappedColoredText(palette.textMuted, "按最旧的非置顶记录优先清理；置顶记录不会被静默淘汰。");
    if (stats_.memoryFallbackMode) {
        DrawWrappedColoredText(palette.dangerText, "当前处于内存临时降级模式（磁盘数据库异常，未覆盖原库）。");
    }
    EndArticleCard(dpiScale);

    BeginArticleCard("##card_limits", palette, dpiScale, glass.winMin, glass.winMax, glass.wpView, appliedSettingsWallpaper_);
    ImGui::TextColored(palette.textPrimary, "双限额设置");
    ImGui::Spacing();

    const float inputW = std::clamp(ImGui::GetContentRegionAvail().x * 0.42f, 110.0f * dpiScale, 150.0f * dpiScale);
    ImGui::SetNextItemWidth(inputW);
    ImGui::InputInt("历史上限 (条)", &draftMaxCount_);
    ImGui::SetNextItemWidth(inputW);
    ImGui::InputInt("缓存配额 (MiB)", &draftQuotaMiB_);
    DrawWrappedColoredText(palette.textMuted, "范围：条数 1~100000，配额 1~65536 MiB。");

    const bool inputValid =
        (draftMaxCount_ >= 1 && draftMaxCount_ <= 100000) &&
        (draftQuotaMiB_ >= 1 && draftQuotaMiB_ <= 65536);

    bool canApply = false;
    std::string estimateText;
    if (!inputValid) {
        estimateText = "请输入范围内的整数（条数 1~100000，配额 1~65536 MiB）。";
        DrawWrappedColoredText(palette.dangerText, estimateText.c_str());
    } else {
        const auto est = storage_.EstimateEvictionForLimits(
            static_cast<std::uint32_t>(draftMaxCount_),
            static_cast<std::uint64_t>(draftQuotaMiB_) * kOneMiB);
        if (!est.applicable) {
            estimateText = "置顶记录已超过上限，请提高限额或先取消置顶。";
            DrawWrappedColoredText(palette.dangerText, estimateText.c_str());
        } else {
            canApply = true;
            estimateText = "应用后将淘汰 " + std::to_string(est.willEvictCount) + " 条非置顶记录。";
            DrawWrappedColoredText(palette.settingsOutputAccent, estimateText.c_str());
        }
    }

    ImGui::Spacing();
    ImGui::BeginDisabled(!canApply);
    if (DrawPrimaryButton("应用上限", palette, dpiScale)) {
        ripple_.Trigger(ImGui::GetMousePos(), 64.0f * dpiScale, glass.nowUs, 220ULL);
        pendingModal_ = ConfirmModalKind::ApplyLimits;
        modalTitle_ = "应用新上限？";
        modalDetail_ = estimateText + "\n取消则保留原配额与历史。";
    }
    ImGui::EndDisabled();
    EndArticleCard(dpiScale);

    BeginArticleCard("##card_clear", palette, dpiScale, glass.winMin, glass.winMax, glass.wpView, appliedSettingsWallpaper_);
    ImGui::TextColored(palette.textPrimary, "清空历史");
    ImGui::Spacing();
    ImGui::Checkbox("同时删除置顶记录", &clearIncludePinned_);
    ImGui::Spacing();
    if (DrawOutlinedButton("清空历史…", palette, dpiScale, true, hasWallpaper)) {
        ripple_.Trigger(ImGui::GetMousePos(), 64.0f * dpiScale, glass.nowUs, 220ULL);
        pendingModal_ = ConfirmModalKind::ClearHistory;
        modalTitle_ = "清空历史？";
        modalDetail_ = clearIncludePinned_
                           ? "包括置顶记录。不会修改当前系统剪贴板，也不会删除界面壁纸。"
                           : "置顶记录将保留。不会修改当前系统剪贴板，也不会删除界面壁纸。";
    }
    EndArticleCard(dpiScale);
}

void SettingsWindow::RenderWallpaperEditorCard(const UiThemePalette& palette,
                                               float dpiScale,
                                               const GlassRenderContext& glass) {
    const bool hasWallpaper = glass.wpView.ready && glass.wpView.srv != nullptr;
    BeginArticleCard("##card_wallpaper", palette, dpiScale, glass.winMin, glass.winMax, glass.wpView, appliedSettingsWallpaper_);
    ImGui::TextColored(palette.textPrimary, "界面壁纸（双窗口独立裁剪与预览）");
    DrawWrappedColoredText(palette.textMuted, "壁纸仅保存在本地外观资源目录，不进入历史库，清空历史不会删除壁纸。");
    ImGui::Spacing();

    const float cardAvailW = ImGui::GetContentRegionAvail().x;

    int targetIdx = (wallpaperTarget_ == WallpaperTarget::Clipboard) ? 0 : 1;
    static constexpr const char* kTargetLabels[2] = {"剪贴板窗口 (360×520)", "设置窗口 (780×580)"};
    const float labelW = ImGui::CalcTextSize("目标窗口").x + 14.0f * dpiScale;
    const float comboW = std::clamp(cardAvailW - labelW - 140.0f * dpiScale, 150.0f * dpiScale, 210.0f * dpiScale);
    ImGui::SetNextItemWidth(std::min(comboW, std::max(110.0f * dpiScale, cardAvailW - labelW)));
    if (ImGui::Combo("目标窗口", &targetIdx, kTargetLabels, 2)) {
        const WallpaperTarget nextTarget = (targetIdx == 0) ? WallpaperTarget::Clipboard : WallpaperTarget::Settings;
        if (nextTarget != wallpaperTarget_) {
            ResetWallpaperDraftFromTarget(nextTarget);
            feedbackMessage_ = "已切换编辑目标并载入其已保存配置。";
            feedbackIsError_ = false;
        }
    }

    const float pickBtnW = ImGui::CalcTextSize("选择本地图片…").x + 30.0f * dpiScale;
    const float rowRightLimitTop = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    if (rowRightLimitTop - ImGui::GetItemRectMax().x >= pickBtnW + 10.0f * dpiScale) {
        ImGui::SameLine(0.0f, 10.0f * dpiScale);
    }
    if (DrawOutlinedButton("选择本地图片…", palette, dpiScale, false, hasWallpaper)) {
        ripple_.Trigger(ImGui::GetMousePos(), 64.0f * dpiScale, glass.nowUs, 220ULL);
        if (actions_.onRequestBrowseLocalImage) {
            actions_.onRequestBrowseLocalImage();
        }
    }

    ImGui::Spacing();

    // 按目标窗口真实比例计算预览尺寸；宽屏左右并排（预留充足右侧控制宽度），窄屏上下居中排列
    const bool isClipboardTarget = (wallpaperTarget_ == WallpaperTarget::Clipboard);
    const float aspectRatio = isClipboardTarget ? (360.0f / 520.0f) : (780.0f / 580.0f);
    const bool sideBySide = cardAvailW >= (470.0f * dpiScale);

    float previewW = isClipboardTarget ? (158.0f * dpiScale) : (216.0f * dpiScale);
    const float maxPreviewW = sideBySide ? (cardAvailW * 0.40f) : std::min(cardAvailW - 4.0f * dpiScale, 240.0f * dpiScale);
    previewW = std::clamp(previewW, 120.0f * dpiScale, std::max(120.0f * dpiScale, maxPreviewW));
    const float previewH = previewW / aspectRatio;

    const bool hasAnyImage = !draftSourcePath_.empty() || !AppliedWallpaperFor(wallpaperTarget_).fileName.empty();
    WallpaperTextureView previewTex;
    if (wallpaperManager_ != nullptr) {
        if (!draftSourcePath_.empty()) {
            previewTex = wallpaperManager_->GetTextureView(WallpaperSlot::DraftPreview);
        } else if (!AppliedWallpaperFor(wallpaperTarget_).fileName.empty()) {
            previewTex = wallpaperManager_->GetTextureView(
                isClipboardTarget ? WallpaperSlot::Clipboard : WallpaperSlot::Settings);
        }
    }

    const ImVec2 previewPos = ImGui::GetCursorScreenPos();
    const ImVec2 previewMax(previewPos.x + previewW, previewPos.y + previewH);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cornerR = 12.0f * dpiScale;

    dl->PushClipRect(previewPos, previewMax, true);
    const bool drewWallpaper = WallpaperManager::DrawWallpaperWithScrim(
        dl, previewPos, previewMax, previewTex, draftWallpaper_, palette, cornerR);
    if (!drewWallpaper) {
        dl->AddRectFilled(
            previewPos,
            previewMax,
            ImGui::ColorConvertFloat4ToU32(isClipboardTarget ? palette.mainWindowBg : palette.settingsPageBg),
            cornerR);
    }

    // 预览内叠加自适应 M3 毛玻璃示意卡片（文字居中并裁剪在框内）
    const float lineH = ImGui::GetTextLineHeight();
    const float pad = 10.0f * dpiScale;
    const float titleY = previewPos.y + 8.0f * dpiScale;
    const char* titleHint = isClipboardTarget ? "剪贴板预览" : "设置页预览";
    dl->AddText(ImVec2(previewPos.x + pad, titleY), ImGui::ColorConvertFloat4ToU32(palette.textPrimary), titleHint);

    const float cardTop = titleY + lineH + 6.0f * dpiScale;
    const float cardInnerPad = 7.0f * dpiScale;
    const float desiredCardH = lineH * 2.0f + cardInnerPad * 2.0f + 4.0f * dpiScale;
    const float maxCardH = previewMax.y - cardTop - pad - lineH - 6.0f * dpiScale;
    const float cardH = std::min(desiredCardH, std::max(0.0f, maxCardH));
    if (cardH >= lineH + cardInnerPad * 2.0f) {
        const ImVec2 mockCardMin(previewPos.x + pad, cardTop);
        const ImVec2 mockCardMax(previewMax.x - pad, cardTop + cardH);
        ImVec4 mockCardBg = palette.cardBg;
        mockCardBg.w = drewWallpaper ? 0.74f : 1.0f;
        WallpaperManager::DrawGlassPanel(
            dl,
            mockCardMin,
            mockCardMax,
            previewPos,
            previewMax,
            previewTex,
            draftWallpaper_,
            palette,
            mockCardBg,
            palette.cardBorder,
            8.0f * dpiScale,
            1.0f);

        const ImVec2 innerMin(mockCardMin.x + cardInnerPad, mockCardMin.y + cardInnerPad);
        const ImVec2 innerMax(mockCardMax.x - cardInnerPad, mockCardMax.y - cardInnerPad);
        dl->PushClipRect(innerMin, innerMax, true);
        dl->AddText(innerMin, ImGui::ColorConvertFloat4ToU32(palette.textPrimary), "示例卡片");
        const char* subHint = drewWallpaper ? "预览与应用一致"
                                            : (previewTex.failed ? "图片解码失败"
                                                                 : (hasAnyImage ? "正在加载预览…" : "默认纯色背景"));
        if (innerMax.y - innerMin.y >= lineH * 1.8f) {
            dl->AddText(
                ImVec2(innerMin.x, innerMin.y + lineH + 2.0f * dpiScale),
                ImGui::ColorConvertFloat4ToU32(previewTex.failed ? palette.dangerText : palette.textMuted),
                subHint);
        }
        dl->PopClipRect();
    }

    // 底部比例提示条，清晰标明当前画幅
    const char* ratioTag = isClipboardTarget ? "360 × 520" : "780 × 580";
    const ImVec2 ratioMin(previewPos.x + pad, previewMax.y - lineH - 6.0f * dpiScale);
    const ImVec2 ratioMax(previewMax.x - pad, previewMax.y - 4.0f * dpiScale);
    DrawCenteredClippedText(dl, ratioMin, ratioMax, palette.textMuted, ratioTag);

    dl->PopClipRect();
    dl->AddRect(previewPos, previewMax, ImGui::ColorConvertFloat4ToU32(palette.brandBlue), cornerR, 0, 1.5f);

    const bool targetHasSaved = !AppliedWallpaperFor(wallpaperTarget_).fileName.empty();
    const bool canApply = hasAnyImage && !previewTex.failed;

    auto renderControls = [&](float panelW) {
        const float sliderLabelReserve = 76.0f * dpiScale;
        const float sliderW = std::clamp(panelW - sliderLabelReserve, 96.0f * dpiScale, 210.0f * dpiScale);

        ImGui::BeginDisabled(!hasAnyImage);
        ImGui::SetNextItemWidth(sliderW);
        ImGui::SliderFloat("缩放倍率", &draftWallpaper_.zoom, 1.0f, 4.0f, "%.2fx");
        ImGui::SetNextItemWidth(sliderW);
        ImGui::SliderFloat("水平中心", &draftWallpaper_.centerX, 0.0f, 1.0f, "%.2f");
        ImGui::SetNextItemWidth(sliderW);
        ImGui::SliderFloat("垂直中心", &draftWallpaper_.centerY, 0.0f, 1.0f, "%.2f");
        ImGui::SetNextItemWidth(sliderW);
        ImGui::SliderFloat("保护遮罩", &draftWallpaper_.scrimOpacity, 0.0f, 0.85f, "%.2f");
        ImGui::EndDisabled();

        ImGui::Spacing();
        DrawWrappedColoredText(
            palette.textMuted,
            hasAnyImage ? "拖动滑块实时预览裁剪与对比度，点击“应用壁纸”保存生效。"
                        : "点击“选择本地图片…”载入 PNG/JPG/BMP/WEBP 作为当前窗口背景。");

        ImGui::Spacing();
        ImGui::BeginDisabled(!canApply);
        if (DrawPrimaryButton("应用壁纸", palette, dpiScale)) {
            ripple_.Trigger(ImGui::GetMousePos(), 64.0f * dpiScale, glass.nowUs, 220ULL);
            if (actions_.onApplyWallpaper) {
                core::WallpaperConfig applied;
                std::string err;
                if (actions_.onApplyWallpaper(wallpaperTarget_, draftSourcePath_, draftWallpaper_, applied, err)) {
                    AppliedWallpaperFor(wallpaperTarget_) = applied;
                    ResetWallpaperDraftFromTarget(wallpaperTarget_);
                    feedbackMessage_ = isClipboardTarget ? "已应用剪贴板窗口壁纸。" : "已应用设置窗口壁纸。";
                    feedbackIsError_ = false;
                } else {
                    feedbackMessage_ = err.empty() ? "壁纸应用失败，原配置未改动。" : err;
                    feedbackIsError_ = true;
                }
            }
        }
        ImGui::EndDisabled();

        const float rowLimit = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
        const float cancelBtnW = ImGui::CalcTextSize("取消修改").x + 30.0f * dpiScale;
        if (rowLimit - ImGui::GetItemRectMax().x >= cancelBtnW + 8.0f * dpiScale) {
            ImGui::SameLine(0.0f, 8.0f * dpiScale);
        }
        if (DrawOutlinedButton("取消修改", palette, dpiScale, false, hasWallpaper)) {
            ripple_.Trigger(ImGui::GetMousePos(), 60.0f * dpiScale, glass.nowUs, 200ULL);
            ResetWallpaperDraftFromTarget(wallpaperTarget_);
            feedbackMessage_ = "已取消未应用的壁纸调整，原配置保持不变。";
            feedbackIsError_ = false;
        }

        const float resetBtnW = ImGui::CalcTextSize("恢复当前窗口默认").x + 30.0f * dpiScale;
        if (rowLimit - ImGui::GetItemRectMax().x >= resetBtnW + 8.0f * dpiScale) {
            ImGui::SameLine(0.0f, 8.0f * dpiScale);
        }
        ImGui::BeginDisabled(!targetHasSaved);
        if (DrawOutlinedButton("恢复当前窗口默认", palette, dpiScale, true, hasWallpaper)) {
            ripple_.Trigger(ImGui::GetMousePos(), 64.0f * dpiScale, glass.nowUs, 220ULL);
            if (actions_.onClearWallpaper) {
                actions_.onClearWallpaper(wallpaperTarget_);
            }
            AppliedWallpaperFor(wallpaperTarget_) = core::WallpaperConfig{};
            ResetWallpaperDraftFromTarget(wallpaperTarget_);
            feedbackMessage_ =
                isClipboardTarget ? "已恢复剪贴板窗口默认背景（设置窗口壁纸不受影响）。"
                                  : "已恢复设置窗口默认背景（剪贴板窗口壁纸不受影响）。";
            feedbackIsError_ = false;
        }
        ImGui::EndDisabled();
    };

    if (sideBySide) {
        const float gapX = 16.0f * dpiScale;
        const float rightCtrlW = std::max(160.0f * dpiScale, cardAvailW - previewW - gapX);
        ImGui::Dummy(ImVec2(previewW, previewH));
        ImGui::SameLine(0.0f, gapX);
        ImGui::BeginGroup();
        renderControls(rightCtrlW);
        ImGui::EndGroup();
    } else {
        ImGui::Dummy(ImVec2(previewW, previewH));
        ImGui::Spacing();
        renderControls(cardAvailW);
    }

    EndArticleCard(dpiScale);
}

void SettingsWindow::RenderGeneralTab(const UiThemePalette& palette, float dpiScale, const GlassRenderContext& glass) {
    const bool hasWallpaper = glass.wpView.ready && glass.wpView.srv != nullptr;
    ImGui::TextColored(palette.textPrimary, "设置");
    ImGui::Dummy(ImVec2(0.0f, 6.0f * dpiScale));

    // 卡片 1：启动与唤出（开机自启 + 全局热键）
    BeginArticleCard("##card_hotkey", palette, dpiScale, glass.winMin, glass.winMax, glass.wpView, appliedSettingsWallpaper_);
    ImGui::TextColored(palette.textPrimary, "启动与唤出");
    ImGui::Spacing();

    if (ImGui::Checkbox("开机自动启动（随 Windows 登录后台运行）", &launchAtStartup_)) {
        if (actions_.onSetLaunchAtStartup) {
            std::string err;
            if (actions_.onSetLaunchAtStartup(launchAtStartup_, err)) {
                feedbackMessage_ = launchAtStartup_
                                       ? "已开启开机自动启动，下次登录 Windows 后将在托盘静默就绪。"
                                       : "已关闭开机自动启动。";
                feedbackIsError_ = false;
            } else {
                launchAtStartup_ = !launchAtStartup_;
                feedbackMessage_ = err.empty() ? "开机自启设置失败，请检查系统权限。" : err;
                feedbackIsError_ = true;
            }
        }
    }
    DrawWrappedColoredText(palette.textMuted, "写入当前用户启动项（HKCU\\...\\Run），无需管理员权限，随时可关闭。");

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Separator, palette.settingsCardBorder);
    ImGui::Separator();
    ImGui::PopStyleColor();
    ImGui::Spacing();

    static constexpr const char* kHotkeyOptions[2] = {"Win+V", "Ctrl+Alt+V"};
    const float hkW = std::clamp(ImGui::GetContentRegionAvail().x - 100.0f * dpiScale, 120.0f * dpiScale, 180.0f * dpiScale);
    ImGui::SetNextItemWidth(hkW);
    if (ImGui::Combo("首选快捷键", &primaryHotkeyIndex_, kHotkeyOptions, 2)) {
        if (actions_.onChangePrimaryHotkey) {
            feedbackMessage_ = actions_.onChangePrimaryHotkey(kHotkeyOptions[primaryHotkeyIndex_]);
            feedbackIsError_ = false;
        }
    }

    const std::string activeLine = "当前生效热键：" + (activeHotkey_.empty() ? std::string("仅托盘入口") : activeHotkey_);
    ImGui::TextWrapped("%s", activeLine.c_str());
    if (!hotkeyNotice_.empty()) {
        DrawWrappedColoredText(palette.textMuted, hotkeyNotice_.c_str());
    }
    DrawWrappedColoredText(
        palette.textMuted,
        "独立线程接管 Win+V，并在冲突时自动回退备用组合；若希望在管理员窗口也彻底屏蔽系统剪贴栏，可在 Windows 设置 → 系统 → 剪贴板 中关闭“剪贴板历史记录”。");
    EndArticleCard(dpiScale);

    // 卡片 2：外观与窗口行为
    BeginArticleCard("##card_appearance", palette, dpiScale, glass.winMin, glass.winMax, glass.wpView, appliedSettingsWallpaper_);
    ImGui::TextColored(palette.textPrimary, "外观与窗口");
    ImGui::Spacing();

    const float appearAvailW = ImGui::GetContentRegionAvail().x;
    const float appearCtrlW = std::clamp(appearAvailW - 110.0f * dpiScale, 120.0f * dpiScale, 210.0f * dpiScale);
    bool appearanceChanged = false;
    int themeIdx = static_cast<int>(appearance_.themeMode);
    static constexpr const char* kThemeLabels[3] = {"跟随系统", "浅色主题", "深色主题"};
    ImGui::SetNextItemWidth(appearCtrlW);
    if (ImGui::Combo("主题配色", &themeIdx, kThemeLabels, 3)) {
        appearance_.themeMode = static_cast<core::ThemeMode>(themeIdx);
        appearanceChanged = true;
    }

    int posIdx = static_cast<int>(appearance_.positionMode);
    static constexpr const char* kPosLabels[2] = {"跟随光标（边缘翻转）", "当前屏幕居中"};
    ImGui::SetNextItemWidth(appearCtrlW);
    if (ImGui::Combo("弹出位置", &posIdx, kPosLabels, 2)) {
        appearance_.positionMode = static_cast<core::WindowPositionMode>(posIdx);
        appearanceChanged = true;
    }

    ImGui::SetNextItemWidth(appearCtrlW);
    int opacityPct = static_cast<int>(std::lround(appearance_.windowOpacity * 100.0f));
    if (ImGui::SliderInt("窗口不透明度", &opacityPct, 65, 100, "%d%%")) {
        appearance_.windowOpacity = static_cast<float>(opacityPct) / 100.0f;
        appearanceChanged = true;
    }
    DrawWrappedColoredText(palette.textMuted, "100% 时关闭透明效果；拖动滑块可即时预览半透明窗口。");

    if (ImGui::Checkbox("启用无边框窗口", &appearance_.borderlessWindow)) {
        appearanceChanged = true;
    }
    if (ImGui::Checkbox("启用圆角与阴影", &appearance_.enableWindowShadow)) {
        appearanceChanged = true;
    }
    DrawWrappedColoredText(palette.textMuted, "无边框模式保留顶栏拖动与右上角关闭按钮，方便跨屏移动。");

    if (appearanceChanged && actions_.onChangeAppearance) {
        actions_.onChangeAppearance(appearance_);
        feedbackMessage_ = "外观与窗口配置已即时生效。";
        feedbackIsError_ = false;
    }
    EndArticleCard(dpiScale);

    // 卡片 3：双窗口独立壁纸、裁剪与实时预览
    RenderWallpaperEditorCard(palette, dpiScale, glass);

    // 卡片 4：记录与隐私
    BeginArticleCard("##card_privacy", palette, dpiScale, glass.winMin, glass.winMax, glass.wpView, appliedSettingsWallpaper_);
    ImGui::TextColored(palette.textPrimary, "记录与隐私");
    ImGui::Spacing();

    if (ImGui::Checkbox("暂停记录", &paused_)) {
        if (actions_.onSetPaused) {
            actions_.onSetPaused(paused_);
        }
        feedbackMessage_ = paused_ ? "已暂停剪贴板记录，已有历史保持不变。" : "已恢复剪贴板记录。";
        feedbackIsError_ = false;
    }

    if (ImGui::Checkbox("严格模式（跳过来源不明复制）", &strictMode_)) {
        if (actions_.onSetStrictMode) {
            actions_.onSetStrictMode(strictMode_);
        }
        feedbackMessage_ = strictMode_ ? "已开启严格模式。" : "已关闭严格模式。";
        feedbackIsError_ = false;
    }

    ImGui::Spacing();
    ImGui::TextWrapped("排除应用（每行一个进程名，例如：PasswordManager.exe）");
    ImGui::InputTextMultiline(
        "##excluded_apps",
        excludedAppsBuffer_.data(),
        excludedAppsBuffer_.size(),
        ImVec2(-1.0f, 84.0f * dpiScale));

    ImGui::Spacing();
    if (DrawPrimaryButton("保存排除应用", palette, dpiScale)) {
        ripple_.Trigger(ImGui::GetMousePos(), 64.0f * dpiScale, glass.nowUs, 220ULL);
        const auto parsed = ParseExcludedAppsMultiline(excludedAppsBuffer_.data());
        if (actions_.onSetExcludedApps) {
            actions_.onSetExcludedApps(parsed);
        }
        feedbackMessage_ = "已保存排除应用列表（共 " + std::to_string(parsed.size()) + " 项）。";
        feedbackIsError_ = false;
    }

    ImGui::Spacing();
    DrawWrappedColoredText(palette.textMuted, "声明禁止历史的内容始终跳过。未标记的密码可能与普通文本无异，不按位数猜测密码。");
    EndArticleCard(dpiScale);

    if (DrawOutlinedButton("恢复默认设置…", palette, dpiScale, false, hasWallpaper)) {
        ripple_.Trigger(ImGui::GetMousePos(), 64.0f * dpiScale, glass.nowUs, 220ULL);
        pendingModal_ = ConfirmModalKind::ResetDefaults;
        modalTitle_ = "恢复默认设置？";
        modalDetail_ = "保留历史与已设置壁纸，重置上限（500 条 / 256 MiB）、开机自启、外观开关、隐私配置和快捷键（Win+V）。";
    }
}

void SettingsWindow::RenderAboutTab(const UiThemePalette& palette, float dpiScale, const GlassRenderContext& glass) {
    const bool hasWallpaper = glass.wpView.ready && glass.wpView.srv != nullptr;
    ImGui::TextColored(palette.textPrimary, "关于");
    ImGui::Dummy(ImVec2(0.0f, 6.0f * dpiScale));

    BeginArticleCard("##card_about", palette, dpiScale, glass.winMin, glass.winMax, glass.wpView, appliedSettingsWallpaper_);
    ImGui::TextColored(palette.textPrimary, "QuickClip");
    ImGui::Spacing();
    ImGui::TextWrapped("Windows 本地剪贴板历史管理器");
    ImGui::TextWrapped("软件版本 v%s · 数据结构 v%d（SQLite3）", QUICKCLIP_VERSION_STRING, storage::kSupportedSchemaVersion);
    ImGui::Spacing();
    ImGui::TextWrapped("受管数据目录：%s", dataDirDisplay_.c_str());
    ImGui::TextWrapped("当前唤出方式：%s", activeHotkey_.empty() ? "仅系统托盘" : activeHotkey_.c_str());
    if (!hotkeyNotice_.empty()) {
        DrawWrappedColoredText(palette.textMuted, ("热键状态：" + hotkeyNotice_).c_str());
    }
    ImGui::Spacing();
    DrawWrappedColoredText(palette.textMuted, "所有历史数据、缓存与界面壁纸均保存在用户目录，与安装目录分离，不上传云端。");

    // GitHub 开源仓库胶囊按钮（带矢量 Octocat 图标，点击使用默认浏览器打开）
    ImGui::Spacing();
    ImGui::Spacing();
    const char* repoLabel = "GitHub · MumeTrace/QuickClip";
    const char* arrowLabel = "↗";
    const float iconDiameter = 22.0f * dpiScale;
    const ImVec2 labelSz = ImGui::CalcTextSize(repoLabel);
    const ImVec2 arrowSz = ImGui::CalcTextSize(arrowLabel);
    const float btnH = 38.0f * dpiScale;
    const float desiredW = iconDiameter + labelSz.x + arrowSz.x + 40.0f * dpiScale;
    const float btnW = std::min(ImGui::GetContentRegionAvail().x, desiredW);

    const ImVec2 btnMin = ImGui::GetCursorScreenPos();
    const ImVec2 btnMax(btnMin.x + btnW, btnMin.y + btnH);
    const bool repoClicked = ImGui::InvisibleButton("##github_repo_link", ImVec2(btnW, btnH));
    const bool repoHovered = ImGui::IsItemHovered();
    const bool repoActive = ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec4 btnTint = repoActive ? palette.cardSelectedBg
                                : (repoHovered ? palette.brandBlueHoverBg
                                               : SurfaceWithAlpha(palette.cardBg, hasWallpaper, 0.78f));
    const ImVec4 btnBorder = repoHovered ? palette.brandBlue : palette.settingsInputBorder;
    WallpaperManager::DrawGlassPanel(
        dl, btnMin, btnMax, glass.winMin, glass.winMax, glass.wpView, appliedSettingsWallpaper_,
        palette, btnTint, btnBorder, btnH * 0.5f, repoHovered ? 1.4f : 1.0f);

    const ImVec2 iconCenter(btnMin.x + 12.0f * dpiScale + iconDiameter * 0.5f, btnMin.y + btnH * 0.5f);
    const ImU32 badgeCol = ImGui::ColorConvertFloat4ToU32(repoHovered ? palette.brandBlue : palette.textPrimary);
    const ImU32 catCutoutCol = ImGui::ColorConvertFloat4ToU32(
        repoHovered ? palette.onAccentText : (palette.isDark ? palette.mainWindowBg : palette.cardBg));
    DrawGitHubOctocatIcon(dl, iconCenter, iconDiameter * 0.5f, badgeCol, catCutoutCol);

    const float textLeft = iconCenter.x + iconDiameter * 0.5f + 9.0f * dpiScale;
    const float arrowRightPad = 14.0f * dpiScale;
    const float textMaxX = btnMax.x - arrowSz.x - arrowRightPad - 6.0f * dpiScale;
    dl->PushClipRect(ImVec2(textLeft, btnMin.y), ImVec2(std::max(textLeft + 10.0f, textMaxX), btnMax.y), true);
    dl->AddText(
        ImVec2(textLeft, btnMin.y + (btnH - labelSz.y) * 0.5f),
        ImGui::ColorConvertFloat4ToU32(repoHovered ? palette.brandBlue : palette.textPrimary),
        repoLabel);
    dl->PopClipRect();

    dl->AddText(
        ImVec2(btnMax.x - arrowSz.x - arrowRightPad, btnMin.y + (btnH - arrowSz.y) * 0.5f),
        ImGui::ColorConvertFloat4ToU32(repoHovered ? palette.brandBlue : palette.textMuted),
        arrowLabel);

    if (repoHovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        DrawGlassTooltip(palette, dpiScale, "在浏览器中打开 GitHub 仓库", "https://github.com/MumeTrace/QuickClip");
    }
    if (repoClicked) {
        ripple_.Trigger(ImGui::GetMousePos(), btnW * 0.5f, glass.nowUs, 260ULL);
        ShellExecuteW(nullptr, L"open", L"https://github.com/MumeTrace/QuickClip", nullptr, nullptr, SW_SHOWNORMAL);
        feedbackMessage_ = "已在默认浏览器中打开 GitHub 仓库页面。";
        feedbackIsError_ = false;
    }

    EndArticleCard(dpiScale);
}

void SettingsWindow::RenderConfirmModal(const UiThemePalette& palette, float dpiScale) {
    if (pendingModal_ != ConfirmModalKind::None) {
        activeModal_ = pendingModal_;
        pendingModal_ = ConfirmModalKind::None;
        ImGui::OpenPopup("QuickClipConfirmDialog");
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * dpiScale);
    ImGui::PushStyleColor(ImGuiCol_Border, palette.settingsInputBorder);
    if (ImGui::BeginPopupModal("QuickClipConfirmDialog", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(palette.textPrimary, "%s", modalTitle_.c_str());
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::PushTextWrapPos(360.0f * dpiScale);
        ImGui::TextUnformatted(modalDetail_.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();

        if (DrawOutlinedButton("取消", palette, dpiScale) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            activeModal_ = ConfirmModalKind::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (DrawPrimaryButton("确认", palette, dpiScale)) {
            if (activeModal_ == ConfirmModalKind::ApplyLimits && actions_.onApplyLimits) {
                std::uint64_t evicted = 0;
                const std::uint64_t newBytes = static_cast<std::uint64_t>(draftQuotaMiB_) * kOneMiB;
                if (actions_.onApplyLimits(static_cast<std::uint32_t>(draftMaxCount_), newBytes, evicted)) {
                    appliedQuotaBytes_ = newBytes;
                    feedbackMessage_ = "上限已应用（淘汰 " + std::to_string(evicted) + " 条非置顶记录）。";
                    feedbackIsError_ = false;
                    dirty_ = true;
                } else {
                    feedbackMessage_ = "应用失败：置顶记录已超过新上限。";
                    feedbackIsError_ = true;
                }
            } else if (activeModal_ == ConfirmModalKind::ClearHistory && actions_.onClearHistory) {
                actions_.onClearHistory(clearIncludePinned_);
                feedbackMessage_ = clearIncludePinned_ ? "历史已清理（包含置顶）。" : "历史已清理（已保留置顶）。";
                feedbackIsError_ = false;
                dirty_ = true;
            } else if (activeModal_ == ConfirmModalKind::ResetDefaults && actions_.onResetDefaults) {
                actions_.onResetDefaults();
                feedbackMessage_ = "已恢复默认设置。";
                feedbackIsError_ = false;
                dirty_ = true;
            }
            activeModal_ = ConfirmModalKind::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else if (activeModal_ != ConfirmModalKind::None) {
        activeModal_ = ConfirmModalKind::None;
    }
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(1);
}

}  // namespace quickclip::ui
