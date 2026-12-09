/**
 * @file settings_window.cpp
 * @brief QuickClip 原生 ImGui 设置中心视图控制器实现
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "ui/settings_window.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <unordered_set>

#include "core/config.h"

namespace quickclip::ui {

namespace {

/** 宽窄窗口导航折叠逻辑宽度阈值（<= 560 逻辑像素时切为顶部横向导航） */
constexpr float kNarrowLayoutThresholdLogicalPx = 560.0f;

/** 1 MiB 常量 */
constexpr std::uint64_t kOneMiB = 1024ULL * 1024ULL;

/**
 * @brief 按 B / KiB / MiB 格式化字节大小用于设置页展示
 */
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

void BeginArticleCard(const char* id, const UiThemePalette& palette, float dpiScale, bool hasWallpaper) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, SurfaceWithAlpha(palette.settingsCardBg, hasWallpaper, 0.88f));
    ImGui::PushStyleColor(ImGuiCol_Border, palette.settingsCardBorder);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * dpiScale, 14.0f * dpiScale));
    ImGui::BeginChild(
        id,
        ImVec2(0.0f, 0.0f),
        ImGuiChildFlags_Border | ImGuiChildFlags_AutoResizeY,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}

void EndArticleCard(float dpiScale) {
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    ImGui::Dummy(ImVec2(0.0f, 6.0f * dpiScale));
}

bool DrawPrimaryButton(const char* label, const UiThemePalette& palette, float dpiScale) {
    ImGui::PushStyleColor(ImGuiCol_Button, palette.settingsPrimaryBtnBg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette.settingsPrimaryBtnHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.settingsPrimaryBtnActive);
    ImGui::PushStyleColor(ImGuiCol_Text, palette.onAccentText);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f * dpiScale, 7.0f * dpiScale));
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
    return clicked;
}

bool DrawOutlinedButton(const char* label,
                        const UiThemePalette& palette,
                        float dpiScale,
                        bool danger = false,
                        bool hasWallpaper = false) {
    ImGui::PushStyleColor(ImGuiCol_Button, SurfaceWithAlpha(palette.settingsCardBg, hasWallpaper, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette.brandBlueHoverBg);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.cardSelectedBg);
    ImGui::PushStyleColor(ImGuiCol_Border, palette.settingsInputBorder);
    ImGui::PushStyleColor(ImGuiCol_Text, danger ? palette.dangerText : palette.textPrimary);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f * dpiScale, 7.0f * dpiScale));
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleVar(2);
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
    activeTab_ = SettingsTab::StorageAndLimits;
    feedbackMessage_.clear();
    feedbackIsError_ = false;
    dirty_ = true;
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

