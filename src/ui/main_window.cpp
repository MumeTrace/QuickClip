/**
 * @file main_window.cpp
 * @brief 剪贴板主历史列表界面实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "ui/main_window.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace quickclip::ui {

namespace {

/** 主题蓝色（#266FFF）与卡片配色常量 */
constexpr ImVec4 kBrandBlue = ImVec4(0.149f, 0.435f, 1.000f, 1.00f);
constexpr ImVec4 kBrandBlueHover = ImVec4(0.925f, 0.957f, 1.000f, 1.00f);
constexpr ImVec4 kBrandBlueSelectedBg = ImVec4(0.933f, 0.961f, 1.000f, 1.00f);
constexpr ImVec4 kWhite = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);
constexpr ImVec4 kCanvasListBg = ImVec4(0.969f, 0.976f, 0.988f, 1.00f);
constexpr ImVec4 kCardBorder = ImVec4(0.875f, 0.902f, 0.933f, 1.00f);
constexpr ImVec4 kTextPrimary = ImVec4(0.160f, 0.210f, 0.270f, 1.00f);
constexpr ImVec4 kTextMuted = ImVec4(0.451f, 0.494f, 0.553f, 1.00f);
constexpr ImVec4 kPinBadgeBg = ImVec4(0.839f, 0.929f, 0.914f, 1.00f);    // #D6EDE9
constexpr ImVec4 kPinBadgeText = ImVec4(0.027f, 0.345f, 0.306f, 1.00f);  // #07584E
constexpr ImVec4 kDangerRed = ImVec4(0.569f, 0.184f, 0.208f, 1.00f);     // #912F35

