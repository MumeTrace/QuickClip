/**
 * @file main_window.cpp
 * @brief 剪贴板主历史列表界面实现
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

/**
 * @brief 按 B / KiB / MiB 格式化字节大小用于界面显示
 */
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
 * @brief 绘制纯展示用圆角微标签（非按钮控件，不抢占点击与键盘焦点）
 */
void DrawBadgePill(const char* text, const ImVec4& bgColor, const ImVec4& textColor, float dpiScale) {
    const ImVec2 textSize = ImGui::CalcTextSize(text);
    const ImVec2 pad(6.0f * dpiScale, 2.0f * dpiScale);
    const ImVec2 pillSize(textSize.x + pad.x * 2.0f, textSize.y + pad.y * 2.0f);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 maxPos(pos.x + pillSize.x, pos.y + pillSize.y);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, maxPos, ImGui::ColorConvertFloat4ToU32(bgColor), 3.0f * dpiScale);
    dl->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y), ImGui::ColorConvertFloat4ToU32(textColor), text);
    ImGui::Dummy(pillSize);
}

/**
 * @brief 获取记录类型短标签（区分文本、图片、压缩包与文件）
 */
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

/**
 * @brief 按当前是否有壁纸调节容器透明度，保持层次通透与文字清晰可读
 */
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
}

void MainWindow::SetHotkeyStatus(std::string activeHotkey, std::string conflictNotice) {
    activeHotkey_ = std::move(activeHotkey);
    hotkeyNotice_ = std::move(conflictNotice);
}

void MainWindow::ShowStatusBanner(std::string statusMessage, bool isWarning) {
    statusBanner_ = std::move(statusMessage);
    statusBannerWarning_ = isWarning;
    statusBannerExpireMs_ = statusBanner_.empty()
                                ? 0ULL
                                : (static_cast<std::uint64_t>(GetTickCount64()) + kToastDurationMs);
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

    // 若当前页已空且不是第一页，自动回退到上一页
    if (items_.empty() && pageIndex_ > 0) {
        --pageIndex_;
        items_ = storage_.ListSummaries(query, kPageSize, pageIndex_ * kPageSize, kindFilter);
    }

    // 按记录 ID 保持选区稳定，新记录到来时不抢走当前选择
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

bool MainWindow::DrawSettingsGearButton(const UiThemePalette& palette, float dpiScale) {
    const float btnSize = 24.0f * dpiScale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##gear_settings_btn", ImVec2(btnSize, btnSize));
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 maxPos(pos.x + btnSize, pos.y + btnSize);

    if (active) {
        dl->AddRectFilled(pos, maxPos, ImGui::ColorConvertFloat4ToU32(palette.cardSelectedBg), 5.0f * dpiScale);
    } else if (hovered) {
        dl->AddRectFilled(pos, maxPos, ImGui::ColorConvertFloat4ToU32(palette.iconHoverBg), 5.0f * dpiScale);
    }

    const ImVec2 center(pos.x + btnSize * 0.5f, pos.y + btnSize * 0.5f);
    const ImU32 gearColor = ImGui::ColorConvertFloat4ToU32(hovered ? palette.brandBlue : palette.iconColor);

    constexpr int kTeeth = 8;
    const float innerR = 5.2f * dpiScale;
    const float outerR = 8.2f * dpiScale;
    constexpr float kPi = 3.1415926535f;

    for (int i = 0; i < kTeeth; ++i) {
        const float angle = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kTeeth);
        const float c = std::cos(angle);
        const float s = std::sin(angle);
        const ImVec2 p0(center.x + c * (innerR - 0.5f * dpiScale), center.y + s * (innerR - 0.5f * dpiScale));
        const ImVec2 p1(center.x + c * outerR, center.y + s * outerR);
        dl->AddLine(p0, p1, gearColor, 2.4f * dpiScale);
    }
    dl->AddCircle(center, innerR, gearColor, 20, 2.2f * dpiScale);

    if (hovered) {
        ImGui::SetTooltip("打开设置中心");
    }
    return clicked;
}

