/**
 * @file main_window.cpp
 * @brief 第二阶段基础主历史列表界面实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "ui/main_window.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>

namespace quickclip::ui {

namespace {

/**
 * @brief 将字节大小格式化为人类易读字符串（B / KiB / MiB）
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

}  // namespace

MainWindow::MainWindow(storage::SqliteStorage& storage, MainWindowActions actions)
    : storage_(storage), actions_(std::move(actions)) {}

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

void MainWindow::RefreshData() {
    const std::string_view query(searchBuffer_.data());
    items_ = storage_.ListSummaries(query, kPageSize, pageIndex_ * kPageSize);
    stats_ = storage_.GetStats();

    // 若当前页已空且不是第一页，自动回退到上一页
    if (items_.empty() && pageIndex_ > 0) {
        --pageIndex_;
        items_ = storage_.ListSummaries(query, kPageSize, pageIndex_ * kPageSize);
    }

    // 严格按稳定记录 ID 校准选区：新记录到达时不抢走原选中项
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

void MainWindow::CommitSelection(std::int64_t clipId, bool autoPaste) {
    if (clipId == 0 || !actions_.onCommitClip) {
        return;
    }

    const clipboard::PasteOutcome outcome = actions_.onCommitClip(clipId, autoPaste);
    switch (outcome) {
        case clipboard::PasteOutcome::WriteFailed:
            // 写回失败严格保留窗口与选区，绝不发送粘贴键
            statusBanner_ = "写回剪贴板失败（可能正被其他程序占用），已保留当前选择";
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
            // 权限隔离（UIPI）或目标窗口切换时明确提示手动粘贴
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
    // 预先选择相邻项作为删除后的新选区，避免焦点跳回首行
    std::int64_t nextSelectedId = 0;
    if (index + 1 < items_.size()) {
        nextSelectedId = items_[index + 1].id;
    } else if (index > 0) {
        nextSelectedId = items_[index - 1].id;
    }

    if (storage_.DeleteById(targetId)) {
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

    // Esc 取消并隐藏窗口，绝不修改当前系统剪贴板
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
        }
    } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
        if (currentIndex > 0) {
            selectedClipId_ = items_[currentIndex - 1].id;
        }
    } else if (!imeComposing &&
               (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
        // 输入法组合未提交时严格禁止触发粘贴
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

    ImGui::Begin("QuickClipMainRoot", nullptr, kRootFlags);

    // 1. 顶部操作区：监听状态、搜索框、清空按钮
    const bool paused = actions_.isPaused ? actions_.isPaused() : false;
    ImGui::TextUnformatted(paused ? "[已暂停记录]" : "[正在记录]");
    ImGui::SameLine();
    if (ImGui::SmallButton(paused ? "恢复记录" : "暂停记录")) {
        if (actions_.onTogglePause) {
            actions_.onTogglePause();
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("清空历史...")) {
        clearIncludePinned_ = false;
        openClearModalRequested_ = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("设置")) {
        if (actions_.onOpenSettings) {
            actions_.onOpenSettings();
        }
    }

    if (focusSearchNextFrame_) {
        ImGui::SetKeyboardFocusHere();
        focusSearchNextFrame_ = false;
    }
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::InputTextWithHint("##search", "搜索纯文本历史（方向键选择，Enter 粘贴，Esc 取消）",
                                 searchBuffer_.data(), searchBuffer_.size())) {
        pageIndex_ = 0;
        dirty_ = true;
    }

    if (!hotkeyNotice_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.35f, 0.05f, 1.0f));
        ImGui::TextUnformatted(hotkeyNotice_.c_str());
        ImGui::PopStyleColor();
    }
    if (!statusBanner_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.42f, 0.38f, 1.0f));
        ImGui::TextUnformatted(statusBanner_.c_str());
        ImGui::PopStyleColor();
    }
    if (stats_.memoryFallbackMode) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.78f, 0.16f, 0.16f, 1.0f));
        ImGui::TextUnformatted("存储临时降级为内存模式：退出后本次会话历史不落盘");
        ImGui::PopStyleColor();
    }

    ImGui::Separator();

    // 2. 主历史摘要列表区域（为底部分页与统计栏预留固定高度）
    const float footerHeight = 58.0f;
    ImGui::BeginChild("ClipListRegion", ImVec2(0.0f, -footerHeight), true);

    if (items_.empty()) {
        if (searchBuffer_[0] != '\0') {
            ImGui::TextUnformatted("没有匹配的文本历史记录。");
        } else {
            ImGui::TextUnformatted("暂无文本历史记录，复制任意纯文本即可自动收录。");
        }
    } else {
        for (std::size_t i = 0; i < items_.size(); ++i) {
            const core::ClipSummary& item = items_[i];
            // 控件 ID 绑定稳定记录 ID，绝不绑定易变行号
            ImGui::PushID(static_cast<int>(item.id & 0x7FFFFFFFLL));
            ImGui::PushID(static_cast<int>((item.id >> 31) & 0x7FFFFFFFLL));

            const bool isSelected = (item.id == selectedClipId_);
            ImGui::BeginGroup();

            // 主行选择区：单击直接写回并粘贴，满足第一阶段 3.1 规则
            const std::string headerLabel = item.pinned ? "[置顶] " : "";
            if (ImGui::Selectable("##row", isSelected, ImGuiSelectableFlags_AllowOverlap, ImVec2(0.0f, 38.0f))) {
                selectedClipId_ = item.id;
                CommitSelection(item.id, true);
            }

            // 在 Selectable 上方按原始数据安全绘制摘要文本（禁止 printf 格式串）
            const ImVec2 itemMin = ImGui::GetItemRectMin();
            ImGui::SetCursorScreenPos(ImVec2(itemMin.x + 6.0f, itemMin.y + 4.0f));
            if (!headerLabel.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.45f, 0.40f, 1.0f));
                ImGui::TextUnformatted(headerLabel.c_str());
                ImGui::PopStyleColor();
                ImGui::SameLine(0.0f, 0.0f);
            }
            ImGui::TextUnformatted(item.previewText.c_str());

            // 操作按钮行：置顶、仅复制、删除与字节数标签
            const std::string metaSize = FormatByteSize(item.bytes);
            ImGui::TextDisabled("%s", metaSize.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(item.pinned ? "取消置顶" : "置顶")) {
                if (storage_.SetPinned(item.id, !item.pinned)) {
                    dirty_ = true;
                }
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("仅复制")) {
                selectedClipId_ = item.id;
                CommitSelection(item.id, false);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("删除")) {
                DeleteItemAt(i);
            }

            ImGui::EndGroup();
            ImGui::Separator();

            ImGui::PopID();
            ImGui::PopID();
        }
    }

    ImGui::EndChild();

    // 3. 底部分页与状态栏
    if (ImGui::SmallButton("上一页") && pageIndex_ > 0) {
        --pageIndex_;
        dirty_ = true;
    }
    ImGui::SameLine();
    ImGui::Text("第 %zu 页", pageIndex_ + 1);
    ImGui::SameLine();
    if (ImGui::SmallButton("下一页") && items_.size() == kPageSize) {
        ++pageIndex_;
        dirty_ = true;
    }
    ImGui::SameLine();
    const std::string statsLine =
        "共 " + std::to_string(stats_.totalCount) + " 条（置顶 " + std::to_string(stats_.pinnedCount) +
        " 条） · " + FormatByteSize(stats_.totalBytes);
    ImGui::TextUnformatted(statsLine.c_str());

    const std::string hotkeyLine =
        "快捷键: " + (activeHotkey_.empty() ? std::string("仅托盘") : activeHotkey_);
    ImGui::TextDisabled("%s", hotkeyLine.c_str());

    // 4. 清空历史二次确认模态框（明确区分是否包含置顶，且声明不清空当前系统剪贴板）
    if (openClearModalRequested_) {
        ImGui::OpenPopup("确认清空历史");
        openClearModalRequested_ = false;
    }

    clearModalOpen_ = false;
    if (ImGui::BeginPopupModal("确认清空历史", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        clearModalOpen_ = true;
        ImGui::Checkbox("同时删除置顶记录", &clearIncludePinned_);
        ImGui::Separator();
        if (clearIncludePinned_) {
            ImGui::TextUnformatted("将删除全部历史记录（包含置顶记录），不会清空当前系统剪贴板。");
        } else {
            ImGui::TextUnformatted("将删除全部非置顶历史记录（保留置顶记录），不会清空当前系统剪贴板。");
        }

        if (ImGui::Button("取消") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("确认清空")) {
            if (actions_.onClearHistory) {
                actions_.onClearHistory(clearIncludePinned_);
            }
            statusBanner_ = clearIncludePinned_ ? "已清空全部历史记录" : "已清空非置顶历史记录";
            dirty_ = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    HandleKeyboardNavigation(imeComposing);

    ImGui::End();
}

}  // namespace quickclip::ui
