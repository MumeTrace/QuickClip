/**
 * @file main_window.cpp
 * @brief 剪贴板主历史列表界面实现（Material Design 3 + 玻璃拟态 + 切换动画）
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "ui/main_window.h"

#include <imgui.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace quickclip::ui {

namespace {

std::string FormatByteSize(std::uint64_t bytes) {
    char buf[64]{};
    if (bytes < 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KiB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    }
    return std::string(buf);
}

/**
 * @brief 绘制 M3 全圆角胶囊微标签（非按钮控件，不抢占点击与键盘焦点）
 */
void DrawBadgePill(const char* text, const ImVec4& bgColor, const ImVec4& textColor, float dpiScale) {
    const ImVec2 textSize = ImGui::CalcTextSize(text);
    const ImVec2 pad(7.0f * dpiScale, 2.0f * dpiScale);
    const ImVec2 pillSize(textSize.x + pad.x * 2.0f, textSize.y + pad.y * 2.0f);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 maxPos(pos.x + pillSize.x, pos.y + pillSize.y);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, maxPos, ImGui::ColorConvertFloat4ToU32(bgColor), pillSize.y * 0.5f);
    dl->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y), ImGui::ColorConvertFloat4ToU32(textColor), text);
    ImGui::Dummy(pillSize);
}

/**
 * @brief 在指定矩形内居中绘制单行状态文字（裁剪防止越界）
 */
void DrawCenteredTextInRect(ImDrawList* dl,
                            const ImVec2& rectMin,
                            const ImVec2& rectMax,
                            const ImVec4& color,
                            const char* text) {
    if (dl == nullptr || text == nullptr) {
        return;
    }
    const ImVec2 txtSz = ImGui::CalcTextSize(text);
    const float x = rectMin.x + std::max(2.0f, ((rectMax.x - rectMin.x) - txtSz.x) * 0.5f);
    const float y = rectMin.y + std::max(1.0f, ((rectMax.y - rectMin.y) - txtSz.y) * 0.5f);
    dl->PushClipRect(rectMin, rectMax, true);
    dl->AddText(ImVec2(x, y), ImGui::ColorConvertFloat4ToU32(color), text);
    dl->PopClipRect();
}

const char* KindBadgeLabel(const core::ClipSummary& item) noexcept {
    switch (item.kind) {
        case core::ClipKind::Image:
            return "图片";
        case core::ClipKind::File:
            if (item.assetCount <= 1U && item.primaryAssetFormat == "archive") {
                return "压缩包";
            }
            return "文件";
        case core::ClipKind::Text:
        default:
            return "文本";
    }
}

ImVec4 LerpColor(const ImVec4& a, const ImVec4& b, float t) noexcept {
    const float k = std::clamp(t, 0.0f, 1.0f);
    return ImVec4(
        a.x + (b.x - a.x) * k,
        a.y + (b.y - a.y) * k,
        a.z + (b.z - a.z) * k,
        a.w + (b.w - a.w) * k);
}

ImVec4 WithSurfaceAlpha(ImVec4 color, bool hasWallpaper, float wallpaperAlpha) noexcept {
    if (hasWallpaper) {
        color.w = wallpaperAlpha;
    }
    return color;
}

}  // namespace

MainWindow::MainWindow(storage::SqliteStorage& storage, MainWindowActions actions)
    : storage_(storage), actions_(std::move(actions)) {}

void MainWindow::SetThumbnailCache(ImageThumbnailCache* thumbnailCache) noexcept {
    thumbnailCache_ = thumbnailCache;
}

void MainWindow::SetWallpaper(WallpaperManager* wallpaperManager, const core::WallpaperConfig& config) {
    wallpaperManager_ = wallpaperManager;
    wallpaperConfig_ = config;
}

void MainWindow::MarkDirty() noexcept {
    dirty_ = true;
}

void MainWindow::OnWindowShown() noexcept {
    dirty_ = true;
    focusSearchNextFrame_ = true;
    PlayEnterTransition(0.0f);
}

void MainWindow::PlayEnterTransition(float direction) noexcept {
    const std::uint64_t duration = (std::fabs(direction) > 0.1f) ? 260ULL : 190ULL;
    enterTransition_.ArmOnNextFrame(duration, direction);
}

void MainWindow::SetHotkeyStatus(std::string activeHotkey, std::string conflictNotice) {
    activeHotkey_ = std::move(activeHotkey);
    hotkeyNotice_ = std::move(conflictNotice);
}

void MainWindow::ShowStatusBanner(std::string statusMessage, bool isWarning) {
    statusBanner_ = std::move(statusMessage);
    statusBannerWarning_ = isWarning;
    statusBannerArmed_ = !statusBanner_.empty();
    statusBannerStartMs_ = 0ULL;
    statusBannerExpireMs_ = 0ULL;
}

bool MainWindow::HasActiveModal() const noexcept {
    return clearModalOpen_ || openClearModalRequested_ || detailModalOpen_ || openDetailModalRequested_;
}

void MainWindow::SyncFromStorage() {
    RefreshData();
}

void MainWindow::SetSearchQuery(std::string_view query) {
    searchBuffer_.fill('\0');
    const std::size_t copyLen = std::min(query.size(), searchBuffer_.size() - 1U);
    if (copyLen > 0U) {
        std::memcpy(searchBuffer_.data(), query.data(), copyLen);
    }
    pageIndex_ = 0;
    dirty_ = true;
}

std::optional<core::ClipKind> MainWindow::CurrentKindFilter() const noexcept {
    switch (activeTab_) {
        case ClipCategoryTab::Text:
            return core::ClipKind::Text;
        case ClipCategoryTab::Image:
            return core::ClipKind::Image;
        case ClipCategoryTab::File:
            return core::ClipKind::File;
        case ClipCategoryTab::All:
        default:
            return std::nullopt;
    }
}

void MainWindow::RefreshData() {
    const std::string_view query(searchBuffer_.data());
    const auto kindFilter = CurrentKindFilter();
    items_ = storage_.ListSummaries(query, kPageSize, pageIndex_ * kPageSize, kindFilter);
    stats_ = storage_.GetStats();

    if (items_.empty() && pageIndex_ > 0) {
        --pageIndex_;
        items_ = storage_.ListSummaries(query, kPageSize, pageIndex_ * kPageSize, kindFilter);
    }

    if (items_.empty()) {
        selectedClipId_ = 0;
    } else {
        const auto found = std::find_if(items_.begin(), items_.end(), [this](const core::ClipSummary& item) {
            return item.id == selectedClipId_;
        });
        if (found == items_.end()) {
            selectedClipId_ = items_.front().id;
        }
    }

    dirty_ = false;
}