bool SettingsWindow::DrawCloseWindowButton(const UiThemePalette& palette, float dpiScale) {
    const float btnSize = 26.0f * dpiScale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##close_settings_btn", ImVec2(btnSize, btnSize));
    const bool hovered = ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 maxPos(pos.x + btnSize, pos.y + btnSize);
    if (hovered) {
        dl->AddRectFilled(pos, maxPos, ImGui::ColorConvertFloat4ToU32(palette.dangerBg), 5.0f * dpiScale);
    }

    const ImU32 crossCol = ImGui::ColorConvertFloat4ToU32(hovered ? palette.dangerText : palette.iconColor);
    const float pad = 7.0f * dpiScale;
    const float thickness = 1.8f * dpiScale;
    dl->AddLine(ImVec2(pos.x + pad, pos.y + pad), ImVec2(maxPos.x - pad, maxPos.y - pad), crossCol, thickness);
    dl->AddLine(ImVec2(maxPos.x - pad, pos.y + pad), ImVec2(pos.x + pad, maxPos.y - pad), crossCol, thickness);

    if (hovered) {
        ImGui::SetTooltip("隐藏窗口");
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

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);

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
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * dpiScale, 14.0f * dpiScale));
    ImGui::Begin("QuickClipSettingsRoot", nullptr, kRootFlags);

    // 0. 绘制顺序：设置窗独立壁纸 -> 对比遮罩 -> 控件
    const ImVec2 winMin = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();
    const ImVec2 winMax(winMin.x + winSize.x, winMin.y + winSize.y);
    ImDrawList* bgDl = ImGui::GetWindowDrawList();
    if (hasWallpaper) {
        WallpaperManager::DrawWallpaperWithScrim(bgDl, winMin, winMax, wpView, appliedSettingsWallpaper_, palette, 0.0f);
    }

    // 1. 顶部常驻栏：返回按钮、页面标题、无边框拖拽区、状态徽章与关闭按钮
    if (DrawOutlinedButton("<- 返回剪贴板", palette, dpiScale, false, hasWallpaper)) {
        if (actions_.onBackToClipboard) {
            actions_.onBackToClipboard();
        }
    }
    ImGui::SameLine(0.0f, 12.0f * dpiScale);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(palette.textPrimary, "QuickClip");
    ImGui::SameLine(0.0f, 4.0f * dpiScale);
    ImGui::TextColored(palette.textMuted, "/ 设置中心");

    const char* statusText = paused_ ? "● 已暂停 · 本地" : "● 正在记录 · 本地";
    const float statusWidth = ImGui::CalcTextSize(statusText).x;
    const float closeBtnReserve = ctx.borderless ? (34.0f * dpiScale) : 0.0f;
    const float rightStatusX = ImGui::GetWindowContentRegionMax().x - statusWidth - closeBtnReserve;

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
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(paused_ ? palette.warningText : palette.textMuted, "%s", statusText);

    if (ctx.borderless) {
        ImGui::SameLine(0.0f, 8.0f * dpiScale);
        if (DrawCloseWindowButton(palette, dpiScale)) {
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

    // 2. 响应式导航布局：逻辑宽度 <= 560px 时顶部横向，宽窗时左侧导航 + 右侧卡片内容
    const float availableWidth = ImGui::GetContentRegionAvail().x;
    const bool isNarrow = availableWidth <= (kNarrowLayoutThresholdLogicalPx * dpiScale);

    auto drawNavButton = [this, &palette, dpiScale, hasWallpaper](const char* label,
                                                                  SettingsTab tab,
                                                                  float width,
                                                                  bool centerAlign) {
        const bool selected = (activeTab_ == tab);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f * dpiScale);
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(centerAlign ? 0.5f : 0.0f, 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f * dpiScale, 8.0f * dpiScale));

        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, palette.settingsNavActiveBg);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette.settingsNavActiveBg);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.settingsNavActiveBg);
            ImGui::PushStyleColor(ImGuiCol_Text, palette.settingsNavActiveText);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  hasWallpaper ? SurfaceWithAlpha(palette.settingsCardBg, true, 0.45f)
                                               : ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette.brandBlueHoverBg);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.settingsNavActiveBg);
            ImGui::PushStyleColor(ImGuiCol_Text, palette.textPrimary);
        }

        if (ImGui::Button(label, ImVec2(width, 34.0f * dpiScale))) {
            activeTab_ = tab;
            feedbackMessage_.clear();
            feedbackIsError_ = false;
        }
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(4);
    };

    const float footerReserve = 26.0f * dpiScale;
    const ImVec4 regionBg = hasWallpaper ? ImVec4(0.0f, 0.0f, 0.0f, 0.0f) : palette.settingsPageBg;

    if (isNarrow) {
        const float tabW = std::max(80.0f * dpiScale, (availableWidth - 16.0f * dpiScale) / 3.0f);
        drawNavButton("存储与上限", SettingsTab::StorageAndLimits, tabW, true);
        ImGui::SameLine(0.0f, 8.0f * dpiScale);
        drawNavButton("设置", SettingsTab::GeneralAndPrivacy, tabW, true);
        ImGui::SameLine(0.0f, 8.0f * dpiScale);
        drawNavButton("关于", SettingsTab::About, tabW, true);
        ImGui::Dummy(ImVec2(0.0f, 6.0f * dpiScale));

        ImGui::PushStyleColor(ImGuiCol_ChildBg, regionBg);
        ImGui::BeginChild("SettingsBodyNarrow", ImVec2(0.0f, -footerReserve), false);
        if (activeTab_ == SettingsTab::StorageAndLimits) {
            RenderStorageTab(palette, dpiScale, hasWallpaper);
        } else if (activeTab_ == SettingsTab::GeneralAndPrivacy) {
            RenderGeneralTab(palette, dpiScale, hasWallpaper);
        } else {
            RenderAboutTab(palette, dpiScale, hasWallpaper);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    } else {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, regionBg);
        ImGui::BeginChild("SettingsNavWide", ImVec2(148.0f * dpiScale, -footerReserve), false);
        drawNavButton("存储与上限", SettingsTab::StorageAndLimits, -1.0f, false);
        drawNavButton("设置", SettingsTab::GeneralAndPrivacy, -1.0f, false);
        drawNavButton("关于", SettingsTab::About, -1.0f, false);
        ImGui::EndChild();

        ImGui::SameLine(0.0f, 18.0f * dpiScale);

        ImGui::BeginChild("SettingsBodyWide", ImVec2(0.0f, -footerReserve), false);
        if (activeTab_ == SettingsTab::StorageAndLimits) {
            RenderStorageTab(palette, dpiScale, hasWallpaper);
        } else if (activeTab_ == SettingsTab::GeneralAndPrivacy) {
            RenderGeneralTab(palette, dpiScale, hasWallpaper);
        } else {
            RenderAboutTab(palette, dpiScale, hasWallpaper);
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    // 3. 底部操作反馈区
    if (!feedbackMessage_.empty()) {
        ImGui::TextColored(feedbackIsError_ ? palette.dangerText : palette.settingsOutputAccent,
                           "%s",
                           feedbackMessage_.c_str());
    } else if (wpView.failed && !wpView.statusText.empty()) {
        ImGui::TextColored(palette.textMuted, "[壁纸] %s", wpView.statusText.c_str());
    }

    RenderConfirmModal(palette, dpiScale);

    if (activeModal_ == ConfirmModalKind::None && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (actions_.onBackToClipboard) {
            actions_.onBackToClipboard();
        }
    }

    if (ctx.borderless) {
        ImGui::GetForegroundDrawList()->AddRect(
            ImVec2(winMin.x + 0.5f, winMin.y + 0.5f),
            ImVec2(winMax.x - 0.5f, winMax.y - 0.5f),
            ImGui::ColorConvertFloat4ToU32(ctx.windowFocused ? palette.focusOutline : palette.unfocusedOutline),
            0.0f,
            0,
            ctx.windowFocused ? 1.5f : 1.0f);
    }

    ImGui::End();
    ImGui::PopStyleVar(1);
    ImGui::PopStyleColor(3);
}

void SettingsWindow::RenderStorageTab(const UiThemePalette& palette, float dpiScale, bool hasWallpaper) {
    ImGui::TextColored(palette.textPrimary, "存储与上限");
    ImGui::TextColored(palette.textMuted, "管理保留的历史条数与本地缓存空间。");
    ImGui::Dummy(ImVec2(0.0f, 6.0f * dpiScale));

    BeginArticleCard("##card_usage", palette, dpiScale, hasWallpaper);
    ImGui::TextColored(palette.textPrimary, "历史与缓存");
    ImGui::Spacing();

    const std::string usageLine =
        std::to_string(stats_.totalCount) + " 条历史 · " +
        std::to_string(stats_.pinnedCount) + " 条置顶 · " +
        FormatBytesForSettings(stats_.totalBytes) + " / " +
        FormatBytesForSettings(appliedQuotaBytes_);
    ImGui::TextUnformatted(usageLine.c_str());

    const float ratio = (appliedQuotaBytes_ > 0)
                            ? std::clamp(
                                  static_cast<float>(stats_.totalBytes) / static_cast<float>(appliedQuotaBytes_),
                                  0.0f,
                                  1.0f)
                            : 0.0f;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, palette.listBg);
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, palette.settingsPrimaryBtnBg);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::ProgressBar(ratio, ImVec2(-1.0f, 14.0f * dpiScale), "");
    ImGui::PopStyleVar(1);
    ImGui::PopStyleColor(2);

    DrawWrappedColoredText(palette.textMuted, "按最旧的非置顶记录优先清理；置顶记录不会被静默淘汰。");
    if (stats_.memoryFallbackMode) {
        DrawWrappedColoredText(palette.dangerText, "当前处于内存临时降级模式（磁盘数据库异常，未覆盖原库）。");
    }
    EndArticleCard(dpiScale);

    BeginArticleCard("##card_limits", palette, dpiScale, hasWallpaper);
    ImGui::TextColored(palette.textPrimary, "双限额设置");
    ImGui::Spacing();

    ImGui::SetNextItemWidth(140.0f * dpiScale);
    ImGui::InputInt("历史上限（条，1~100000）", &draftMaxCount_);
    ImGui::SetNextItemWidth(140.0f * dpiScale);
    ImGui::InputInt("缓存配额（MiB，1~65536）", &draftQuotaMiB_);

    const bool inputValid =
        (draftMaxCount_ >= 1 && draftMaxCount_ <= 100000) &&
        (draftQuotaMiB_ >= 1 && draftQuotaMiB_ <= 65536);

    bool canApply = false;
    std::string estimateText;
    if (!inputValid) {
        estimateText = "请输入范围内的整数（条数 1~100000，配额 1~65536 MiB）。";
        ImGui::TextColored(palette.dangerText, "%s", estimateText.c_str());
    } else {
        const auto est = storage_.EstimateEvictionForLimits(
            static_cast<std::uint32_t>(draftMaxCount_),
            static_cast<std::uint64_t>(draftQuotaMiB_) * kOneMiB);
        if (!est.applicable) {
            estimateText = "置顶记录已超过上限，请提高限额或先取消置顶。";
            ImGui::TextColored(palette.dangerText, "%s", estimateText.c_str());
        } else {
            canApply = true;
            estimateText = "应用后将淘汰 " + std::to_string(est.willEvictCount) + " 条非置顶记录。";
            ImGui::TextColored(palette.settingsOutputAccent, "%s", estimateText.c_str());
        }
    }

    ImGui::Spacing();
    ImGui::BeginDisabled(!canApply);
    if (DrawPrimaryButton("应用上限", palette, dpiScale)) {
        pendingModal_ = ConfirmModalKind::ApplyLimits;
        modalTitle_ = "应用新上限？";
        modalDetail_ = estimateText + "\n取消则保留原配额与历史。";
    }
    ImGui::EndDisabled();
    EndArticleCard(dpiScale);

    BeginArticleCard("##card_clear", palette, dpiScale, hasWallpaper);
    ImGui::TextColored(palette.textPrimary, "清空历史");
    ImGui::Spacing();
    ImGui::Checkbox("同时删除置顶记录", &clearIncludePinned_);
    ImGui::Spacing();
    if (DrawOutlinedButton("清空历史…", palette, dpiScale, true, hasWallpaper)) {
        pendingModal_ = ConfirmModalKind::ClearHistory;
        modalTitle_ = "清空历史？";
        modalDetail_ = clearIncludePinned_
                           ? "包括置顶记录。不会修改当前系统剪贴板，也不会删除界面壁纸。"
                           : "置顶记录将保留。不会修改当前系统剪贴板，也不会删除界面壁纸。";
    }
    EndArticleCard(dpiScale);
}