/**
 * @brief 按 B / KiB / MiB 格式化字节大小用于界面显示
 *
 * @param bytes 字节数
 * @return 格式化后的文本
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
void DrawBadgePill(const char* text, const ImVec4& bgColor, const ImVec4& textColor) {
    const ImVec2 textSize = ImGui::CalcTextSize(text);
    const ImVec2 pad(6.0f, 2.0f);
    const ImVec2 pillSize(textSize.x + pad.x * 2.0f, textSize.y + pad.y * 2.0f);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 maxPos(pos.x + pillSize.x, pos.y + pillSize.y);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, maxPos, ImGui::ColorConvertFloat4ToU32(bgColor), 3.0f);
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

}  // namespace

MainWindow::MainWindow(storage::SqliteStorage& storage, MainWindowActions actions)
    : storage_(storage), actions_(std::move(actions)) {}

void MainWindow::SetThumbnailCache(ImageThumbnailCache* thumbnailCache) noexcept {
    thumbnailCache_ = thumbnailCache;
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

void MainWindow::ShowStatusBanner(std::string statusMessage) {
    statusBanner_ = std::move(statusMessage);
}

bool MainWindow::HasActiveModal() const noexcept {
    return clearModalOpen_ || openClearModalRequested_;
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

bool MainWindow::DrawSettingsGearButton() {
    constexpr float kButtonSize = 24.0f;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##gear_settings_btn", ImVec2(kButtonSize, kButtonSize));
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 maxPos(pos.x + kButtonSize, pos.y + kButtonSize);

    if (active) {
        dl->AddRectFilled(pos, maxPos, IM_COL32(226, 236, 255, 255), 5.0f);
    } else if (hovered) {
        dl->AddRectFilled(pos, maxPos, IM_COL32(238, 243, 250, 255), 5.0f);
    }

    // 矢量绘制 8 齿齿轮图标（默认 #101010，悬浮高亮蓝）
    const ImVec2 center(pos.x + kButtonSize * 0.5f, pos.y + kButtonSize * 0.5f);
    const ImU32 gearColor = hovered ? IM_COL32(38, 111, 255, 255) : IM_COL32(16, 16, 16, 255);

    constexpr int kTeeth = 8;
    constexpr float kInnerR = 5.4f;
    constexpr float kOuterR = 8.4f;
    constexpr float kPi = 3.1415926535f;

    for (int i = 0; i < kTeeth; ++i) {
        const float angle = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(kTeeth);
        const float c = std::cos(angle);
        const float s = std::sin(angle);
        const ImVec2 p0(center.x + c * (kInnerR - 0.5f), center.y + s * (kInnerR - 0.5f));
        const ImVec2 p1(center.x + c * kOuterR, center.y + s * kOuterR);
        dl->AddLine(p0, p1, gearColor, 2.7f);
    }
    dl->AddCircle(center, kInnerR, gearColor, 20, 2.4f);

    if (hovered) {
        ImGui::SetTooltip("打开设置中心");
    }
    return clicked;
}

void MainWindow::DrawCategoryTabs() {
    // 4 个等宽分类按钮：全部 / 文本 / 图片 / 文件（32px 高，4px 圆角，#266FFF 描边）
    static constexpr const char* kLabels[4] = {"全部", "文本", "图片", "文件"};
    static constexpr ClipCategoryTab kTabs[4] = {
        ClipCategoryTab::All,
        ClipCategoryTab::Text,
        ClipCategoryTab::Image,
        ClipCategoryTab::File
    };

    const float availWidth = ImGui::GetContentRegionAvail().x;
    constexpr float kGap = 8.0f;
    const float buttonWidth = std::max(60.0f, (availWidth - kGap * 3.0f) / 4.0f);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, kBrandBlue);

    for (int i = 0; i < 4; ++i) {
        if (i > 0) {
            ImGui::SameLine(0.0f, kGap);
        }
        const bool isSelected = (activeTab_ == kTabs[i]);
        if (isSelected) {
            ImGui::PushStyleColor(ImGuiCol_Button, kBrandBlue);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.118f, 0.376f, 0.920f, 1.00f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.090f, 0.320f, 0.850f, 1.00f));
            ImGui::PushStyleColor(ImGuiCol_Text, kWhite);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, kWhite);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kBrandBlueHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.855f, 0.914f, 1.000f, 1.00f));
            ImGui::PushStyleColor(ImGuiCol_Text, kBrandBlue);
        }

        if (ImGui::Button(kLabels[i], ImVec2(buttonWidth, 32.0f))) {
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

void MainWindow::DrawHistoryCard(std::size_t index, const core::ClipSummary& item) {
    // 控件 ID 绑定记录 ID，不绑定行号
    ImGui::PushID(static_cast<int>(item.id & 0x7FFFFFFFLL));
    ImGui::PushID(static_cast<int>((item.id >> 31) & 0x7FFFFFFFLL));

    const bool isSelected = (item.id == selectedClipId_);
    const bool isExpanded = (item.kind == core::ClipKind::File && expandedFileMembers_.contains(item.id));
    const ImVec4 cardBg = isSelected ? kBrandBlueSelectedBg : kWhite;
    const ImVec4 cardBorder = isSelected ? kBrandBlue : kCardBorder;

    ImGui::PushStyleColor(ImGuiCol_ChildBg, cardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, cardBorder);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, isSelected ? 1.5f : 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));

    // 普通卡片保持固定高度；文件组展开成员时按成员数量动态延展高度
    float cardHeight = 76.0f;
    if (isExpanded) {
        const std::size_t memberRows = std::min<std::size_t>(expandedFileMembers_[item.id].size(), 8U);
        cardHeight += 10.0f + static_cast<float>(memberRows) * 20.0f;
    }

    // 方向键切换选区时自动将当前选中卡片滚动到可视区域内
    if (isSelected && scrollToSelected_) {
        ImGui::SetScrollHereY(0.5f);
        scrollToSelected_ = false;
    }

    ImGui::BeginChild("##card", ImVec2(0.0f, cardHeight), true,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const ImVec2 winPos = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();

    // 选中卡片左侧绘制 3px 品牌蓝竖条指示，外框由 ChildBorder 完整包裹整张卡片
    if (isSelected) {
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImVec2(winPos.x + 1.0f, winPos.y + 4.0f),
            ImVec2(winPos.x + 4.0f, winPos.y + winSize.y - 4.0f),
            IM_COL32(38, 111, 255, 255),
            1.5f);
    }

    // 卡片第一行：纯绘制类型徽章 + 置顶徽章 + 体积 + 右侧紧凑快捷操作
    DrawBadgePill(KindBadgeLabel(item), ImVec4(0.918f, 0.949f, 1.000f, 1.00f), kBrandBlue);

    if (item.pinned) {
        ImGui::SameLine(0.0f, 4.0f);
        DrawBadgePill("置顶", kPinBadgeBg, kPinBadgeText);
    }

    ImGui::SameLine(0.0f, 6.0f);
    const std::string sizeText = FormatByteSize(item.bytes);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kTextMuted, "%s", sizeText.c_str());

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(5.0f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);

    // 右侧对齐的紧凑操作按钮（多文件展开 / 置顶 / 复制 / 删除）
    const bool showExpandBtn = (item.kind == core::ClipKind::File && item.assetCount > 1U);
    const char* expandLabel = isExpanded ? "收起" : "展开";
    const char* pinLabel = item.pinned ? "取消" : "置顶";
    const float expandW = showExpandBtn ? (ImGui::CalcTextSize(expandLabel).x + 16.0f) : 0.0f;
    const float pinW = ImGui::CalcTextSize(pinLabel).x + 12.0f;
    const float copyW = ImGui::CalcTextSize("复制").x + 12.0f;
    const float delW = ImGui::CalcTextSize("删").x + 12.0f;
    const float actionsWidth = expandW + pinW + copyW + delW + 8.0f;
    const float rightStart = ImGui::GetWindowContentRegionMax().x - actionsWidth;
    if (rightStart > ImGui::GetCursorPosX() + 4.0f) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(rightStart);
    } else {
        ImGui::SameLine(0.0f, 4.0f);
    }

    bool actionButtonClicked = false;
    bool actionButtonHovered = false;
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.90f, 0.93f, 0.98f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.84f, 0.89f, 0.97f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Text, kTextMuted);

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
        ImGui::SameLine(0.0f, 4.0f);
    }

    if (ImGui::SmallButton(pinLabel)) {
        actionButtonClicked = true;
        if (storage_.SetPinned(item.id, !item.pinned)) {
            dirty_ = true;
        }
    }
    actionButtonHovered = actionButtonHovered || ImGui::IsItemHovered();
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton("复制")) {
        actionButtonClicked = true;
        selectedClipId_ = item.id;
        CommitSelection(item.id, false);
    }
    actionButtonHovered = actionButtonHovered || ImGui::IsItemHovered();
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, kDangerRed);
    if (ImGui::SmallButton("删")) {
        actionButtonClicked = true;
        DeleteItemAt(index);
    }
    actionButtonHovered = actionButtonHovered || ImGui::IsItemHovered();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(3);

    // 正文或图片缩略图预览区
    ImGui::Spacing();
    const ImVec2 bodyStart = ImGui::GetCursorScreenPos();
    const ImVec2 bodyAvail = ImGui::GetContentRegionAvail();
    const bool bodyVisible = ImGui::IsRectVisible(bodyStart, ImVec2(bodyStart.x + bodyAvail.x, bodyStart.y + bodyAvail.y));

    if (item.kind == core::ClipKind::Image) {
        constexpr float kThumbBoxW = 72.0f;
        constexpr float kThumbBoxH = 38.0f;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 thumbMax(bodyStart.x + kThumbBoxW, bodyStart.y + kThumbBoxH);

        ThumbnailView thumbView;
        if (item.assetMissing) {
            thumbView.state = ThumbnailState::Missing;
        } else if (bodyVisible && thumbnailCache_ != nullptr) {
            // 仅对当前可视行请求按需缩略图解码
            thumbView = thumbnailCache_->GetOrRequest(item.id, item.primaryAssetRelpath, item.primaryAssetFormat);
        }

        if (thumbView.state == ThumbnailState::Ready && thumbView.srv != nullptr && thumbView.width > 0 && thumbView.height > 0) {
            // 在预览框内等比居中绘制缩略图，不拉伸变形
            dl->AddRectFilled(bodyStart, thumbMax, IM_COL32(242, 246, 250, 255), 4.0f);
            const float scaleX = kThumbBoxW / static_cast<float>(thumbView.width);
            const float scaleY = kThumbBoxH / static_cast<float>(thumbView.height);
            const float scale = std::min(scaleX, scaleY);
            const float drawW = static_cast<float>(thumbView.width) * scale;
            const float drawH = static_cast<float>(thumbView.height) * scale;
            const ImVec2 imgMin(bodyStart.x + (kThumbBoxW - drawW) * 0.5f, bodyStart.y + (kThumbBoxH - drawH) * 0.5f);
            const ImVec2 imgMax(imgMin.x + drawW, imgMin.y + drawH);
            dl->AddImage(reinterpret_cast<ImTextureID>(thumbView.srv), imgMin, imgMax);
            dl->AddRect(bodyStart, thumbMax, IM_COL32(220, 228, 235, 255), 4.0f);
        } else if (thumbView.state == ThumbnailState::Missing) {
            dl->AddRectFilled(bodyStart, thumbMax, IM_COL32(253, 236, 236, 255), 4.0f);
            dl->AddRect(bodyStart, thumbMax, IM_COL32(226, 174, 174, 255), 4.0f);
            ImGui::SetCursorScreenPos(ImVec2(bodyStart.x + 12.0f, bodyStart.y + 10.0f));
            ImGui::TextColored(kDangerRed, "已失效");
        } else {
            dl->AddRectFilled(bodyStart, thumbMax, IM_COL32(240, 244, 248, 255), 4.0f);
            dl->AddRect(bodyStart, thumbMax, IM_COL32(220, 228, 235, 255), 4.0f);
            ImGui::SetCursorScreenPos(ImVec2(bodyStart.x + 12.0f, bodyStart.y + 10.0f));
            ImGui::TextColored(kTextMuted, "加载中");
        }

        // 右侧展示图片标题与缓存状态
        const float textX = bodyStart.x + kThumbBoxW + 8.0f;
        ImGui::SetCursorScreenPos(ImVec2(textX, bodyStart.y + 2.0f));
        ImGui::PushTextWrapPos(bodyStart.x + bodyAvail.x);
        if (thumbView.state == ThumbnailState::Missing) {
            ImGui::TextColored(kDangerRed, "原图缓存已失效（可删除）");
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, kTextPrimary);
            ImGui::TextUnformatted(item.previewText.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::PopTextWrapPos();
    } else if (item.kind == core::ClipKind::File) {
        // 文件条目仅展示原文件名、项数与缓存状态，不暴露完整私有路径，也不自动打开文件
        ImGui::PushTextWrapPos(bodyStart.x + bodyAvail.x);
        if (item.assetMissing) {
            ImGui::TextColored(kDangerRed, "文件缓存已失效（不可回填，可删除）");
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, kTextPrimary);
            ImGui::TextUnformatted(item.previewText.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::PopTextWrapPos();

        if (isExpanded) {
            const auto expIt = expandedFileMembers_.find(item.id);
            if (expIt != expandedFileMembers_.end()) {
                ImGui::SetCursorScreenPos(ImVec2(bodyStart.x, bodyStart.y + 38.0f));
                ImGui::Separator();
                std::size_t shown = 0;
                for (const auto& member : expIt->second) {
                    if (shown >= 8U) {
                        break;
                    }
                    const std::string line =
                        std::string(member.format == "archive" ? "[压缩包] " : "[文件] ") +
                        member.displayName + " (" + FormatByteSize(member.bytes) + ")";
                    ImGui::TextColored(kTextMuted, "%s", line.c_str());
                    ++shown;
                }
            }
        }
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, kTextPrimary);
        ImGui::PushTextWrapPos(bodyStart.x + bodyAvail.x);
        ImGui::TextUnformatted(item.previewText.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }

    // 点击整张卡片任意非操作按钮区域即选中并写回粘贴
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
            // 写回失败时保留窗口和选区，不发送粘贴键
            statusBanner_ = "写回剪贴板失败（正被占用），已保留当前选择";
            break;
        case clipboard::PasteOutcome::CopiedOnly:
            statusBanner_ = "已复制到系统剪贴板";
            if (actions_.onHideWindow) {
                actions_.onHideWindow();
            }
            break;
        case clipboard::PasteOutcome::CopiedAndPasteSent:
            statusBanner_ = "已写回并发送粘贴";
            if (actions_.onHideWindow) {
                actions_.onHideWindow();
            }
            break;
        case clipboard::PasteOutcome::CopiedManualPasteRequired:
            statusBanner_ = "已复制，请手动粘贴";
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
        statusBanner_ = "已删除所选记录";
        dirty_ = true;
    }
}

void MainWindow::HandleKeyboardNavigation(bool imeComposing) {
    if (clearModalOpen_) {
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

void MainWindow::Render(bool imeComposing) {
    if (dirty_) {
        RefreshData();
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

    // 主界面采用纯白背景与紧凑边距
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kWhite);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 5.0f));
    ImGui::Begin("QuickClipMainRoot", nullptr, kRootFlags);

    // 1. 顶栏状态指示与右上角齿轮设置按钮
    const bool paused = actions_.isPaused ? actions_.isPaused() : false;
    ImGui::AlignTextToFramePadding();
    const ImVec2 dotPos = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddCircleFilled(
        ImVec2(dotPos.x + 6.0f, dotPos.y + 12.0f),
        4.0f,
        paused ? IM_COL32(217, 119, 6, 255) : IM_COL32(20, 101, 91, 255));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 15.0f);

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.97f, 0.99f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.90f, 0.94f, 0.99f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Text, paused ? ImVec4(0.75f, 0.35f, 0.05f, 1.0f) : kTextPrimary);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 3.0f));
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

    // 右上角 24x24 齿轮设置图标按钮
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - 24.0f);
    if (DrawSettingsGearButton()) {
        if (actions_.onOpenSettings) {
            actions_.onOpenSettings();
        }
    }

    // 2. 顶部 4 个分类标签（全部 / 文本 / 图片 / 文件）
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f);
    DrawCategoryTabs();

    // 3. 搜索输入栏 + 清空入口
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f);
    if (focusSearchNextFrame_) {
        ImGui::SetKeyboardFocusHere();
        focusSearchNextFrame_ = false;
    }
    const float clearBtnW = 54.0f;
    ImGui::SetNextItemWidth(std::max(100.0f, ImGui::GetContentRegionAvail().x - clearBtnW - 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, kCardBorder);
    if (ImGui::InputTextWithHint("##search", "搜索剪贴板历史...", searchBuffer_.data(), searchBuffer_.size())) {
        pageIndex_ = 0;
        dirty_ = true;
    }
    ImGui::SameLine(0.0f, 6.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, kDangerRed);
    if (ImGui::Button("清空", ImVec2(clearBtnW, 0.0f))) {
        clearIncludePinned_ = false;
        openClearModalRequested_ = true;
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(1);

    // 状态或热键降级轻提示（仅在存在提示时占用一行）
    if (!hotkeyNotice_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.35f, 0.05f, 1.0f));
        ImGui::TextWrapped("%s", hotkeyNotice_.c_str());
        ImGui::PopStyleColor();
    }
    if (!statusBanner_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, kPinBadgeText);
        ImGui::TextWrapped("%s", statusBanner_.c_str());
        ImGui::PopStyleColor();
    }
    if (stats_.memoryFallbackMode) {
        ImGui::PushStyleColor(ImGuiCol_Text, kDangerRed);
        ImGui::TextWrapped("存储临时降级为内存模式，退出后不落盘");
        ImGui::PopStyleColor();
    }

    // 4. 剪贴板历史卡片列表区
    constexpr float kFooterHeight = 32.0f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kCanvasListBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.92f, 0.94f, 0.96f, 1.00f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
    ImGui::BeginChild("ClipListRegion", ImVec2(0.0f, -kFooterHeight), true);

    if (items_.empty()) {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 28.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, kTextMuted);
        if (activeTab_ == ClipCategoryTab::Image) {
            ImGui::TextWrapped("暂无图片历史记录。\n截图或复制图片即可自动无损收录，单击卡片写回原图。");
        } else if (activeTab_ == ClipCategoryTab::File) {
            ImGui::TextWrapped("暂无文件历史记录。\n复制本地普通文件或压缩包（最多 32 个、总计 64 MiB）即可自动收录。");
        } else if (searchBuffer_[0] != '\0') {
            ImGui::TextWrapped("没有匹配的历史记录。");
        } else {
            ImGui::TextWrapped("暂无剪贴板历史记录。\n复制文本、图片、截图或本地文件即可自动收录，按 Enter 或单击写回粘贴。");
        }
        ImGui::PopStyleColor();
    } else {
        for (std::size_t i = 0; i < items_.size(); ++i) {
            DrawHistoryCard(i, items_[i]);
        }
    }

    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);

    // 5. 底部紧凑状态与分页栏
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 2.0f));
    if (ImGui::SmallButton("<") && pageIndex_ > 0) {
        --pageIndex_;
        dirty_ = true;
    }
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::TextColored(kTextMuted, "%zu", pageIndex_ + 1);
    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::SmallButton(">") && items_.size() == kPageSize) {
        ++pageIndex_;
        dirty_ = true;
    }
    ImGui::PopStyleVar(1);

    ImGui::SameLine(0.0f, 8.0f);
    const std::string statsLine =
        std::to_string(stats_.totalCount) + " 条 · " + FormatByteSize(stats_.totalBytes);
    ImGui::TextColored(kTextMuted, "%s", statsLine.c_str());

    const std::string hotkeyBadge = activeHotkey_.empty() ? "仅托盘" : activeHotkey_;
    const float hotkeyWidth = ImGui::CalcTextSize(hotkeyBadge.c_str()).x;
    const float hotkeyX = ImGui::GetWindowContentRegionMax().x - hotkeyWidth - 2.0f;
    if (hotkeyX > ImGui::GetCursorPosX() + 6.0f) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(hotkeyX);
        ImGui::TextColored(kBrandBlue, "%s", hotkeyBadge.c_str());
    }

    // 6. 清空历史二次确认模态框
    if (openClearModalRequested_) {
        ImGui::OpenPopup("确认清空历史");
        openClearModalRequested_ = false;
    }

    clearModalOpen_ = false;
    if (ImGui::BeginPopupModal("确认清空历史", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        clearModalOpen_ = true;
        ImGui::Checkbox("同时删除置顶记录", &clearIncludePinned_);
        ImGui::Separator();
        ImGui::PushTextWrapPos(300.0f);
        if (clearIncludePinned_) {
            ImGui::TextUnformatted("将删除全部历史记录（包含置顶记录），不会清空当前系统剪贴板。");
        } else {
            ImGui::TextUnformatted("将删除全部非置顶历史记录（保留置顶记录），不会清空当前系统剪贴板。");
        }
        ImGui::PopTextWrapPos();
        ImGui::Spacing();

        if (ImGui::Button("取消") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.078f, 0.396f, 0.357f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.059f, 0.325f, 0.294f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_Text, kWhite);
        if (ImGui::Button("确认清空")) {
            if (actions_.onClearHistory) {
                actions_.onClearHistory(clearIncludePinned_);
            }
            statusBanner_ = clearIncludePinned_ ? "已清空全部历史记录" : "已清空非置顶历史记录";
            dirty_ = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(3);
        ImGui::EndPopup();
    }

    HandleKeyboardNavigation(imeComposing);

    ImGui::End();
    ImGui::PopStyleVar(1);
    ImGui::PopStyleColor(1);
}

}  // namespace quickclip::ui