bool MainWindow::DrawSettingsGearButton(const UiThemePalette& palette,
                                        float dpiScale,
                                        std::uint64_t nowUs,
                                        float dtSec,
                                        bool& hasActiveAnim) {
    const float btnSize = 28.0f * dpiScale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##gear_settings_btn", ImVec2(btnSize, btnSize));
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();

    const float hoverT = gearHoverAnim_.Step((hovered || active) ? 1.0f : 0.0f, dtSec, 18.0f, 0.004f, hasActiveAnim);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 center(pos.x + btnSize * 0.5f, pos.y + btnSize * 0.5f);
    const float radius = btnSize * 0.5f;

    if (hoverT > 0.01f) {
        ImVec4 bg = active ? palette.cardSelectedBg : palette.iconHoverBg;
        bg.w *= hoverT;
        const float r = radius * (0.72f + 0.28f * hoverT);
        dl->AddCircleFilled(center, r, ImGui::ColorConvertFloat4ToU32(bg), 28);
        ImVec4 rim = palette.glassRimHighlight;
        rim.w *= hoverT;
        dl->AddCircle(center, r - 0.5f, ImGui::ColorConvertFloat4ToU32(rim), 28, 1.0f);
    }

    const ImU32 gearColor = ImGui::ColorConvertFloat4ToU32(LerpColor(palette.iconColor, palette.brandBlue, hoverT));
    constexpr int kTeeth = 8;
    const float innerR = 5.2f * dpiScale;
    const float outerR = 8.0f * dpiScale;
    constexpr float kPi = 3.1415926535f;
    // 悬停时齿轮轻转 22.5 度，细腻自然
    const float spinRad = hoverT * (kPi / 8.0f);

    for (int i = 0; i < kTeeth; ++i) {
        const float angle = spinRad + (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kTeeth);
        const float c = std::cos(angle);
        const float s = std::sin(angle);
        const ImVec2 p0(center.x + c * (innerR - 0.4f * dpiScale), center.y + s * (innerR - 0.4f * dpiScale));
        const ImVec2 p1(center.x + c * outerR, center.y + s * outerR);
        dl->AddLine(p0, p1, gearColor, 2.2f * dpiScale);
    }
    dl->AddCircle(center, innerR, gearColor, 20, 2.1f * dpiScale);

    if (clicked) {
        ripple_.Trigger(center, btnSize * 1.15f, nowUs, 260ULL);
    }
    if (hovered) {
        DrawGlassTooltip(palette, dpiScale, "打开设置中心");
    }
    return clicked;
}

bool MainWindow::DrawCloseWindowButton(const UiThemePalette& palette,
                                       float dpiScale,
                                       std::uint64_t nowUs,
                                       float dtSec,
                                       bool& hasActiveAnim) {
    const float btnSize = 28.0f * dpiScale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##close_main_btn", ImVec2(btnSize, btnSize));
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

    const ImU32 crossCol = ImGui::ColorConvertFloat4ToU32(LerpColor(palette.iconColor, palette.dangerText, hoverT));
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

void MainWindow::DrawCategoryTabs(const UiThemePalette& palette,
                                  float dpiScale,
                                  const ImVec2& winMin,
                                  const ImVec2& winMax,
                                  const WallpaperTextureView& wpView,
                                  std::uint64_t nowUs,
                                  float dtSec,
                                  bool& hasActiveAnim) {
    static constexpr const char* kLabels[4] = {"全部", "文本", "图片", "文件"};
    static constexpr ClipCategoryTab kTabs[4] = {
        ClipCategoryTab::All,
        ClipCategoryTab::Text,
        ClipCategoryTab::Image,
        ClipCategoryTab::File
    };

    const float availWidth = ImGui::GetContentRegionAvail().x;
    const float trackHeight = 36.0f * dpiScale;
    const float innerPad = 3.0f * dpiScale;
    const ImVec2 trackMin = ImGui::GetCursorScreenPos();
    const ImVec2 trackMax(trackMin.x + availWidth, trackMin.y + trackHeight);
    const float pillRadius = trackHeight * 0.5f;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec4 trackTint = palette.listBg;
    trackTint.w = wpView.ready ? 0.64f : 0.92f;
    WallpaperManager::DrawGlassPanel(
        dl, trackMin, trackMax, winMin, winMax, wpView, wallpaperConfig_, palette, trackTint, palette.cardBorder, pillRadius, 1.0f);

    const float innerWidth = std::max(80.0f, availWidth - innerPad * 2.0f);
    const float segW = innerWidth / 4.0f;
    const float segH = trackHeight - innerPad * 2.0f;
    const int curIdx = static_cast<int>(activeTab_);

    // 连续可打断阻尼插值：连点多个分类胶囊无跳变，满帧贴合刷新率
    const float visualIdx = tabIndicatorPos_.Step(static_cast<float>(curIdx), dtSec, 18.0f, 0.002f, hasActiveAnim);
    const ImVec2 indicatorMin(trackMin.x + innerPad + visualIdx * segW, trackMin.y + innerPad);
    const ImVec2 indicatorMax(indicatorMin.x + segW, indicatorMin.y + segH);
    const float indicatorRadius = segH * 0.5f;

    dl->AddRectFilled(indicatorMin, indicatorMax, ImGui::ColorConvertFloat4ToU32(palette.brandBlue), indicatorRadius);
    if (!palette.isHighContrast) {
        dl->AddLine(
            ImVec2(indicatorMin.x + indicatorRadius, indicatorMin.y + 1.0f),
            ImVec2(indicatorMax.x - indicatorRadius, indicatorMin.y + 1.0f),
            ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, 0.35f)),
            1.0f);
    }

    for (int i = 0; i < 4; ++i) {
        const ImVec2 segMin(trackMin.x + innerPad + static_cast<float>(i) * segW, trackMin.y + innerPad);
        const ImVec2 segMax(segMin.x + segW, segMin.y + segH);
        ImGui::SetCursorScreenPos(segMin);
        ImGui::PushID(1000 + i);
        const bool clicked = ImGui::InvisibleButton("##cat_tab", ImVec2(segW, segH));
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();

        const float closeness = std::clamp(1.0f - std::fabs(visualIdx - static_cast<float>(i)), 0.0f, 1.0f);
        if (closeness < 0.5f && hovered) {
            dl->AddRectFilled(segMin, segMax, ImGui::ColorConvertFloat4ToU32(palette.brandBlueHoverBg), indicatorRadius);
        }

        const ImVec4 textColor = LerpColor(palette.textPrimary, palette.onAccentText, closeness);
        DrawCenteredTextInRect(dl, segMin, segMax, textColor, kLabels[i]);

        if (clicked) {
            ripple_.Trigger(ImGui::GetMousePos(), segW * 0.85f, nowUs, 260ULL);
            if (activeTab_ != kTabs[i]) {
                activeTab_ = kTabs[i];
                pageIndex_ = 0;
                dirty_ = true;
            }
        }
    }

    ImGui::SetCursorScreenPos(ImVec2(trackMin.x, trackMax.y + 6.0f * dpiScale));
}

void MainWindow::OpenDetailPreview(std::int64_t clipId) {
    detailPreviewItem_ = storage_.GetById(clipId);
    if (detailPreviewItem_.has_value()) {
        openDetailModalRequested_ = true;
    } else {
        ShowStatusBanner("该条目已不存在", true);
    }
}