bool MainWindow::DrawCloseWindowButton(const UiThemePalette& palette, float dpiScale) {
    const float btnSize = 24.0f * dpiScale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##close_main_btn", ImVec2(btnSize, btnSize));
    const bool hovered = ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 maxPos(pos.x + btnSize, pos.y + btnSize);
    if (hovered) {
        dl->AddRectFilled(pos, maxPos, ImGui::ColorConvertFloat4ToU32(palette.dangerBg), 5.0f * dpiScale);
    }

    const ImU32 crossCol = ImGui::ColorConvertFloat4ToU32(hovered ? palette.dangerText : palette.iconColor);
    const float pad = 6.5f * dpiScale;
    const float thickness = 1.8f * dpiScale;
    dl->AddLine(ImVec2(pos.x + pad, pos.y + pad), ImVec2(maxPos.x - pad, maxPos.y - pad), crossCol, thickness);
    dl->AddLine(ImVec2(maxPos.x - pad, pos.y + pad), ImVec2(pos.x + pad, maxPos.y - pad), crossCol, thickness);

    if (hovered) {
        ImGui::SetTooltip("隐藏窗口 (Esc)");
    }
    return clicked;
}

void MainWindow::DrawCategoryTabs(const UiThemePalette& palette, float dpiScale, bool hasWallpaper) {
    static constexpr const char* kLabels[4] = {"全部", "文本", "图片", "文件"};
    static constexpr ClipCategoryTab kTabs[4] = {
        ClipCategoryTab::All,
        ClipCategoryTab::Text,
        ClipCategoryTab::Image,
        ClipCategoryTab::File
    };

    const float availWidth = ImGui::GetContentRegionAvail().x;
    const float gap = 8.0f * dpiScale;
    const float buttonWidth = std::max(54.0f * dpiScale, (availWidth - gap * 3.0f) / 4.0f);
    const float buttonHeight = 31.0f * dpiScale;

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, palette.brandBlue);

    for (int i = 0; i < 4; ++i) {
        if (i > 0) {
            ImGui::SameLine(0.0f, gap);
        }
        const bool isSelected = (activeTab_ == kTabs[i]);
        if (isSelected) {
            ImGui::PushStyleColor(ImGuiCol_Button, palette.brandBlue);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette.brandBlue);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.brandBlue);
            ImGui::PushStyleColor(ImGuiCol_Text, palette.onAccentText);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, WithSurfaceAlpha(palette.cardBg, hasWallpaper, 0.86f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette.brandBlueHoverBg);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.cardSelectedBg);
            ImGui::PushStyleColor(ImGuiCol_Text, palette.brandBlue);
        }

        if (ImGui::Button(kLabels[i], ImVec2(buttonWidth, buttonHeight))) {
            if (activeTab_ != kTabs[i]) {
                activeTab_ = kTabs[i];
                pageIndex_ = 0;
                dirty_ = true;
            }
        }
        ImGui::PopStyleColor(4);
    }

    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(2);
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
    ImGui::SetNextWindowSize(ImVec2(320.0f * dpiScale, 340.0f * dpiScale), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("条目详情预览", nullptr, ImGuiWindowFlags_NoCollapse)) {
        detailModalOpen_ = true;
        if (!detailPreviewItem_.has_value()) {
            ImGui::TextColored(palette.textMuted, "无可用预览内容");
        } else {
            const auto& item = *detailPreviewItem_;
            ImGui::TextColored(palette.textMuted, "体积：%s · %s",
                               FormatByteSize(item.bytes).c_str(),
                               item.pinned ? "已置顶" : "普通条目");
            ImGui::Separator();

            const float footerH = 38.0f * dpiScale;
            ImGui::BeginChild("##detail_scroll", ImVec2(0.0f, -footerH), true);
            if (item.kind == core::ClipKind::Text) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextUnformatted(item.body.c_str(), item.body.c_str() + item.body.size());
                ImGui::PopTextWrapPos();
            } else if (item.kind == core::ClipKind::Image) {
                if (!item.assets.empty()) {
                    const auto& asset = item.assets.front();
                    ImGui::TextUnformatted(asset.displayName.c_str());
                    ImGui::Spacing();
                    if (thumbnailCache_ != nullptr) {
                        const auto view = thumbnailCache_->GetOrRequest(item.id, asset.relpath, asset.format);
                        if (view.state == ThumbnailState::Ready && view.srv != nullptr && view.width > 0 && view.height > 0) {
                            const ImVec2 avail = ImGui::GetContentRegionAvail();
                            const float scale = std::min(avail.x / static_cast<float>(view.width),
                                                         std::max(120.0f * dpiScale, avail.y) / static_cast<float>(view.height));
                            const float drawW = static_cast<float>(view.width) * std::min(scale, 2.0f);
                            const float drawH = static_cast<float>(view.height) * std::min(scale, 2.0f);
                            ImGui::Image(reinterpret_cast<ImTextureID>(view.srv), ImVec2(drawW, drawH));
                        } else if (view.state == ThumbnailState::Missing) {
                            ImGui::TextColored(palette.dangerText, "原图缓存文件已缺失");
                        } else {
                            ImGui::TextColored(palette.textMuted, "正在加载预览...");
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
            ImGui::EndChild();

            ImGui::Spacing();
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
        }
        ImGui::EndPopup();
    }
}

void MainWindow::DrawHistoryCard(std::size_t index,
                                 const core::ClipSummary& item,
                                 const UiThemePalette& palette,
                                 float dpiScale,
                                 bool hasWallpaper) {
    // 控件 ID 绑定记录 ID，不绑定行号
    ImGui::PushID(static_cast<int>(item.id & 0x7FFFFFFFLL));
    ImGui::PushID(static_cast<int>((item.id >> 31) & 0x7FFFFFFFLL));

    const bool isSelected = (item.id == selectedClipId_);
    const bool isExpanded = (item.kind == core::ClipKind::File && expandedFileMembers_.contains(item.id));
    const ImVec4 cardBg = WithSurfaceAlpha(isSelected ? palette.cardSelectedBg : palette.cardBg,
                                           hasWallpaper,
                                           isSelected ? 0.94f : 0.88f);
    const ImVec4 cardBorder = item.assetMissing
                                  ? palette.dangerText
                                  : (isSelected ? palette.brandBlue : palette.cardBorder);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, cardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, cardBorder);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 7.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, isSelected ? 1.5f : 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f * dpiScale, 8.0f * dpiScale));

    float cardHeight = 78.0f * dpiScale;
    if (isExpanded) {
        const std::size_t memberRows = std::min<std::size_t>(expandedFileMembers_[item.id].size(), 8U);
        cardHeight += (10.0f + static_cast<float>(memberRows) * 20.0f) * dpiScale;
    }

    if (isSelected && scrollToSelected_) {
        ImGui::SetScrollHereY(0.5f);
        scrollToSelected_ = false;
    }

    ImGui::BeginChild("##card", ImVec2(0.0f, cardHeight), true,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const ImVec2 winPos = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();

    if (isSelected) {
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImVec2(winPos.x + 1.0f, winPos.y + 4.0f * dpiScale),
            ImVec2(winPos.x + 4.0f * dpiScale, winPos.y + winSize.y - 4.0f * dpiScale),
            ImGui::ColorConvertFloat4ToU32(palette.brandBlue),
            1.5f * dpiScale);
    }

    // 卡片第一行：纯绘制类型徽章 + 状态徽章（不仅依赖颜色区分置顶/失效）+ 体积 + 快捷操作
    DrawBadgePill(KindBadgeLabel(item), palette.brandBlueHoverBg, palette.brandBlue, dpiScale);

    if (item.pinned) {
        ImGui::SameLine(0.0f, 4.0f * dpiScale);
        DrawBadgePill("置顶", palette.pinBadgeBg, palette.pinBadgeText, dpiScale);
    }
    if (item.assetMissing) {
        ImGui::SameLine(0.0f, 4.0f * dpiScale);
        DrawBadgePill("失效", palette.dangerBg, palette.dangerText, dpiScale);
    }

    ImGui::SameLine(0.0f, 6.0f * dpiScale);
    const std::string sizeText = FormatByteSize(item.bytes);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(palette.textMuted, "%s", sizeText.c_str());

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(5.0f * dpiScale, 1.5f * dpiScale));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);

    const bool showExpandBtn = (item.kind == core::ClipKind::File && item.assetCount > 1U);
    const char* expandLabel = isExpanded ? "收起" : "展开";
    const char* pinLabel = item.pinned ? "取消" : "置顶";
    const float padExtra = 11.0f * dpiScale;
    const float expandW = showExpandBtn ? (ImGui::CalcTextSize(expandLabel).x + padExtra + 4.0f * dpiScale) : 0.0f;
    const float detailW = ImGui::CalcTextSize("详").x + padExtra;
    const float pinW = ImGui::CalcTextSize(pinLabel).x + padExtra;
    const float copyW = ImGui::CalcTextSize("复制").x + padExtra;
    const float delW = ImGui::CalcTextSize("删").x + padExtra;
    const float actionsWidth = expandW + detailW + pinW + copyW + delW + 12.0f * dpiScale;
    const float rightStart = ImGui::GetWindowContentRegionMax().x - actionsWidth;
    if (rightStart > ImGui::GetCursorPosX() + 4.0f * dpiScale) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(rightStart);
    } else {
        ImGui::SameLine(0.0f, 4.0f * dpiScale);
    }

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
        ImGui::SameLine(0.0f, 3.0f * dpiScale);
    }

    if (ImGui::SmallButton("详")) {
        actionButtonClicked = true;
        selectedClipId_ = item.id;
        OpenDetailPreview(item.id);
    }
    if (ImGui::IsItemHovered()) {
        actionButtonHovered = true;
        ImGui::SetTooltip("查看完整详情");
    }
    ImGui::SameLine(0.0f, 3.0f * dpiScale);

    if (ImGui::SmallButton(pinLabel)) {
        actionButtonClicked = true;
        if (storage_.SetPinned(item.id, !item.pinned)) {
            dirty_ = true;
        }
    }
    actionButtonHovered = actionButtonHovered || ImGui::IsItemHovered();
    ImGui::SameLine(0.0f, 3.0f * dpiScale);

    if (ImGui::SmallButton("复制")) {
        actionButtonClicked = true;
        selectedClipId_ = item.id;
        CommitSelection(item.id, false);
    }
    actionButtonHovered = actionButtonHovered || ImGui::IsItemHovered();
    ImGui::SameLine(0.0f, 3.0f * dpiScale);

    ImGui::PushStyleColor(ImGuiCol_Text, palette.dangerText);
    if (ImGui::SmallButton("删")) {
        actionButtonClicked = true;
        DeleteItemAt(index);
    }
    actionButtonHovered = actionButtonHovered || ImGui::IsItemHovered();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(3);

    // 卡片正文 / 图片缩略图 / 文件摘要区
    ImGui::Spacing();
    const ImVec2 bodyStart = ImGui::GetCursorScreenPos();
    const ImVec2 bodyAvail = ImGui::GetContentRegionAvail();
    const bool bodyVisible =
        ImGui::IsRectVisible(bodyStart, ImVec2(bodyStart.x + bodyAvail.x, bodyStart.y + bodyAvail.y));

    if (item.kind == core::ClipKind::Image) {
        const float thumbBoxW = 72.0f * dpiScale;
        const float thumbBoxH = 38.0f * dpiScale;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 thumbMax(bodyStart.x + thumbBoxW, bodyStart.y + thumbBoxH);

        ThumbnailView thumbView;
        if (item.assetMissing) {
            thumbView.state = ThumbnailState::Missing;
        } else if (bodyVisible && thumbnailCache_ != nullptr) {
            thumbView = thumbnailCache_->GetOrRequest(item.id, item.primaryAssetRelpath, item.primaryAssetFormat);
        }

        if (thumbView.state == ThumbnailState::Ready && thumbView.srv != nullptr &&
            thumbView.width > 0 && thumbView.height > 0) {
            dl->AddRectFilled(bodyStart, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.listBg), 4.0f * dpiScale);
            const float scale = std::min(thumbBoxW / static_cast<float>(thumbView.width),
                                         thumbBoxH / static_cast<float>(thumbView.height));
            const float drawW = static_cast<float>(thumbView.width) * scale;
            const float drawH = static_cast<float>(thumbView.height) * scale;
            const ImVec2 imgMin(bodyStart.x + (thumbBoxW - drawW) * 0.5f, bodyStart.y + (thumbBoxH - drawH) * 0.5f);
            const ImVec2 imgMax(imgMin.x + drawW, imgMin.y + drawH);
            dl->AddImage(reinterpret_cast<ImTextureID>(thumbView.srv), imgMin, imgMax);
            dl->AddRect(bodyStart, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.cardBorder), 4.0f * dpiScale);
        } else if (thumbView.state == ThumbnailState::Missing) {
            dl->AddRectFilled(bodyStart, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.dangerBg), 4.0f * dpiScale);
            dl->AddRect(bodyStart, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.dangerText), 4.0f * dpiScale);
            ImGui::SetCursorScreenPos(ImVec2(bodyStart.x + 10.0f * dpiScale, bodyStart.y + 10.0f * dpiScale));
            ImGui::TextColored(palette.dangerText, "已失效");
        } else {
            dl->AddRectFilled(bodyStart, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.listBg), 4.0f * dpiScale);
            dl->AddRect(bodyStart, thumbMax, ImGui::ColorConvertFloat4ToU32(palette.cardBorder), 4.0f * dpiScale);
            ImGui::SetCursorScreenPos(ImVec2(bodyStart.x + 10.0f * dpiScale, bodyStart.y + 10.0f * dpiScale));
            ImGui::TextColored(palette.textMuted, "加载中");
        }

        const float textX = bodyStart.x + thumbBoxW + 8.0f * dpiScale;
        ImGui::SetCursorScreenPos(ImVec2(textX, bodyStart.y + 2.0f * dpiScale));
        ImGui::PushTextWrapPos(bodyStart.x + bodyAvail.x);
        if (thumbView.state == ThumbnailState::Missing) {
            ImGui::TextColored(palette.dangerText, "原图缓存已失效（可删除）");
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, palette.textPrimary);
            ImGui::TextUnformatted(item.previewText.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::PopTextWrapPos();
    } else if (item.kind == core::ClipKind::File) {
        ImGui::PushTextWrapPos(bodyStart.x + bodyAvail.x);
        if (item.assetMissing) {
            ImGui::TextColored(palette.dangerText, "文件缓存已失效（不可回填，可删除）");
        } else {
            const std::string display = TruncateUtf8GraphemeSafe(item.previewText, 72U, 2U);
            ImGui::PushStyleColor(ImGuiCol_Text, palette.textPrimary);
            ImGui::TextUnformatted(display.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::PopTextWrapPos();

        if (isExpanded) {
            const auto expIt = expandedFileMembers_.find(item.id);
            if (expIt != expandedFileMembers_.end()) {
                ImGui::SetCursorScreenPos(ImVec2(bodyStart.x, bodyStart.y + 38.0f * dpiScale));
                ImGui::Separator();
                std::size_t shown = 0;
                for (const auto& member : expIt->second) {
                    if (shown >= 8U) {
                        break;
                    }
                    const std::string line =
                        std::string(member.format == "archive" ? "[压缩包] " : "[文件] ") +
                        member.displayName + " (" + FormatByteSize(member.bytes) + ")";
                    ImGui::TextColored(palette.textMuted, "%s", line.c_str());
                    ++shown;
                }
            }
        }
    } else {
        // 文本摘要按字素簇安全截断并限制 2 行展示，保留存储原文不改动
        const std::string clampedPreview = TruncateUtf8GraphemeSafe(item.previewText, 84U, 2U);
        ImGui::PushStyleColor(ImGuiCol_Text, palette.textPrimary);
        ImGui::PushTextWrapPos(bodyStart.x + bodyAvail.x);
        ImGui::TextUnformatted(clampedPreview.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }

    if (!actionButtonClicked && !actionButtonHovered &&
        ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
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

    // Esc 隐藏窗口，不修改当前系统剪贴板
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

    // 清理已过期的临时轻提示；未过期时向渲染调度器登记到期时刻
    if (!statusBanner_.empty() && statusBannerExpireMs_ > 0ULL) {
        if (ctx.nowMs >= statusBannerExpireMs_) {
            statusBanner_.clear();
            statusBannerExpireMs_ = 0ULL;
        } else if (ctx.requestedNextDeadlineMs == 0ULL || statusBannerExpireMs_ < ctx.requestedNextDeadlineMs) {
            ctx.requestedNextDeadlineMs = statusBannerExpireMs_;
        }
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);

    constexpr ImGuiWindowFlags kRootFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings;

    // 检查是否存在已就绪的剪贴板独立壁纸
    WallpaperTextureView wpView;
    if (wallpaperManager_ != nullptr && !wallpaperConfig_.fileName.empty()) {
        wpView = wallpaperManager_->GetTextureView(WallpaperSlot::Clipboard);
    }
    const bool hasWallpaper = wpView.ready && wpView.srv != nullptr;

    ImGui::PushStyleColor(ImGuiCol_WindowBg, hasWallpaper ? ImVec4(0.0f, 0.0f, 0.0f, 0.0f) : palette.mainWindowBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * dpiScale, 7.0f * dpiScale));
    ImGui::Begin("QuickClipMainRoot", nullptr, kRootFlags);

    // 0. 绘制顺序：先壁纸与对比遮罩，再绘制界面控件
    const ImVec2 winMin = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();
    const ImVec2 winMax(winMin.x + winSize.x, winMin.y + winSize.y);
    ImDrawList* bgDl = ImGui::GetWindowDrawList();
    if (hasWallpaper) {
        WallpaperManager::DrawWallpaperWithScrim(bgDl, winMin, winMax, wpView, wallpaperConfig_, palette, 0.0f);
    }

    // 1. 顶栏：暂停状态切换 + 无边框拖拽区域 + 右上角齿轮与关闭入口
    const bool paused = actions_.isPaused ? actions_.isPaused() : false;
    ImGui::AlignTextToFramePadding();
    const ImVec2 dotPos = ImGui::GetCursorScreenPos();
    bgDl->AddCircleFilled(
        ImVec2(dotPos.x + 6.0f * dpiScale, dotPos.y + 12.0f * dpiScale),
        4.0f * dpiScale,
        ImGui::ColorConvertFloat4ToU32(paused ? palette.warningText : palette.activeDotColor));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 15.0f * dpiScale);

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette.iconHoverBg);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette.cardSelectedBg);
    ImGui::PushStyleColor(ImGuiCol_Text, paused ? palette.warningText : palette.textPrimary);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * dpiScale, 3.0f * dpiScale));
    if (ImGui::Button(paused ? "已暂停记录" : "QuickClip · 正在记录")) {
        if (actions_.onTogglePause) {
            actions_.onTogglePause();
        }
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("点击切换暂停/恢复剪贴板记录");
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);

    // 顶栏空白拖拽条（无边框模式下拖动窗口跨屏移动）
    const float iconBtnW = 24.0f * dpiScale;
    const float rightIconsWidth = ctx.borderless ? (iconBtnW * 2.0f + 6.0f * dpiScale) : iconBtnW;
    const float dragStartX = ImGui::GetCursorPosX();
    const float rightIconsStartX = ImGui::GetWindowContentRegionMax().x - rightIconsWidth;
    if (ctx.borderless && rightIconsStartX > dragStartX + 16.0f * dpiScale) {
        ImGui::SameLine(0.0f, 4.0f * dpiScale);
        const float dragW = rightIconsStartX - ImGui::GetCursorPosX() - 4.0f * dpiScale;
        if (dragW > 10.0f) {
            ImGui::InvisibleButton("##drag_bar_main", ImVec2(dragW, 24.0f * dpiScale));
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
                if (actions_.onBeginDrag) {
                    actions_.onBeginDrag();
                }
            }
        }
    }

    ImGui::SameLine();
    ImGui::SetCursorPosX(rightIconsStartX);
    if (DrawSettingsGearButton(palette, dpiScale)) {
        if (actions_.onOpenSettings) {
            actions_.onOpenSettings();
        }
    }
    if (ctx.borderless) {
        ImGui::SameLine(0.0f, 6.0f * dpiScale);
        if (DrawCloseWindowButton(palette, dpiScale)) {
            if (actions_.onHideWindow) {
                actions_.onHideWindow();
            }
        }
    }

    // 2. 顶部 4 个分类标签（全部 / 文本 / 图片 / 文件）
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f * dpiScale);
    DrawCategoryTabs(palette, dpiScale, hasWallpaper);

    // 3. 搜索输入栏 + 清空入口
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f * dpiScale);
    if (focusSearchNextFrame_) {
        ImGui::SetKeyboardFocusHere();
        focusSearchNextFrame_ = false;
    }
    const float clearBtnW = 54.0f * dpiScale;
    ImGui::SetNextItemWidth(std::max(100.0f * dpiScale, ImGui::GetContentRegionAvail().x - clearBtnW - 6.0f * dpiScale));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f * dpiScale);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, WithSurfaceAlpha(palette.cardBg, hasWallpaper, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_Border, palette.cardBorder);
    if (ImGui::InputTextWithHint("##search", "搜索剪贴板历史...", searchBuffer_.data(), searchBuffer_.size())) {
        pageIndex_ = 0;
        dirty_ = true;
    }
    ImGui::SameLine(0.0f, 6.0f * dpiScale);
    ImGui::PushStyleColor(ImGuiCol_Button, WithSurfaceAlpha(palette.cardBg, hasWallpaper, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_Text, palette.dangerText);
    if (ImGui::Button("清空", ImVec2(clearBtnW, 0.0f))) {
        clearIncludePinned_ = false;
        openClearModalRequested_ = true;
    }
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(1);

    // 持久状态横幅（热键冲突 / 内存临时模式 / 壁纸缺图回退）与脱敏 Toast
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
        const ImVec2 toastPos = ImGui::GetCursorScreenPos();
        const float toastW = ImGui::GetContentRegionAvail().x;
        const ImVec2 textSz = ImGui::CalcTextSize(statusBanner_.c_str(), nullptr, false, toastW - 16.0f * dpiScale);
        const ImVec2 toastMax(toastPos.x + toastW, toastPos.y + textSz.y + 8.0f * dpiScale);
        bgDl->AddRectFilled(toastPos, toastMax, ImGui::ColorConvertFloat4ToU32(palette.toastBg), 5.0f * dpiScale);
        bgDl->AddRect(
            toastPos,
            toastMax,
            ImGui::ColorConvertFloat4ToU32(statusBannerWarning_ ? palette.warningText : palette.toastBorder),
            5.0f * dpiScale);
        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + 8.0f * dpiScale, ImGui::GetCursorPosY() + 4.0f * dpiScale));
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + toastW - 16.0f * dpiScale);
        ImGui::TextColored(statusBannerWarning_ ? palette.warningText : palette.pinBadgeText, "%s", statusBanner_.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0.0f, 3.0f * dpiScale));
    }

    // 4. 剪贴板历史卡片列表区
    const float footerHeight = 32.0f * dpiScale;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, WithSurfaceAlpha(palette.listBg, hasWallpaper, 0.48f));
    ImGui::PushStyleColor(ImGuiCol_Border, palette.cardBorder);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 7.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f * dpiScale, 6.0f * dpiScale));
    ImGui::BeginChild("ClipListRegion", ImVec2(0.0f, -footerHeight), true);

    if (items_.empty()) {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 26.0f * dpiScale);
        const bool hasQuery = (searchBuffer_[0] != '\0');
        if (hasQuery) {
            ImGui::TextColored(palette.textPrimary, "未找到匹配的历史记录");
            ImGui::Spacing();
            ImGui::TextColored(palette.textMuted, "请尝试调整关键词，或切换顶部分类标签重新查找。");
        } else if (activeTab_ == ClipCategoryTab::Image) {
            ImGui::TextColored(palette.textPrimary, "暂无图片记录");
            ImGui::Spacing();
            ImGui::TextColored(palette.textMuted, "截图或复制图片即可自动无损收录，单击卡片写回原图。");
        } else if (activeTab_ == ClipCategoryTab::File) {
            ImGui::TextColored(palette.textPrimary, "暂无文件记录");
            ImGui::Spacing();
            ImGui::TextColored(palette.textMuted, "复制本地普通文件或压缩包（最多 32 个、64 MiB）即可自动收录。");
        } else if (activeTab_ == ClipCategoryTab::Text) {
            ImGui::TextColored(palette.textPrimary, "暂无文本记录");
            ImGui::Spacing();
            ImGui::TextColored(palette.textMuted, "复制任意纯文本即可自动收录，按 Enter 或单击写回粘贴。");
        } else {
            ImGui::TextColored(palette.textPrimary, "历史记录为空");
            ImGui::Spacing();
            ImGui::TextColored(palette.textMuted, "复制文本、图片、截图或本地文件即可自动收录。");
        }
    } else {
        for (std::size_t i = 0; i < items_.size(); ++i) {
            DrawHistoryCard(i, items_[i], palette, dpiScale, hasWallpaper);
        }
    }

    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);

    // 5. 底部紧凑状态与分页栏
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f * dpiScale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f * dpiScale, 2.0f * dpiScale));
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
    ImGui::PopStyleVar(1);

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
    if (ImGui::BeginPopupModal("确认清空历史", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        clearModalOpen_ = true;
        ImGui::Checkbox("同时删除置顶记录", &clearIncludePinned_);
        ImGui::Separator();
        ImGui::PushTextWrapPos(300.0f * dpiScale);
        if (clearIncludePinned_) {
            ImGui::TextUnformatted("将删除全部历史记录（包含置顶记录），不会清空当前系统剪贴板或界面壁纸。");
        } else {
            ImGui::TextUnformatted("将删除全部非置顶历史记录（保留置顶记录），不会清空当前系统剪贴板或界面壁纸。");
        }
        ImGui::PopTextWrapPos();
        ImGui::Spacing();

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
        ImGui::EndPopup();
    }

    DrawDetailPreviewPopup(palette, dpiScale);
    HandleKeyboardNavigation(ctx.imeComposing);

    // 无边框模式下在顶层前景绘制清晰的窗口焦点外框，便于辨识激活状态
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
    ImGui::PopStyleColor(1);
}

}  // namespace quickclip::ui