void SettingsWindow::RenderWallpaperEditorCard(const UiThemePalette& palette, float dpiScale, bool hasWallpaper) {
    BeginArticleCard("##card_wallpaper", palette, dpiScale, hasWallpaper);
    ImGui::TextColored(palette.textPrimary, "界面壁纸（双窗口独立裁剪与预览）");
    DrawWrappedColoredText(palette.textMuted, "壁纸仅保存在本地外观资源目录，不进入历史库，清空历史不会删除壁纸。");
    ImGui::Spacing();

    const float cardAvailW = ImGui::GetContentRegionAvail().x;

    // 1. 选择目标窗口（切换时丢弃未应用的草稿），窄屏时按钮自动折行不溢出
    int targetIdx = (wallpaperTarget_ == WallpaperTarget::Clipboard) ? 0 : 1;
    static constexpr const char* kTargetLabels[2] = {"剪贴板窗口 (360×520)", "设置窗口 (780×580)"};
    const float comboW = std::min(210.0f * dpiScale, std::max(150.0f * dpiScale, cardAvailW - 100.0f * dpiScale));
    ImGui::SetNextItemWidth(comboW);
    if (ImGui::Combo("目标窗口", &targetIdx, kTargetLabels, 2)) {
        const WallpaperTarget nextTarget = (targetIdx == 0) ? WallpaperTarget::Clipboard : WallpaperTarget::Settings;
        if (nextTarget != wallpaperTarget_) {
            ResetWallpaperDraftFromTarget(nextTarget);
            feedbackMessage_ = "已切换编辑目标并载入其已保存配置。";
            feedbackIsError_ = false;
        }
    }

    const float pickBtnW = ImGui::CalcTextSize("选择本地图片…").x + 28.0f * dpiScale;
    const float comboRowUsed = comboW + ImGui::CalcTextSize("目标窗口").x + 18.0f * dpiScale;
    if (cardAvailW - comboRowUsed >= pickBtnW + 10.0f * dpiScale) {
        ImGui::SameLine(0.0f, 10.0f * dpiScale);
    }
    if (DrawOutlinedButton("选择本地图片…", palette, dpiScale, false, hasWallpaper)) {
        if (actions_.onRequestBrowseLocalImage) {
            actions_.onRequestBrowseLocalImage();
        }
    }

    ImGui::Spacing();

    // 2. 实时按目标窗口真实画幅比例预览（与实际窗口背景共用 ComputeCoverCropUv）
    const bool isClipboardTarget = (wallpaperTarget_ == WallpaperTarget::Clipboard);
    const float aspectRatio = isClipboardTarget ? (360.0f / 520.0f) : (780.0f / 580.0f);
    const bool sideBySide = cardAvailW >= (430.0f * dpiScale);

    float previewW = isClipboardTarget ? (168.0f * dpiScale) : (236.0f * dpiScale);
    const float maxPreviewW = sideBySide ? (cardAvailW * 0.44f) : std::min(cardAvailW - 4.0f * dpiScale, 260.0f * dpiScale);
    previewW = std::clamp(previewW, 128.0f * dpiScale, std::max(128.0f * dpiScale, maxPreviewW));
    const float previewH = previewW / aspectRatio;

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
    const float cornerR = 8.0f * dpiScale;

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

    // 在裁剪矩形内叠加自适应示意卡片与文字，确保文字与卡片均不超出预览边框
    const float lineH = ImGui::GetTextLineHeight();
    const float pad = 10.0f * dpiScale;
    const float titleY = previewPos.y + 8.0f * dpiScale;
    const char* titleHint = isClipboardTarget ? "剪贴板预览" : "设置页预览";
    dl->AddText(ImVec2(previewPos.x + pad, titleY), ImGui::ColorConvertFloat4ToU32(palette.textPrimary), titleHint);

    const float cardTop = titleY + lineH + 6.0f * dpiScale;
    const float cardInnerPad = 7.0f * dpiScale;
    const float cardH = std::min(lineH * 2.0f + cardInnerPad * 2.0f + 4.0f * dpiScale, previewMax.y - cardTop - pad);
    if (cardH > lineH + 8.0f * dpiScale) {
        const ImVec2 mockCardMin(previewPos.x + pad, cardTop);
        const ImVec2 mockCardMax(previewMax.x - pad, cardTop + cardH);
        ImVec4 mockCardBg = palette.cardBg;
        mockCardBg.w = drewWallpaper ? 0.88f : 1.0f;
        dl->AddRectFilled(mockCardMin, mockCardMax, ImGui::ColorConvertFloat4ToU32(mockCardBg), 5.0f * dpiScale);
        dl->AddRect(mockCardMin, mockCardMax, ImGui::ColorConvertFloat4ToU32(palette.cardBorder), 5.0f * dpiScale);

        const float textWrapW = std::max(40.0f, (mockCardMax.x - mockCardMin.x) - cardInnerPad * 2.0f);
        dl->PushClipRect(ImVec2(mockCardMin.x + 2.0f, mockCardMin.y + 2.0f),
                         ImVec2(mockCardMax.x - 2.0f, mockCardMax.y - 2.0f),
                         true);
        dl->AddText(ImGui::GetFont(),
                    ImGui::GetFontSize(),
                    ImVec2(mockCardMin.x + cardInnerPad, mockCardMin.y + cardInnerPad),
                    ImGui::ColorConvertFloat4ToU32(palette.textPrimary),
                    "示例内容",
                    nullptr,
                    textWrapW);
        dl->AddText(ImGui::GetFont(),
                    ImGui::GetFontSize() * 0.90f,
                    ImVec2(mockCardMin.x + cardInnerPad, mockCardMin.y + cardInnerPad + lineH + 2.0f * dpiScale),
                    ImGui::ColorConvertFloat4ToU32(palette.textMuted),
                    drewWallpaper ? "预览与应用一致" : "默认纯色背景",
                    nullptr,
                    textWrapW);
        dl->PopClipRect();
    }

    if (previewTex.failed && !previewTex.statusText.empty()) {
        dl->AddText(ImVec2(previewPos.x + pad, previewMax.y - lineH - 6.0f * dpiScale),
                    ImGui::ColorConvertFloat4ToU32(palette.dangerText),
                    "图片解码失败");
    }
    dl->PopClipRect();
    dl->AddRect(previewPos, previewMax, ImGui::ColorConvertFloat4ToU32(palette.brandBlue), cornerR, 0, 1.5f);

    // 3. 宽窗并排放置裁剪控制区，窄窗上下排列
    const bool hasAnyImage = !draftSourcePath_.empty() || !AppliedWallpaperFor(wallpaperTarget_).fileName.empty();
    const bool targetHasSaved = !AppliedWallpaperFor(wallpaperTarget_).fileName.empty();
    const bool canApply = hasAnyImage && !previewTex.failed;

    auto renderControls = [&]() {
        const float ctrlAvailW = ImGui::GetContentRegionAvail().x;
        const float sliderW = std::clamp(ctrlAvailW - 108.0f * dpiScale, 110.0f * dpiScale, 220.0f * dpiScale);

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

        ImGui::SameLine(0.0f, 8.0f * dpiScale);
        if (DrawOutlinedButton("取消修改", palette, dpiScale, false, hasWallpaper)) {
            ResetWallpaperDraftFromTarget(wallpaperTarget_);
            feedbackMessage_ = "已取消未应用的壁纸调整，原配置保持不变。";
            feedbackIsError_ = false;
        }

        const float resetBtnW = ImGui::CalcTextSize("恢复当前窗口默认").x + 28.0f * dpiScale;
        const float rowRightLimit = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
        const float remainingOnPrevRow = rowRightLimit - ImGui::GetItemRectMax().x;
        if (remainingOnPrevRow >= resetBtnW + 8.0f * dpiScale) {
            ImGui::SameLine(0.0f, 8.0f * dpiScale);
        }
        ImGui::BeginDisabled(!targetHasSaved);
        if (DrawOutlinedButton("恢复当前窗口默认", palette, dpiScale, true, hasWallpaper)) {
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
        ImGui::Dummy(ImVec2(previewW, previewH));
        ImGui::SameLine(0.0f, 16.0f * dpiScale);
        ImGui::BeginGroup();
        renderControls();
        ImGui::EndGroup();
    } else {
        ImGui::Dummy(ImVec2(previewW, previewH));
        ImGui::Spacing();
        renderControls();
    }

    EndArticleCard(dpiScale);
}

void SettingsWindow::RenderGeneralTab(const UiThemePalette& palette, float dpiScale, bool hasWallpaper) {
    ImGui::TextColored(palette.textPrimary, "设置");
    ImGui::Dummy(ImVec2(0.0f, 6.0f * dpiScale));

    // 卡片 1：外观与窗口行为
    BeginArticleCard("##card_appearance", palette, dpiScale, hasWallpaper);
    ImGui::TextColored(palette.textPrimary, "外观与窗口");
    ImGui::Spacing();

    const float appearAvailW = ImGui::GetContentRegionAvail().x;
    const float appearCtrlW = std::clamp(appearAvailW * 0.48f, 130.0f * dpiScale, 220.0f * dpiScale);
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

    if (ImGui::Checkbox("启用无边框窗口（保留顶栏拖动与关闭按钮）", &appearance_.borderlessWindow)) {
        appearanceChanged = true;
    }
    if (ImGui::Checkbox("启用窗口圆角与阴影", &appearance_.enableWindowShadow)) {
        appearanceChanged = true;
    }

    if (appearanceChanged && actions_.onChangeAppearance) {
        actions_.onChangeAppearance(appearance_);
        feedbackMessage_ = "外观与窗口配置已即时生效。";
        feedbackIsError_ = false;
    }
    EndArticleCard(dpiScale);

    // 卡片 2：双窗口独立壁纸、裁剪与实时预览
    RenderWallpaperEditorCard(palette, dpiScale, hasWallpaper);

    // 卡片 3：记录与隐私
    BeginArticleCard("##card_privacy", palette, dpiScale, hasWallpaper);
    ImGui::TextColored(palette.textPrimary, "记录与隐私");
    ImGui::Spacing();

    if (ImGui::Checkbox("暂停记录", &paused_)) {
        if (actions_.onSetPaused) {
            actions_.onSetPaused(paused_);
        }
        feedbackMessage_ = paused_ ? "已暂停剪贴板记录，已有历史保持不变。" : "已恢复剪贴板记录。";
        feedbackIsError_ = false;
    }

    if (ImGui::Checkbox("严格模式：跳过来源不明的复制", &strictMode_)) {
        if (actions_.onSetStrictMode) {
            actions_.onSetStrictMode(strictMode_);
        }
        feedbackMessage_ = strictMode_ ? "已开启严格模式。" : "已关闭严格模式。";
        feedbackIsError_ = false;
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("排除应用（每行一个进程名，例如：PasswordManager.exe）");
    ImGui::InputTextMultiline(
        "##excluded_apps",
        excludedAppsBuffer_.data(),
        excludedAppsBuffer_.size(),
        ImVec2(-1.0f, 84.0f * dpiScale));

    ImGui::Spacing();
    if (DrawPrimaryButton("保存排除应用", palette, dpiScale)) {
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

    // 卡片 4：唤出方式
    BeginArticleCard("##card_hotkey", palette, dpiScale, hasWallpaper);
    ImGui::TextColored(palette.textPrimary, "唤出方式");
    ImGui::Spacing();

    static constexpr const char* kHotkeyOptions[2] = {"Win+V", "Ctrl+Alt+V"};
    ImGui::SetNextItemWidth(180.0f * dpiScale);
    if (ImGui::Combo("首选快捷键", &primaryHotkeyIndex_, kHotkeyOptions, 2)) {
        if (actions_.onChangePrimaryHotkey) {
            feedbackMessage_ = actions_.onChangePrimaryHotkey(kHotkeyOptions[primaryHotkeyIndex_]);
            feedbackIsError_ = false;
        }
    }

    const std::string activeLine = "当前生效热键：" + (activeHotkey_.empty() ? std::string("仅托盘入口") : activeHotkey_);
    ImGui::TextUnformatted(activeLine.c_str());
    if (!hotkeyNotice_.empty()) {
        DrawWrappedColoredText(palette.textMuted, hotkeyNotice_.c_str());
    }
    DrawWrappedColoredText(palette.textMuted, "系统冲突时自动启用精准接管或备用组合，并始终保留系统托盘入口。");
    EndArticleCard(dpiScale);

    if (DrawOutlinedButton("恢复默认设置…", palette, dpiScale, false, hasWallpaper)) {
        pendingModal_ = ConfirmModalKind::ResetDefaults;
        modalTitle_ = "恢复默认设置？";
        modalDetail_ = "保留历史与已设置壁纸，重置上限（500 条 / 256 MiB）、外观开关、隐私配置和快捷键（Win+V）。";
    }
}

void SettingsWindow::RenderAboutTab(const UiThemePalette& palette, float dpiScale, bool hasWallpaper) {
    ImGui::TextColored(palette.textPrimary, "关于");
    ImGui::Dummy(ImVec2(0.0f, 6.0f * dpiScale));

    BeginArticleCard("##card_about", palette, dpiScale, hasWallpaper);
    ImGui::TextColored(palette.textPrimary, "QuickClip");
    ImGui::Spacing();
    ImGui::TextUnformatted("Windows 本地剪贴板历史管理器");
    ImGui::Text("软件版本 v%s · 数据结构 v%d（SQLite3）", QUICKCLIP_VERSION_STRING, storage::kSupportedSchemaVersion);
    ImGui::Spacing();
    ImGui::TextWrapped("受管数据目录：%s", dataDirDisplay_.c_str());
    ImGui::TextWrapped("当前唤出方式：%s", activeHotkey_.empty() ? "仅系统托盘" : activeHotkey_.c_str());
    if (!hotkeyNotice_.empty()) {
        ImGui::TextColored(palette.textMuted, "热键状态：%s", hotkeyNotice_.c_str());
    }
    ImGui::Spacing();
    DrawWrappedColoredText(palette.textMuted, "所有历史数据、缓存与界面壁纸均保存在用户目录，与安装目录分离，不上传云端。");
    EndArticleCard(dpiScale);
}

void SettingsWindow::RenderConfirmModal(const UiThemePalette& palette, float dpiScale) {
    if (pendingModal_ != ConfirmModalKind::None) {
        activeModal_ = pendingModal_;
        pendingModal_ = ConfirmModalKind::None;
        ImGui::OpenPopup("QuickClipConfirmDialog");
    }

    ImGui::PushStyleColor(ImGuiCol_Border, palette.settingsInputBorder);
    if (ImGui::BeginPopupModal("QuickClipConfirmDialog", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(palette.textPrimary, "%s", modalTitle_.c_str());
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::PushTextWrapPos(380.0f * dpiScale);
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
}

}  // namespace quickclip::ui