void MainWindow::DrawDetailPreviewPopup(const UiThemePalette& palette, float dpiScale) {
    if (openDetailModalRequested_) {
        ImGui::OpenPopup("条目详情预览");
        openDetailModalRequested_ = false;
    }

    detailModalOpen_ = false;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float modalW = std::min(332.0f * dpiScale, std::max(260.0f * dpiScale, vp->WorkSize.x - 24.0f * dpiScale));
    const float modalH = std::min(360.0f * dpiScale, std::max(240.0f * dpiScale, vp->WorkSize.y - 40.0f * dpiScale));
    ImGui::SetNextWindowSize(ImVec2(modalW, modalH), ImGuiCond_Appearing);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * dpiScale);
    if (ImGui::BeginPopupModal("条目详情预览", nullptr, ImGuiWindowFlags_NoCollapse)) {
        detailModalOpen_ = true;
        if (!detailPreviewItem_.has_value()) {
            ImGui::TextColored(palette.textMuted, "无可用预览内容");
        } else {
            const auto& item = *detailPreviewItem_;
            ImGui::PushStyleColor(ImGuiCol_Text, palette.textMuted);
            ImGui::TextWrapped("体积：%s · %s",
                               FormatByteSize(item.bytes).c_str(),
                               item.pinned ? "已置顶" : "普通条目");
            ImGui::PopStyleColor();
            ImGui::Separator();

            const float footerH = 42.0f * dpiScale;
            ImGui::BeginChild("##detail_scroll", ImVec2(0.0f, -footerH),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
            ImGui::PushTextWrapPos(0.0f);
            if (item.kind == core::ClipKind::Text) {
                ImGui::TextUnformatted(item.body.c_str(), item.body.c_str() + item.body.size());
            } else if (item.kind == core::ClipKind::Image) {
                if (!item.assets.empty()) {
                    const auto& asset = item.assets.front();
                    ImGui::TextUnformatted(asset.displayName.c_str());
                    ImGui::Spacing();
                    if (thumbnailCache_ != nullptr) {
                        const auto view = thumbnailCache_->GetOrRequest(item.id, asset.relpath, asset.format);
                        if (view.state == ThumbnailState::Ready && view.srv != nullptr && view.width > 0 && view.height > 0) {
                            const ImVec2 avail = ImGui::GetContentRegionAvail();
                            const float boxW = std::max(64.0f, avail.x - 4.0f);
                            const float boxH = std::max(64.0f, avail.y - 4.0f);
                            const float scale = std::min(boxW / static_cast<float>(view.width),
                                                         boxH / static_cast<float>(view.height));
                            const float clampedScale = std::min(scale, 2.0f);
                            const float drawW = static_cast<float>(view.width) * clampedScale;
                            const float drawH = static_cast<float>(view.height) * clampedScale;
                            if (boxW > drawW) {
                                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (boxW - drawW) * 0.5f);
                            }
                            const ImVec2 imgPos = ImGui::GetCursorScreenPos();
                            const ImVec2 imgMax(imgPos.x + drawW, imgPos.y + drawH);
                            ImGui::GetWindowDrawList()->AddImageRounded(
                                reinterpret_cast<ImTextureID>(view.srv),
                                imgPos,
                                imgMax,
                                ImVec2(0, 0),
                                ImVec2(1, 1),
                                IM_COL32(255, 255, 255, 255),
                                6.0f * dpiScale);
                            ImGui::GetWindowDrawList()->AddRect(
                                imgPos, imgMax, ImGui::ColorConvertFloat4ToU32(palette.cardBorder), 6.0f * dpiScale);
                            ImGui::Dummy(ImVec2(drawW, drawH));
                        } else if (view.state == ThumbnailState::Missing) {
                            ImGui::PushStyleColor(ImGuiCol_Text, palette.dangerText);
                            ImGui::TextWrapped("原图缓存文件已缺失");
                            ImGui::PopStyleColor();
                        } else {
                            ImGui::PushStyleColor(ImGuiCol_Text, palette.textMuted);
                            ImGui::TextWrapped("正在加载预览...");
                            ImGui::PopStyleColor();
                        }
                    }
                }
            } else if (item.kind == core::ClipKind::File) {
                ImGui::TextColored(palette.textPrimary, "共包含 %zu 个文件成员：", item.assets.size());
                ImGui::Spacing();
                for (std::size_t i = 0; i < item.assets.size(); ++i) {
                    const auto& member = item.assets[i];
                    const std::string line =
                        std::to_string(i + 1U) + ". " +
                        (member.format == "archive" ? "[压缩包] " : "[文件] ") +
                        member.displayName + " (" + FormatByteSize(member.bytes) + ")";
                    ImGui::TextUnformatted(line.c_str());
                }
            }
            ImGui::PopTextWrapPos();
            ImGui::EndChild();

            ImGui::Spacing();
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 16.0f * dpiScale);
            if (ImGui::Button("关闭 (Esc)") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                detailPreviewItem_.reset();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, palette.brandBlue);
            ImGui::PushStyleColor(ImGuiCol_Text, palette.onAccentText);
            if (ImGui::Button("复制并粘贴")) {
                const std::int64_t id = item.id;
                detailPreviewItem_.reset();
                ImGui::CloseCurrentPopup();
                CommitSelection(id, true);
            }
            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar(1);
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(1);
}

