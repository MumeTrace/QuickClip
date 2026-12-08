/**
 * @file settings_window.cpp
 * @brief QuickClip 原生 ImGui 设置中心视图控制器实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "ui/settings_window.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <unordered_set>

#include "core/config.h"

namespace quickclip::ui {

namespace {

/** 宽窄窗口导航切换阈值（严格对应第一阶段设计文档 2.2 节 560 px 规则） */
constexpr float kNarrowLayoutThresholdPx = 560.0f;

/** 1 MiB 常量 */
constexpr std::uint64_t kOneMiB = 1024ULL * 1024ULL;

/**
 * @brief 将字节数格式化为易读文本
 *
 * @param bytes 字节数
 * @return 格式化后的文本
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

}  // namespace

SettingsWindow::SettingsWindow(storage::SqliteStorage& storage, SettingsActions actions)
    : storage_(storage), actions_(std::move(actions)) {}

void SettingsWindow::SyncFromConfig(const core::AppConfig& config,
                                    std::string activeHotkey,
                                    std::string hotkeyNotice) {
    draftMaxCount_ = static_cast<int>(std::clamp<std::uint32_t>(config.maxHistoryCount, 1U, 100000U));
    appliedQuotaBytes_ = std::max<std::uint64_t>(config.maxCacheBytes, kOneMiB);
    draftQuotaMiB_ = static_cast<int>(std::clamp<std::uint64_t>(appliedQuotaBytes_ / kOneMiB, 1ULL, 65536ULL));
    paused_ = config.paused;
    strictMode_ = config.strictMode;
    primaryHotkeyIndex_ = (config.primaryHotkey == "Ctrl+Alt+V") ? 1 : 0;

    // 拼接多行排除应用文本至编辑缓冲区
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
    dirty_ = true;
}

bool SettingsWindow::HasActiveModal() const noexcept {
    return activeModal_ != ConfirmModalKind::None || pendingModal_ != ConfirmModalKind::None;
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

void SettingsWindow::Render() {
    if (dirty_) {
        stats_ = storage_.GetStats();
        dirty_ = false;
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

    ImGui::Begin("QuickClipSettingsRoot", nullptr, kRootFlags);

    // 1. 顶部常驻栏：返回按钮、标题、实时监听状态
    if (ImGui::Button("<- 返回剪贴板")) {
        if (actions_.onBackToClipboard) {
            actions_.onBackToClipboard();
        }
    }
    ImGui::SameLine();
    ImGui::TextUnformatted("QuickClip / 设置中心");
    ImGui::SameLine();

    const char* statusText = paused_ ? "[已暂停记录]" : "[正在记录]";
    const float statusWidth = ImGui::CalcTextSize(statusText).x;
    const float rightCursorX = ImGui::GetWindowContentRegionMax().x - statusWidth;
    if (rightCursorX > ImGui::GetCursorPosX() + 12.0f) {
        ImGui::SetCursorPosX(rightCursorX);
    }
    ImGui::PushStyleColor(
        ImGuiCol_Text,
        paused_ ? ImVec4(0.75f, 0.35f, 0.05f, 1.0f) : ImVec4(0.06f, 0.45f, 0.38f, 1.0f));
    ImGui::TextUnformatted(statusText);
    ImGui::PopStyleColor();

    ImGui::Separator();

    // 2. 响应式导航布局：宽度 <= 560px 时分类移至顶部，宽窗口采用左侧导航 + 右侧内容
    const float availableWidth = ImGui::GetContentRegionAvail().x;
    const bool isNarrow = availableWidth <= kNarrowLayoutThresholdPx;

    auto drawTabButton = [this](const char* label, SettingsTab tab, float width) {
        const bool selected = (activeTab_ == tab);
        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.84f, 0.93f, 0.91f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.03f, 0.35f, 0.30f, 1.0f));
        }
        if (ImGui::Button(label, ImVec2(width, 32.0f))) {
            // 切换分类仅切视图，不重置页内表单草稿
            activeTab_ = tab;
            feedbackMessage_.clear();
        }
        if (selected) {
            ImGui::PopStyleColor(2);
        }
    };

    if (isNarrow) {
        const float tabWidth = std::max(80.0f, (availableWidth - 16.0f) / 3.0f);
        drawTabButton("存储与上限", SettingsTab::StorageAndLimits, tabWidth);
        ImGui::SameLine();
        drawTabButton("设置", SettingsTab::GeneralAndPrivacy, tabWidth);
        ImGui::SameLine();
        drawTabButton("关于", SettingsTab::About, tabWidth);
        ImGui::Separator();

        ImGui::BeginChild("SettingsContentNarrow", ImVec2(0.0f, -28.0f), false);
        if (activeTab_ == SettingsTab::StorageAndLimits) {
            RenderStorageTab();
        } else if (activeTab_ == SettingsTab::GeneralAndPrivacy) {
            RenderGeneralTab();
        } else {
            RenderAboutTab();
        }
        ImGui::EndChild();
    } else {
        ImGui::BeginChild("SettingsSidebar", ImVec2(148.0f, -28.0f), true);
        drawTabButton("存储与上限", SettingsTab::StorageAndLimits, -1.0f);
        drawTabButton("设置", SettingsTab::GeneralAndPrivacy, -1.0f);
        drawTabButton("关于", SettingsTab::About, -1.0f);
        ImGui::EndChild();

        ImGui::SameLine();

        ImGui::BeginChild("SettingsContentWide", ImVec2(0.0f, -28.0f), true);
        if (activeTab_ == SettingsTab::StorageAndLimits) {
            RenderStorageTab();
        } else if (activeTab_ == SettingsTab::GeneralAndPrivacy) {
            RenderGeneralTab();
        } else {
            RenderAboutTab();
        }
        ImGui::EndChild();
    }

    // 3. 底部统一状态反馈区
    if (!feedbackMessage_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.42f, 0.38f, 1.0f));
        ImGui::TextUnformatted(feedbackMessage_.c_str());
        ImGui::PopStyleColor();
    }

    RenderConfirmModal();

    // Esc 在无确认框打开时返回剪贴板列表
    if (activeModal_ == ConfirmModalKind::None && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (actions_.onBackToClipboard) {
            actions_.onBackToClipboard();
        }
    }

    ImGui::End();
}

void SettingsWindow::RenderStorageTab() {
    ImGui::TextUnformatted("存储与上限");
    ImGui::TextDisabled("管理保留的历史条数与本地缓存空间（按最旧的非置顶记录优先淘汰）。");
    ImGui::Spacing();

    // 1. 历史与缓存当前用量展示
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
    ImGui::ProgressBar(ratio, ImVec2(-1.0f, 18.0f));
    if (stats_.memoryFallbackMode) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.78f, 0.16f, 0.16f, 1.0f));
        ImGui::TextUnformatted("当前处于内存临时降级模式（磁盘数据库异常，未覆盖原库）。");
        ImGui::PopStyleColor();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 2. 双限额配置与实时淘汰预估（输入时只预估，绝不直接清理）
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputInt("历史上限（条，1~100000）", &draftMaxCount_);
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputInt("缓存配额（MiB，1~65536）", &draftQuotaMiB_);

    const bool inputValid =
        (draftMaxCount_ >= 1 && draftMaxCount_ <= 100000) &&
        (draftQuotaMiB_ >= 1 && draftQuotaMiB_ <= 65536);

    bool canApply = false;
    std::string estimateText;
    if (!inputValid) {
        estimateText = "请输入有效范围内的整数（条数 1~100000，配额 1~65536 MiB）。";
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.78f, 0.16f, 0.16f, 1.0f));
        ImGui::TextWrapped("%s", estimateText.c_str());
        ImGui::PopStyleColor();
    } else {
        const auto est = storage_.EstimateEvictionForLimits(
            static_cast<std::uint32_t>(draftMaxCount_),
            static_cast<std::uint64_t>(draftQuotaMiB_) * kOneMiB);
        if (!est.applicable) {
            estimateText = "置顶记录已超过新上限，请提高限额或先取消部分置顶。";
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.78f, 0.16f, 0.16f, 1.0f));
            ImGui::TextWrapped("%s", estimateText.c_str());
            ImGui::PopStyleColor();
        } else {
            canApply = true;
            estimateText = "应用后预计淘汰 " + std::to_string(est.willEvictCount) + " 条非置顶记录。";
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.42f, 0.38f, 1.0f));
            ImGui::TextWrapped("%s", estimateText.c_str());
            ImGui::PopStyleColor();
        }
    }

    ImGui::BeginDisabled(!canApply);
    if (ImGui::Button("应用上限")) {
        pendingModal_ = ConfirmModalKind::ApplyLimits;
        modalTitle_ = "应用新上限？";
        modalDetail_ = estimateText + "\n取消则保留原配额与历史。";
    }
    ImGui::EndDisabled();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 3. 清空历史区（默认保留置顶；勾选包含置顶后确认框文案明确提示）
    ImGui::TextUnformatted("清空历史");
    ImGui::Checkbox("同时删除置顶记录", &clearIncludePinned_);
    if (ImGui::Button("清空历史...")) {
        pendingModal_ = ConfirmModalKind::ClearHistory;
        modalTitle_ = "确认清空历史？";
        modalDetail_ = clearIncludePinned_
                           ? "本次清空将【包含置顶记录】在内删除全部历史。不会修改当前系统剪贴板。"
                           : "将删除全部非置顶历史（保留置顶记录）。不会修改当前系统剪贴板。";
    }
}

void SettingsWindow::RenderGeneralTab() {
    ImGui::TextUnformatted("记录与隐私");
    ImGui::Spacing();

    if (ImGui::Checkbox("暂停记录", &paused_)) {
        if (actions_.onSetPaused) {
            actions_.onSetPaused(paused_);
        }
        feedbackMessage_ = paused_ ? "已暂停剪贴板记录，已有历史保持不变。" : "已恢复剪贴板记录。";
    }

    if (ImGui::Checkbox("严格模式：跳过来源不明的复制", &strictMode_)) {
        if (actions_.onSetStrictMode) {
            actions_.onSetStrictMode(strictMode_);
        }
        feedbackMessage_ = strictMode_ ? "已开启严格模式。" : "已关闭严格模式。";
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("排除应用（每行填写一个进程名，例如 KeePass.exe）");
    ImGui::InputTextMultiline(
        "##excluded_apps",
        excludedAppsBuffer_.data(),
        excludedAppsBuffer_.size(),
        ImVec2(-1.0f, 88.0f));

    if (ImGui::Button("保存排除应用列表")) {
        const auto parsed = ParseExcludedAppsMultiline(excludedAppsBuffer_.data());
        if (actions_.onSetExcludedApps) {
            actions_.onSetExcludedApps(parsed);
        }
        feedbackMessage_ = "已保存排除应用列表（共 " + std::to_string(parsed.size()) + " 项）。";
    }

    ImGui::TextDisabled("说明：系统声明禁止历史的内容始终跳过；未标记密码可能与普通文本无异，不按位数猜测密码。");

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 唤出快捷键切换
    ImGui::TextUnformatted("唤出方式");
    static constexpr const char* kHotkeyOptions[2] = {"Win+V", "Ctrl+Alt+V"};
    ImGui::SetNextItemWidth(180.0f);
    if (ImGui::Combo("首选快捷键", &primaryHotkeyIndex_, kHotkeyOptions, 2)) {
        if (actions_.onChangePrimaryHotkey) {
            feedbackMessage_ = actions_.onChangePrimaryHotkey(kHotkeyOptions[primaryHotkeyIndex_]);
        }
    }
    const std::string activeLine = "当前生效热键：" + (activeHotkey_.empty() ? std::string("仅托盘入口") : activeHotkey_);
    ImGui::TextUnformatted(activeLine.c_str());
    if (!hotkeyNotice_.empty()) {
        ImGui::TextWrapped("%s", hotkeyNotice_.c_str());
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // 界面壁纸阶段占位说明（与第一阶段/第六阶段文档保持完全透明一致）
    ImGui::TextUnformatted("界面壁纸");
    ImGui::TextDisabled("双窗口独立壁纸、实时裁剪与原生渲染归属第六阶段（UI 美化），当前第二阶段聚焦纯文本核心与稳定交互。");

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (ImGui::Button("恢复默认设置...")) {
        pendingModal_ = ConfirmModalKind::ResetDefaults;
        modalTitle_ = "恢复默认设置？";
        modalDetail_ = "将重置上限（500 条 / 256 MiB）、隐私配置和首选快捷键（Win+V），保留现有历史记录，不会找回已清除的条目。";
    }
}

void SettingsWindow::RenderAboutTab() {
    ImGui::TextUnformatted("QuickClip");
    ImGui::TextDisabled("轻量级 Windows 本地剪贴板历史管理器（C++20 / Dear ImGui / DX11 / SQLite3）");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Text("软件版本：v%s（第二阶段：基础文本复制粘贴）", QUICKCLIP_VERSION_STRING);
    ImGui::Text("数据库结构版本：v%d（SQLite3）", storage::kSupportedSchemaVersion);
    ImGui::TextWrapped("受管数据目录：%s", dataDirDisplay_.c_str());
    ImGui::TextWrapped("当前唤出方式：%s", activeHotkey_.empty() ? "仅系统托盘" : activeHotkey_.c_str());
    if (!hotkeyNotice_.empty()) {
        ImGui::TextWrapped("热键状态：%s", hotkeyNotice_.c_str());
    }
    ImGui::Spacing();
    ImGui::TextDisabled("历史数据与程序安装目录完全分离，严格遵守本地隐私过滤规则，不上传云端。");
}

void SettingsWindow::RenderConfirmModal() {
    if (pendingModal_ != ConfirmModalKind::None) {
        activeModal_ = pendingModal_;
        pendingModal_ = ConfirmModalKind::None;
        ImGui::OpenPopup("QuickClipConfirmDialog");
    }

    if (ImGui::BeginPopupModal("QuickClipConfirmDialog", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(modalTitle_.c_str());
        ImGui::Separator();
        ImGui::PushTextWrapPos(380.0f);
        ImGui::TextUnformatted(modalDetail_.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();

        if (ImGui::Button("取消") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            activeModal_ = ConfirmModalKind::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("确认")) {
            if (activeModal_ == ConfirmModalKind::ApplyLimits && actions_.onApplyLimits) {
                std::uint64_t evicted = 0;
                const std::uint64_t newBytes = static_cast<std::uint64_t>(draftQuotaMiB_) * kOneMiB;
                if (actions_.onApplyLimits(static_cast<std::uint32_t>(draftMaxCount_), newBytes, evicted)) {
                    appliedQuotaBytes_ = newBytes;
                    feedbackMessage_ = "上限已应用，共淘汰 " + std::to_string(evicted) + " 条非置顶记录。";
                    dirty_ = true;
                } else {
                    feedbackMessage_ = "应用失败：置顶记录已超过新上限。";
                }
            } else if (activeModal_ == ConfirmModalKind::ClearHistory && actions_.onClearHistory) {
                actions_.onClearHistory(clearIncludePinned_);
                feedbackMessage_ = clearIncludePinned_ ? "已清空全部历史（含置顶）。" : "已清空非置顶历史（保留置顶）。";
                dirty_ = true;
            } else if (activeModal_ == ConfirmModalKind::ResetDefaults && actions_.onResetDefaults) {
                actions_.onResetDefaults();
                feedbackMessage_ = "已恢复默认设置，现有历史记录已保留。";
                dirty_ = true;
            }
            activeModal_ = ConfirmModalKind::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else if (activeModal_ != ConfirmModalKind::None) {
        activeModal_ = ConfirmModalKind::None;
    }
}

}  // namespace quickclip::ui