void MainWindow::DrawHistoryCard(std::size_t index,
                                 const core::ClipSummary& item,
                                 const UiThemePalette& palette,
                                 float dpiScale,
                                 const ImVec2& winMin,
                                 const ImVec2& winMax,
                                 const WallpaperTextureView& wpView,
                                 std::uint64_t nowUs,
                                 float dtSec,
                                 bool& hasActiveAnim) {
    ImGui::PushID(static_cast<int>(item.id & 0x7FFFFFFFLL));
    ImGui::PushID(static_cast<int>((item.id >> 31) & 0x7FFFFFFFLL));

    const bool isSelected = (item.id == selectedClipId_);
    const bool isExpanded = (item.kind == core::ClipKind::File && expandedFileMembers_.contains(item.id));
    const bool hasWallpaper = wpView.ready && wpView.srv != nullptr;

    // 图片卡片留足缩略图与上下内边距空间，避免预览框顶边
    float cardHeight = (item.kind == core::ClipKind::Image) ? (96.0f * dpiScale) : (86.0f * dpiScale);
    if (isExpanded) {
        const std::size_t memberRows = std::min<std::size_t>(expandedFileMembers_[item.id].size(), 8U);
        cardHeight += (12.0f + static_cast<float>(memberRows) * 20.0f) * dpiScale;
    }

    if (isSelected && scrollToSelected_) {
        ImGui::SetScrollHereY(0.5f);
        scrollToSelected_ = false;
    }

    // 显式启用 AlwaysUseWindowPadding，确保透明玻璃卡片保持均匀的内边距
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * dpiScale, 9.0f * dpiScale));

    ImGui::BeginChild("##card",
                      ImVec2(0.0f, cardHeight),
                      ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const ImVec2 cardMin = ImGui::GetWindowPos();
    const ImVec2 cardSize = ImGui::GetWindowSize();
    const ImVec2 cardMax(cardMin.x + cardSize.x, cardMin.y + cardSize.y);
    const bool cardHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    ImDrawList* cardDl = ImGui::GetWindowDrawList();

    // 卡片悬停与选中平滑过渡，鼠标划过列表柔和渐变
    float& hoverWeight = cardHoverBlend_[item.id];
    const float targetHover = (cardHovered || isSelected) ? 1.0f : 0.0f;
    const float diffHover = targetHover - hoverWeight;
    if (std::fabs(diffHover) <= 0.004f) {
        hoverWeight = targetHover;
    } else {
        hoverWeight += diffHover * (1.0f - std::exp(-16.0f * std::clamp(dtSec, 0.001f, 0.050f)));
        if (std::fabs(targetHover - hoverWeight) <= 0.004f) {
            hoverWeight = targetHover;
        } else {
            hasActiveAnim = true;
        }
    }

    ImVec4 baseGlass = palette.cardBg;
    ImVec4 hoverGlass = isSelected ? palette.cardSelectedBg : palette.brandBlueHoverBg;
    if (hasWallpaper) {
        baseGlass.w = 0.70f;
        hoverGlass.w = isSelected ? 0.82f : 0.78f;
    }
    const ImVec4 glassTint = LerpColor(baseGlass, hoverGlass, hoverWeight);
    const ImVec4 cardBorder = item.assetMissing
                                  ? palette.dangerText
                                  : LerpColor(palette.cardBorder, palette.brandBlue, isSelected ? 1.0f : hoverWeight * 0.75f);

    WallpaperManager::DrawGlassPanel(
        cardDl,
        cardMin,
        cardMax,
        winMin,
        winMax,
        wpView,
        wallpaperConfig_,
        palette,
        glassTint,
        cardBorder,
        12.0f * dpiScale,
        isSelected ? 1.6f : (1.0f + 0.35f * hoverWeight));

    if (isSelected) {
        cardDl->AddRectFilled(
            ImVec2(cardMin.x + 2.5f * dpiScale, cardMin.y + 10.0f * dpiScale),
            ImVec2(cardMin.x + 5.5f * dpiScale, cardMax.y - 10.0f * dpiScale),
            ImGui::ColorConvertFloat4ToU32(palette.brandBlue),
            2.0f * dpiScale);
    }

    // 卡片第一行：先计算右侧操作按钮总宽，避免左侧徽章与体积挤占按钮或超出右边框
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(5.0f * dpiScale, 1.5f * dpiScale));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);

    const bool showExpandBtn = (item.kind == core::ClipKind::File && item.assetCount > 1U);
    const char* expandLabel = isExpanded ? "收起" : "展开";
    const char* pinLabel = item.pinned ? "取消" : "置顶";
    const float btnPadW = 10.0f * dpiScale;
    const float btnGap = 3.0f * dpiScale;
    const float expandW = showExpandBtn ? (ImGui::CalcTextSize(expandLabel).x + btnPadW + btnGap) : 0.0f;
    const float detailW = ImGui::CalcTextSize("详").x + btnPadW;
    const float pinW = ImGui::CalcTextSize(pinLabel).x + btnPadW;
    const float copyW = ImGui::CalcTextSize("复制").x + btnPadW;
    const float delW = ImGui::CalcTextSize("删").x + btnPadW;
    const float actionsWidth = expandW + detailW + pinW + copyW + delW + btnGap * 3.0f;
    const float contentRightLocal = ImGui::GetWindowContentRegionMax().x;
    const float actionsStartLocal = std::max(ImGui::GetCursorPosX(), contentRightLocal - actionsWidth);

    // 左侧标签与体积（空间充足时显示体积，紧凑时不挤占操作按钮）
    DrawBadgePill(KindBadgeLabel(item), palette.brandBlueHoverBg, palette.brandBlue, dpiScale);

    if (item.pinned) {
        ImGui::SameLine(0.0f, 4.0f * dpiScale);
        DrawBadgePill("置顶", palette.pinBadgeBg, palette.pinBadgeText, dpiScale);
    }
    if (item.assetMissing) {
        ImGui::SameLine(0.0f, 4.0f * dpiScale);
        DrawBadgePill("失效", palette.dangerBg, palette.dangerText, dpiScale);
    }

    const std::string sizeText = FormatByteSize(item.bytes);
    const float sizeW = ImGui::CalcTextSize(sizeText.c_str()).x;
    ImGui::SameLine(0.0f, 6.0f * dpiScale);
    if (ImGui::GetCursorPosX() + sizeW + 4.0f * dpiScale <= actionsStartLocal) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(palette.textMuted, "%s", sizeText.c_str());
    }

    ImGui::SameLine();
    ImGui::SetCursorPosX(actionsStartLocal);

    bool actionButtonClicked = false;
    bool actionButtonHovered = false;
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette.brandBlueHoverBg);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.cardSelectedBg);
    ImGui::PushStyleColor(ImGuiCol_Text, palette.textMuted);

    if (showExpandBtn) {
        if (ImGui::SmallButton(expandLabel)) {
            actionButtonClicked = true;
            if (isExpanded) {
                expandedFileMembers_.erase(item.id);
            } else {
                const auto fullOpt = storage_.GetById(item.id);
                if (fullOpt.has_value()) {
                    expandedFileMembers_[item.id] = fullOpt->assets;
                }
            }
        }
        actionButtonHovered = actionButtonHovered || ImGui::IsItemHovered();
        ImGui::SameLine(0.0f, btnGap);
    }

    if (ImGui::SmallButton("详")) {
        actionButtonClicked = true;
        selectedClipId_ = item.id;
        OpenDetailPreview(item.id);
    }
    if (ImGui::IsItemHovered()) {
        actionButtonHovered = true;
        DrawGlassTooltip(palette, dpiScale, "查看完整详情");
    }
    ImGui::SameLine(0.0f, btnGap);

    if (ImGui::SmallButton(pinLabel)) {
        actionButtonClicked = true;
        if (storage_.SetPinned(item.id, !item.pinned)) {
            dirty_ = true;
        }
    }
    actionButtonHovered = actionButtonHovered || ImGui::IsItemHovered();
    ImGui::SameLine(0.0f, btnGap);

    if (ImGui::SmallButton("复制")) {
        actionButtonClicked = true;
        selectedClipId_ = item.id;
        CommitSelection(item.id, false);
    }
    actionButtonHovered = actionButtonHovered || ImGui::IsItemHovered();
    ImGui::SameLine(0.0f, btnGap);

    ImGui::PushStyleColor(ImGuiCol_Text, palette.dangerText);
    if (ImGui::SmallButton("删")) {
        actionButtonClicked = true;
        DeleteItemAt(index);
    }
    actionButtonHovered = actionButtonHovered || ImGui::IsItemHovered();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(3);

    // 正文 / 图片缩略图 / 文件摘要区（窗口局部换行 + 内容裁剪矩形，不超出卡片四边）
    ImGui::Dummy(ImVec2(0.0f, 3.0f * dpiScale));
    const ImVec2 bodyStart = ImGui::GetCursorScreenPos();
    const ImVec2 bodyAvail = ImGui::GetContentRegionAvail();
    const ImVec2 bodyMax(bodyStart.x + std::max(1.0f, bodyAvail.x), bodyStart.y + std::max(1.0f, bodyAvail.y));
    const bool bodyVisible = ImGui::IsRectVisible(bodyStart, bodyMax);

    cardDl->PushClipRect(bodyStart, bodyMax, true);
    ImGui::PushTextWrapPos(0.0f);

    if (item.kind == core::ClipKind::Image) {
        const float thumbBoxH = std::clamp(bodyAvail.y - 2.0f * dpiScale, 32.0f * dpiScale, 48.0f * dpiScale);
        const float thumbBoxW = std::clamp(thumbBoxH * 1.55f, 56.0f * dpiScale, std::max(56.0f * dpiScale, bodyAvail.x * 0.34f));
        const ImVec2 thumbMin = bodyStart;
        const ImVec2 thumbMax(thumbMin.x + thumbBoxW, thumbMin.y + thumbBoxH);

        ThumbnailView thumbView;
        if (item.assetMissing) {
            thumbView.state = ThumbnailState::Missing;
        } else if (bodyVisible && thumbnailCache_ != nullptr) {
            thumbView = thumbnailCache_->GetOrRequest(item.id, item.primaryAssetRelpath, item.primaryAssetFormat);
        }

        if (thumbView.state == ThumbnailState::Ready && thumbView.srv != nullptr &&
            thumbView.width > 0 && thumbView.height > 0) {
            cardDl->AddRectFilled(thumbMin, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.listBg), 7.0f * dpiScale);
            const float padImg = 2.0f * dpiScale;
            const float innerW = std::max(1.0f, thumbBoxW - padImg * 2.0f);
            const float innerH = std::max(1.0f, thumbBoxH - padImg * 2.0f);
            const float scale = std::min(innerW / static_cast<float>(thumbView.width),
                                         innerH / static_cast<float>(thumbView.height));
            const float drawW = static_cast<float>(thumbView.width) * scale;
            const float drawH = static_cast<float>(thumbView.height) * scale;
            const ImVec2 imgMin(thumbMin.x + (thumbBoxW - drawW) * 0.5f, thumbMin.y + (thumbBoxH - drawH) * 0.5f);
            const ImVec2 imgMax(imgMin.x + drawW, imgMin.y + drawH);
            cardDl->PushClipRect(thumbMin, thumbMax, true);
            cardDl->AddImageRounded(reinterpret_cast<ImTextureID>(thumbView.srv), imgMin, imgMax, ImVec2(0, 0), ImVec2(1, 1),
                                    IM_COL32(255, 255, 255, 255), 5.0f * dpiScale);
            cardDl->PopClipRect();
            cardDl->AddRect(thumbMin, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.cardBorder), 7.0f * dpiScale);
        } else if (thumbView.state == ThumbnailState::Missing) {
            cardDl->AddRectFilled(thumbMin, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.dangerBg), 7.0f * dpiScale);
            cardDl->AddRect(thumbMin, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.dangerText), 7.0f * dpiScale);
            DrawCenteredTextInRect(cardDl, thumbMin, thumbMax, palette.dangerText, "已失效");
        } else {
            cardDl->AddRectFilled(thumbMin, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.listBg), 7.0f * dpiScale);
            cardDl->AddRect(thumbMin, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.cardBorder), 7.0f * dpiScale);
            DrawCenteredTextInRect(cardDl, thumbMin, thumbMax, palette.textMuted, "加载中");
        }

        const float textX = thumbMax.x + 10.0f * dpiScale;
        ImGui::SetCursorScreenPos(ImVec2(textX, thumbMin.y + 2.0f * dpiScale));
        if (thumbView.state == ThumbnailState::Missing) {
            ImGui::PushStyleColor(ImGuiCol_Text, palette.dangerText);
            ImGui::TextWrapped("原图缓存已失效（可删除）");
            ImGui::PopStyleColor();
        } else {
            const std::string title = TruncateUtf8GraphemeSafe(item.previewText, 48U, 2U);
            ImGui::PushStyleColor(ImGuiCol_Text, palette.textPrimary);
            ImGui::TextUnformatted(title.c_str());
            ImGui::PopStyleColor();
        }
    } else if (item.kind == core::ClipKind::File) {
        if (item.assetMissing) {
            ImGui::PushStyleColor(ImGuiCol_Text, palette.dangerText);
            ImGui::TextWrapped("文件缓存已失效（不可回填，可删除）");
            ImGui::PopStyleColor();
        } else {
            const std::string display = TruncateUtf8GraphemeSafe(item.previewText, 64U, 2U);
            ImGui::PushStyleColor(ImGuiCol_Text, palette.textPrimary);
            ImGui::TextUnformatted(display.c_str());
            ImGui::PopStyleColor();
        }

        if (isExpanded) {
            const auto expIt = expandedFileMembers_.find(item.id);
            if (expIt != expandedFileMembers_.end()) {
                ImGui::SetCursorScreenPos(ImVec2(bodyStart.x, bodyStart.y + 40.0f * dpiScale));
                ImGui::Separator();
                std::size_t shown = 0;
                for (const auto& member : expIt->second) {
                    if (shown >= 8U) {
                        break;
                    }
                    const std::string line =
                        std::string(member.format == "archive" ? "[压缩包] " : "[文件] ") +
                        TruncateUtf8GraphemeSafe(member.displayName, 36U, 1U) + " (" + FormatByteSize(member.bytes) + ")";
                    ImGui::PushStyleColor(ImGuiCol_Text, palette.textMuted);
                    ImGui::TextUnformatted(line.c_str());
                    ImGui::PopStyleColor();
                    ++shown;
                }
            }
        }
    } else {
        const std::string clampedPreview = TruncateUtf8GraphemeSafe(item.previewText, 76U, 2U);
        ImGui::PushStyleColor(ImGuiCol_Text, palette.textPrimary);
        ImGui::TextUnformatted(clampedPreview.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::PopTextWrapPos();
    cardDl->PopClipRect();

    if (!actionButtonClicked && !actionButtonHovered && cardHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        ripple_.Trigger(ImGui::GetMousePos(), cardSize.x * 0.45f, nowUs, 260ULL);
        selectedClipId_ = item.id;
        CommitSelection(item.id, true);
    }

    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);

    ImGui::PopID();
    ImGui::PopID();
}

void MainWindow::CommitSelection(std::int64_t clipId, bool autoPaste) {
    if (clipId == 0 || !actions_.onCommitClip) {
        return;
    }

    const clipboard::PasteOutcome outcome = actions_.onCommitClip(clipId, autoPaste);
    switch (outcome) {
        case clipboard::PasteOutcome::WriteFailed:
            ShowStatusBanner("写回剪贴板失败（正被占用），已保留当前选择", true);
            break;
        case clipboard::PasteOutcome::CopiedOnly:
            ShowStatusBanner("已复制到系统剪贴板", false);
            if (actions_.onHideWindow) {
                actions_.onHideWindow();
            }
            break;
        case clipboard::PasteOutcome::CopiedAndPasteSent:
            ShowStatusBanner("已写回并发送粘贴", false);
            if (actions_.onHideWindow) {
                actions_.onHideWindow();
            }
            break;
        case clipboard::PasteOutcome::CopiedManualPasteRequired:
            ShowStatusBanner("已写回剪贴板，请手动按 Ctrl+V 粘贴", true);
            if (actions_.onHideWindow) {
                actions_.onHideWindow();
            }
            break;
    }
}

void MainWindow::DeleteItemAt(std::size_t index) {
    if (index >= items_.size()) {
        return;
    }

    const std::int64_t targetId = items_[index].id;
    std::int64_t nextSelectedId = 0;
    if (index + 1 < items_.size()) {
        nextSelectedId = items_[index + 1].id;
    } else if (index > 0) {
        nextSelectedId = items_[index - 1].id;
    }

    if (storage_.DeleteById(targetId)) {
        expandedFileMembers_.erase(targetId);
        if (thumbnailCache_ != nullptr) {
            thumbnailCache_->Invalidate(targetId);
        }
        if (selectedClipId_ == targetId) {
            selectedClipId_ = nextSelectedId;
        }
        ShowStatusBanner("已删除所选记录", false);
        dirty_ = true;
    }
}

void MainWindow::HandleKeyboardNavigation(bool imeComposing) {
    if (clearModalOpen_ || detailModalOpen_) {
        return;
    }

    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (actions_.onHideWindow) {
            actions_.onHideWindow();
        }
        return;
    }

    if (items_.empty()) {
        return;
    }

    std::size_t currentIndex = 0;
    for (std::size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].id == selectedClipId_) {
            currentIndex = i;
            break;
        }
    }

    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
        if (currentIndex + 1 < items_.size()) {
            selectedClipId_ = items_[currentIndex + 1].id;
            scrollToSelected_ = true;
        }
    } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
        if (currentIndex > 0) {
            selectedClipId_ = items_[currentIndex - 1].id;
            scrollToSelected_ = true;
        }
    } else if (!imeComposing &&
               (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
        CommitSelection(selectedClipId_, true);
    }
}

void MainWindow::Render(FrameRenderContext& ctx) {
    if (dirty_) {
        RefreshData();
    }

    const UiThemePalette fallbackPalette = ResolveThemePalette(core::ThemeMode::Light, false, false);
    const UiThemePalette& palette = (ctx.palette != nullptr) ? *ctx.palette : fallbackPalette;
    const float dpiScale = std::max(1.0f, ctx.dpiScale);

    if (statusBannerArmed_ && !statusBanner_.empty()) {
        statusBannerArmed_ = false;
        statusBannerStartMs_ = ctx.nowMs;
        statusBannerExpireMs_ = ctx.nowMs + kToastDurationMs;
    }

    float toastAlpha = 1.0f;
    if (!statusBanner_.empty() && statusBannerExpireMs_ > 0ULL) {
        if (ctx.nowMs >= statusBannerExpireMs_) {
            statusBanner_.clear();
            statusBannerStartMs_ = 0ULL;
            statusBannerExpireMs_ = 0ULL;
        } else {
            const std::uint64_t elapsed = (ctx.nowMs > statusBannerStartMs_) ? (ctx.nowMs - statusBannerStartMs_) : 0ULL;
            const std::uint64_t remaining = statusBannerExpireMs_ - ctx.nowMs;
            if (elapsed < 200ULL) {
                toastAlpha = EaseM3EmphasizedDecelerate(static_cast<float>(elapsed) / 200.0f);
                ctx.hasActiveAnimation = true;
            } else if (remaining < 260ULL) {
                toastAlpha = static_cast<float>(remaining) / 260.0f;
                ctx.hasActiveAnimation = true;
            } else {
                const std::uint64_t fadeStartMs = statusBannerExpireMs_ - 260ULL;
                if (ctx.requestedNextDeadlineMs == 0ULL || fadeStartMs < ctx.requestedNextDeadlineMs) {
                    ctx.requestedNextDeadlineMs = fadeStartMs;
                }
            }
        }
    }

    // 评估 M3 视图进场切换动画（微秒时钟 + 首帧起播，柔和上浮淡入）
    const float enterT = enterTransition_.Evaluate(ctx.nowUs, ctx.hasActiveAnimation);
    const float enterAlpha = 0.15f + 0.85f * enterT;
    const float enterLiftY = (1.0f - enterT) * 12.0f * dpiScale;

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 bodyPos(viewport->WorkPos.x + ctx.frameInsetLeft, viewport->WorkPos.y + ctx.frameInsetTop);
    const ImVec2 bodySize(
        std::max(120.0f, viewport->WorkSize.x - ctx.frameInsetLeft - ctx.frameInsetRight),
        std::max(120.0f, viewport->WorkSize.y - ctx.frameInsetTop - ctx.frameInsetBottom));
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
    if (wallpaperManager_ != nullptr && !wallpaperConfig_.fileName.empty()) {
        wpView = wallpaperManager_->GetTextureView(WallpaperSlot::Clipboard);
    }
    const bool hasWallpaper = wpView.ready && wpView.srv != nullptr;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, hasWallpaper ? ImVec4(0.0f, 0.0f, 0.0f, 0.0f) : palette.mainWindowBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, windowRounding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * dpiScale, 10.0f * dpiScale));
    ImGui::Begin("QuickClipMainRoot", nullptr, kRootFlags);

    const ImVec2 winMin = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();
    const ImVec2 winMax(winMin.x + winSize.x, winMin.y + winSize.y);
    ImDrawList* bgDl = ImGui::GetWindowDrawList();
    if (hasWallpaper) {
        WallpaperManager::DrawWallpaperWithScrim(bgDl, winMin, winMax, wpView, wallpaperConfig_, palette, windowRounding);
    }

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, enterAlpha);
    if (enterLiftY > 0.25f) {
        ImGui::Dummy(ImVec2(0.0f, enterLiftY));
    }

    // 1. 顶栏 M3 玻璃胶囊状态切换 + 拖拽区 + 圆形图标按钮（齿轮 / 隐藏）
    const bool paused = actions_.isPaused ? actions_.isPaused() : false;
    const char* statusBtnLabel = paused ? "已暂停记录" : "QuickClip · 正在记录";
    const float iconBtnW = 28.0f * dpiScale;
    const float rightIconsWidth = ctx.borderless ? (iconBtnW * 2.0f + 6.0f * dpiScale) : iconBtnW;
    const float maxStatusPillW = std::max(96.0f * dpiScale, ImGui::GetContentRegionAvail().x - rightIconsWidth - 12.0f * dpiScale);
    const ImVec2 statusPos = ImGui::GetCursorScreenPos();
    const ImVec2 statusTxtSz = ImGui::CalcTextSize(statusBtnLabel);
    const float pillH = 28.0f * dpiScale;
    const float pillW = std::min(maxStatusPillW, statusTxtSz.x + 30.0f * dpiScale);
    const ImVec2 pillMax(statusPos.x + pillW, statusPos.y + pillH);

    const bool statusClicked = ImGui::InvisibleButton("##status_pill_btn", ImVec2(pillW, pillH));
    const bool statusHovered = ImGui::IsItemHovered();
    ImVec4 statusBg = WithSurfaceAlpha(statusHovered ? palette.brandBlueHoverBg : palette.cardBg, hasWallpaper, 0.72f);
    WallpaperManager::DrawGlassPanel(
        bgDl, statusPos, pillMax, winMin, winMax, wpView, wallpaperConfig_, palette, statusBg, palette.cardBorder, pillH * 0.5f, 1.0f);
    bgDl->PushClipRect(statusPos, pillMax, true);
    bgDl->AddCircleFilled(
        ImVec2(statusPos.x + 12.0f * dpiScale, statusPos.y + pillH * 0.5f),
        4.0f * dpiScale,
        ImGui::ColorConvertFloat4ToU32(paused ? palette.warningText : palette.activeDotColor));
    bgDl->AddText(
        ImVec2(statusPos.x + 21.0f * dpiScale, statusPos.y + (pillH - statusTxtSz.y) * 0.5f),
        ImGui::ColorConvertFloat4ToU32(paused ? palette.warningText : palette.textPrimary),
        statusBtnLabel);
    bgDl->PopClipRect();

    if (statusClicked) {
        ripple_.Trigger(ImGui::GetMousePos(), pillW * 0.6f, ctx.nowUs, 260ULL);
        if (actions_.onTogglePause) {
            actions_.onTogglePause();
        }
    }
    if (statusHovered) {
        DrawGlassTooltip(palette, dpiScale, "点击切换暂停或恢复记录");
    }

    const float rightIconsStartX = ImGui::GetWindowContentRegionMax().x - rightIconsWidth;
    if (ctx.borderless) {
        ImGui::SameLine(0.0f, 4.0f * dpiScale);
        const float dragW = rightIconsStartX - ImGui::GetCursorPosX() - 6.0f * dpiScale;
        if (dragW > 14.0f * dpiScale) {
            ImGui::InvisibleButton("##drag_bar_main", ImVec2(dragW, pillH));
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f)) {
                if (actions_.onBeginDrag) {
                    actions_.onBeginDrag();
                }
            }
        }
    }

    ImGui::SameLine();
    ImGui::SetCursorPosX(rightIconsStartX);
    if (DrawSettingsGearButton(palette, dpiScale, ctx.nowUs, ctx.dtSec, ctx.hasActiveAnimation)) {
        if (actions_.onOpenSettings) {
            actions_.onOpenSettings();
        }
    }
    if (ctx.borderless) {
        ImGui::SameLine(0.0f, 6.0f * dpiScale);
        if (DrawCloseWindowButton(palette, dpiScale, ctx.nowUs, ctx.dtSec, ctx.hasActiveAnimation)) {
            if (actions_.onHideWindow) {
                actions_.onHideWindow();
            }
        }
    }

    // 2. 顶部 4 个 M3 分段玻璃分类标签（连续阻尼胶囊动画）
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4.0f * dpiScale);
    DrawCategoryTabs(palette, dpiScale, winMin, winMax, wpView, ctx.nowUs, ctx.dtSec, ctx.hasActiveAnimation);

    // 3. M3 全圆角玻璃搜索栏 + 清空入口
    if (focusSearchNextFrame_) {
        ImGui::SetKeyboardFocusHere();
        focusSearchNextFrame_ = false;
    }
    const float clearBtnW = 58.0f * dpiScale;
    ImGui::SetNextItemWidth(std::max(100.0f * dpiScale, ImGui::GetContentRegionAvail().x - clearBtnW - 6.0f * dpiScale));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 16.0f * dpiScale);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, WithSurfaceAlpha(palette.cardBg, hasWallpaper, 0.78f));
    ImGui::PushStyleColor(ImGuiCol_Border, palette.cardBorder);
    if (ImGui::InputTextWithHint("##search", "搜索剪贴板历史...", searchBuffer_.data(), searchBuffer_.size())) {
        pageIndex_ = 0;
        dirty_ = true;
    }
    ImGui::SameLine(0.0f, 6.0f * dpiScale);
    ImGui::PushStyleColor(ImGuiCol_Button, WithSurfaceAlpha(palette.cardBg, hasWallpaper, 0.78f));
    ImGui::PushStyleColor(ImGuiCol_Text, palette.dangerText);
    if (ImGui::Button("清空", ImVec2(clearBtnW, 0.0f))) {
        clearIncludePinned_ = false;
        openClearModalRequested_ = true;
    }
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(1);

    // 持久状态提示与自动消隐 M3 毛玻璃 Toast（全部自动换行）
    if (!hotkeyNotice_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, palette.warningText);
        ImGui::TextWrapped("[热键] %s", hotkeyNotice_.c_str());
        ImGui::PopStyleColor();
    }
    if (stats_.memoryFallbackMode) {
        ImGui::PushStyleColor(ImGuiCol_Text, palette.dangerText);
        ImGui::TextWrapped("[存储异常] 已临时降级为内存模式，退出后不落盘");
        ImGui::PopStyleColor();
    }
    if (wpView.failed && !wpView.statusText.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, palette.textMuted);
        ImGui::TextWrapped("[壁纸] %s", wpView.statusText.c_str());
        ImGui::PopStyleColor();
    }
    if (!statusBanner_.empty()) {
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, enterAlpha * toastAlpha);
        const ImVec2 toastPos = ImGui::GetCursorScreenPos();
        const float toastW = ImGui::GetContentRegionAvail().x;
        const float toastPadX = 10.0f * dpiScale;
        const float toastPadY = 5.0f * dpiScale;
        const ImVec2 textSz = ImGui::CalcTextSize(statusBanner_.c_str(), nullptr, false, std::max(40.0f, toastW - toastPadX * 2.0f));
        const ImVec2 toastMax(toastPos.x + toastW, toastPos.y + textSz.y + toastPadY * 2.0f);
        ImVec4 toastBgCol = palette.toastBg;
        toastBgCol.w *= toastAlpha;
        ImVec4 toastBorderCol = statusBannerWarning_ ? palette.warningText : palette.toastBorder;
        toastBorderCol.w *= toastAlpha;
        WallpaperManager::DrawGlassPanel(
            bgDl,
            toastPos,
            toastMax,
            winMin,
            winMax,
            wpView,
            wallpaperConfig_,
            palette,
            toastBgCol,
            toastBorderCol,
            10.0f * dpiScale,
            1.0f);
        ImGui::SetCursorScreenPos(ImVec2(toastPos.x + toastPadX, toastPos.y + toastPadY));
        ImGui::PushTextWrapPos(ImGui::GetWindowContentRegionMax().x - toastPadX);
        ImGui::TextColored(statusBannerWarning_ ? palette.warningText : palette.pinBadgeText, "%s", statusBanner_.c_str());
        ImGui::PopTextWrapPos();
        ImGui::SetCursorScreenPos(ImVec2(toastPos.x, toastMax.y + 4.0f * dpiScale));
        ImGui::PopStyleVar(1);
    }

    // 4. 剪贴板历史毛玻璃卡片列表区（启用 AlwaysUseWindowPadding 保证四周均匀留白）
    const float footerHeight = 32.0f * dpiScale;
    const ImVec2 listMin = ImGui::GetCursorScreenPos();
    const ImVec2 listAvail = ImGui::GetContentRegionAvail();
    const ImVec2 listMax(listMin.x + listAvail.x, listMin.y + std::max(40.0f, listAvail.y - footerHeight));
    ImVec4 listSurfaceTint = palette.listBg;
    listSurfaceTint.w = hasWallpaper ? 0.32f : 0.90f;
    WallpaperManager::DrawGlassPanel(
        bgDl, listMin, listMax, winMin, winMax, wpView, wallpaperConfig_, palette, listSurfaceTint, palette.cardBorder, 14.0f * dpiScale, 1.0f);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 14.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(9.0f * dpiScale, 9.0f * dpiScale));
    ImGui::BeginChild("ClipListRegion",
                      ImVec2(0.0f, -footerHeight),
                      ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollWithMouse);

    // 列表阻尼滚轮：滚轮输入叠加到目标滚动位置，按 VSync 平滑收敛，静止即停止重绘
    const float currentScroll = ImGui::GetScrollY();
    const float maxScroll = ImGui::GetScrollMaxY();
    if (!listScrollY_.initialized || std::fabs(currentScroll - listScrollY_.current) > 2.5f) {
        listScrollY_.Snap(currentScroll);
        listScrollActive_ = false;
    }
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)) {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (std::fabs(wheel) > 0.001f) {
            listScrollY_.target = std::clamp(listScrollY_.target - wheel * 84.0f * dpiScale, 0.0f, maxScroll);
            listScrollActive_ = true;
        }
    }
    if (listScrollActive_) {
        const float clampedTarget = std::clamp(listScrollY_.target, 0.0f, maxScroll);
        const float nextY = listScrollY_.Step(clampedTarget, ctx.dtSec, 16.0f, 0.4f, ctx.hasActiveAnimation);
        ImGui::SetScrollY(nextY);
        if (std::fabs(nextY - clampedTarget) <= 0.4f) {
            listScrollActive_ = false;
        }
    }

    if (items_.empty()) {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 24.0f * dpiScale);
        ImGui::PushTextWrapPos(0.0f);
        const bool hasQuery = (searchBuffer_[0] != '\0');
        if (hasQuery) {
            ImGui::TextColored(palette.textPrimary, "未找到匹配的历史记录");
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, palette.textMuted);
            ImGui::TextWrapped("请尝试调整关键词，或切换顶部分类标签重新查找。");
            ImGui::PopStyleColor();
        } else if (activeTab_ == ClipCategoryTab::Image) {
            ImGui::TextColored(palette.textPrimary, "暂无图片记录");
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, palette.textMuted);
            ImGui::TextWrapped("截图或复制图片即可自动无损收录，单击卡片写回原图。");
            ImGui::PopStyleColor();
        } else if (activeTab_ == ClipCategoryTab::File) {
            ImGui::TextColored(palette.textPrimary, "暂无文件记录");
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, palette.textMuted);
            ImGui::TextWrapped("复制本地普通文件或压缩包（最多 32 个、64 MiB）即可自动收录。");
            ImGui::PopStyleColor();
        } else if (activeTab_ == ClipCategoryTab::Text) {
            ImGui::TextColored(palette.textPrimary, "暂无文本记录");
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, palette.textMuted);
            ImGui::TextWrapped("复制任意纯文本即可自动收录，按 Enter 或单击写回粘贴。");
            ImGui::PopStyleColor();
        } else {
            ImGui::TextColored(palette.textPrimary, "历史记录为空");
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, palette.textMuted);
            ImGui::TextWrapped("复制文本、图片、截图或本地文件即可自动收录。");
            ImGui::PopStyleColor();
        }
        ImGui::PopTextWrapPos();
    } else {
        for (std::size_t i = 0; i < items_.size(); ++i) {
            DrawHistoryCard(i, items_[i], palette, dpiScale, winMin, winMax, wpView, ctx.nowUs, ctx.dtSec, ctx.hasActiveAnimation);
        }
    }

    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);

    // 5. 底部紧凑状态与分页栏
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 3.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(7.0f * dpiScale, 2.0f * dpiScale));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0f * dpiScale);
    if (ImGui::SmallButton("<") && pageIndex_ > 0) {
        --pageIndex_;
        dirty_ = true;
    }
    ImGui::SameLine(0.0f, 4.0f * dpiScale);
    ImGui::TextColored(palette.textMuted, "%zu", pageIndex_ + 1);
    ImGui::SameLine(0.0f, 4.0f * dpiScale);
    if (ImGui::SmallButton(">") && items_.size() == kPageSize) {
        ++pageIndex_;
        dirty_ = true;
    }
    ImGui::PopStyleVar(2);

    ImGui::SameLine(0.0f, 8.0f * dpiScale);
    const std::string statsLine =
        std::to_string(stats_.totalCount) + " 条 · " + FormatByteSize(stats_.totalBytes);
    ImGui::TextColored(palette.textMuted, "%s", statsLine.c_str());

    const std::string hotkeyBadge = activeHotkey_.empty() ? "仅托盘" : activeHotkey_;
    const float hotkeyWidth = ImGui::CalcTextSize(hotkeyBadge.c_str()).x;
    const float hotkeyX = ImGui::GetWindowContentRegionMax().x - hotkeyWidth - 2.0f * dpiScale;
    if (hotkeyX > ImGui::GetCursorPosX() + 6.0f * dpiScale) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(hotkeyX);
        ImGui::TextColored(palette.brandBlue, "%s", hotkeyBadge.c_str());
    }

    // 6. 清空历史二次确认模态框与详情预览浮窗
    if (openClearModalRequested_) {
        ImGui::OpenPopup("确认清空历史");
        openClearModalRequested_ = false;
    }

    clearModalOpen_ = false;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f * dpiScale);
    if (ImGui::BeginPopupModal("确认清空历史", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        clearModalOpen_ = true;
        ImGui::Checkbox("同时删除置顶记录", &clearIncludePinned_);
        ImGui::Separator();
        ImGui::PushTextWrapPos(290.0f * dpiScale);
        if (clearIncludePinned_) {
            ImGui::TextUnformatted("将删除全部历史记录（包含置顶记录），不会清空当前系统剪贴板或界面壁纸。");
        } else {
            ImGui::TextUnformatted("将删除全部非置顶历史记录（保留置顶记录），不会清空当前系统剪贴板或界面壁纸。");
        }
        ImGui::PopTextWrapPos();
        ImGui::Spacing();

        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 16.0f * dpiScale);
        if (ImGui::Button("取消") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, palette.settingsPrimaryBtnBg);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette.settingsPrimaryBtnHover);
        ImGui::PushStyleColor(ImGuiCol_Text, palette.onAccentText);
        if (ImGui::Button("确认清空")) {
            if (actions_.onClearHistory) {
                actions_.onClearHistory(clearIncludePinned_);
            }
            ShowStatusBanner(clearIncludePinned_ ? "已清空全部历史记录" : "已清空非置顶历史记录", false);
            dirty_ = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(1);
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(1);

    DrawDetailPreviewPopup(palette, dpiScale);
    HandleKeyboardNavigation(ctx.imeComposing);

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
    ImGui::PopStyleColor(1);
}

}  // namespace quickclip::ui
