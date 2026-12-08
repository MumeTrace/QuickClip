/**
 * @file settings_window.cpp
 * @brief QuickClip 原生 ImGui 设置中心视图控制器实现（严格还原设置界面原型.html 配色与卡片布局）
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

/** 宽窄窗口导航切换阈值（严格对应原型 @media(max-width:560px) 规则） */
constexpr float kNarrowLayoutThresholdPx = 560.0f;

/** 1 MiB 常量 */
constexpr std::uint64_t kOneMiB = 1024ULL * 1024ULL;

/** 设置界面原型精确色板（来自 prototype/设置界面原型.html） */
constexpr ImVec4 kPageBg = ImVec4(0.957f, 0.969f, 0.980f, 1.00f);          // #F4F7FA
constexpr ImVec4 kCardBg = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);          // #FFFFFF
constexpr ImVec4 kCardBorder = ImVec4(0.863f, 0.894f, 0.906f, 1.00f);      // #DCE4E7
constexpr ImVec4 kHeaderBorder = ImVec4(0.812f, 0.855f, 0.878f, 1.00f);    // #CFDAE0
constexpr ImVec4 kInputBorder = ImVec4(0.667f, 0.737f, 0.769f, 1.00f);     // #AABCC4
constexpr ImVec4 kTextPrimary = ImVec4(0.098f, 0.204f, 0.275f, 1.00f);     // #193446
constexpr ImVec4 kTextSub = ImVec4(0.325f, 0.420f, 0.475f, 1.00f);         // #536B79
constexpr ImVec4 kNavActiveBg = ImVec4(0.839f, 0.929f, 0.914f, 1.00f);     // #D6EDE9
constexpr ImVec4 kNavActiveText = ImVec4(0.027f, 0.345f, 0.306f, 1.00f);   // #07584E
constexpr ImVec4 kPrimaryBtnBg = ImVec4(0.078f, 0.396f, 0.357f, 1.00f);    // #14655B
constexpr ImVec4 kPrimaryBtnHover = ImVec4(0.059f, 0.329f, 0.298f, 1.00f);
constexpr ImVec4 kPrimaryBtnActive = ImVec4(0.043f, 0.267f, 0.239f, 1.00f);
constexpr ImVec4 kOutputTeal = ImVec4(0.094f, 0.369f, 0.333f, 1.00f);      // #185E55
constexpr ImVec4 kDangerRed = ImVec4(0.569f, 0.184f, 0.208f, 1.00f);       // #912F35
constexpr ImVec4 kWhite = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);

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

/**
 * @brief 开启一张符合原型 article 样式的纯白圆角卡片（#FFFFFF + 1px #DCE4E7 + 10px 圆角 + 16px 内边距）
 *
 * @param id 卡片唯一标识
 */
void BeginArticleCard(const char* id) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kCardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, kCardBorder);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 14.0f));
    ImGui::BeginChild(
        id,
        ImVec2(0.0f, 0.0f),
        ImGuiChildFlags_Border | ImGuiChildFlags_AutoResizeY,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}

/**
 * @brief 结束当前原型卡片并补足卡片间 12px 间距
 */
void EndArticleCard() {
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    ImGui::Dummy(ImVec2(0.0f, 6.0f));
}

/**
 * @brief 绘制原型 .primary 深青绿主按钮（#14655B 白字 6px 圆角）
 *
 * @param label 按钮文本
 * @return true 按钮被点击
 */
bool DrawPrimaryButton(const char* label) {
    ImGui::PushStyleColor(ImGuiCol_Button, kPrimaryBtnBg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kPrimaryBtnHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, kPrimaryBtnActive);
    ImGui::PushStyleColor(ImGuiCol_Text, kWhite);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f, 7.0f));
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
    return clicked;
}

/**
 * @brief 绘制原型普通白底描边按钮或 .danger 砖红字按钮
 *
 * @param label 按钮文本
 * @param danger true 使用砖红文字 #912F35
 * @return true 按钮被点击
 */
bool DrawOutlinedButton(const char* label, bool danger = false) {
    ImGui::PushStyleColor(ImGuiCol_Button, kWhite);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.957f, 0.969f, 0.980f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.910f, 0.935f, 0.955f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Border, kInputBorder);
    ImGui::PushStyleColor(ImGuiCol_Text, danger ? kDangerRed : kTextPrimary);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 7.0f));
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(5);
    return clicked;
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

    // 严格按设置界面原型.html 应用 #F4F7FA 淡灰青底色与统一输入边框
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kPageBg);
    ImGui::PushStyleColor(ImGuiCol_Text, kTextPrimary);
    ImGui::PushStyleColor(ImGuiCol_Border, kInputBorder);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0f, 16.0f));
    ImGui::Begin("QuickClipSettingsRoot", nullptr, kRootFlags);

    // 1. 顶部常驻 Header（对齐原型 header：左侧 QuickClip / 设置中心 + 返回，右侧常驻监听状态）
    if (DrawOutlinedButton("<- 返回剪贴板")) {
        if (actions_.onBackToClipboard) {
            actions_.onBackToClipboard();
        }
    }
    ImGui::SameLine(0.0f, 12.0f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kTextPrimary, "QuickClip");
    ImGui::SameLine(0.0f, 4.0f);
    ImGui::TextColored(kTextSub, "/ 设置中心");

    const char* statusText = paused_ ? "已暂停 · 本地" : "正在记录 · 本地";
    const float statusWidth = ImGui::CalcTextSize(statusText).x;
    const float rightCursorX = ImGui::GetWindowContentRegionMax().x - statusWidth;
    if (rightCursorX > ImGui::GetCursorPosX() + 12.0f) {
        ImGui::SameLine();
        ImGui::SetCursorPosX(rightCursorX);
    } else {
        ImGui::SameLine();
    }
    ImGui::TextColored(paused_ ? ImVec4(0.75f, 0.35f, 0.05f, 1.0f) : kTextSub, "%s", statusText);

    ImGui::Dummy(ImVec2(0.0f, 4.0f));
    ImGui::PushStyleColor(ImGuiCol_Separator, kHeaderBorder);
    ImGui::Separator();
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0.0f, 8.0f));

    // 2. 响应式导航布局：宽度 <= 560px 时顶部横向，宽窗时左侧 152px 导航 + 右侧卡片内容
    const float availableWidth = ImGui::GetContentRegionAvail().x;
    const bool isNarrow = availableWidth <= kNarrowLayoutThresholdPx;

    auto drawNavButton = [this](const char* label, SettingsTab tab, float width, bool centerAlign) {
        const bool selected = (activeTab_ == tab);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(centerAlign ? 0.5f : 0.0f, 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 8.0f));

        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, kNavActiveBg);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kNavActiveBg);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, kNavActiveBg);
            ImGui::PushStyleColor(ImGuiCol_Text, kNavActiveText);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.89f, 0.93f, 0.94f, 0.65f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, kNavActiveBg);
            ImGui::PushStyleColor(ImGuiCol_Text, kTextPrimary);
        }

        if (ImGui::Button(label, ImVec2(width, 34.0f))) {
            // 切换分类绝不重置当前页未应用的草稿配置
            activeTab_ = tab;
            feedbackMessage_.clear();
        }
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(4);
    };

    const float footerReserve = 26.0f;
    if (isNarrow) {
        const float tabW = std::max(84.0f, (availableWidth - 16.0f) / 3.0f);
        drawNavButton("存储与上限", SettingsTab::StorageAndLimits, tabW, true);
        ImGui::SameLine(0.0f, 8.0f);
        drawNavButton("设置", SettingsTab::GeneralAndPrivacy, tabW, true);
        ImGui::SameLine(0.0f, 8.0f);
        drawNavButton("关于", SettingsTab::About, tabW, true);
        ImGui::Dummy(ImVec2(0.0f, 6.0f));

        ImGui::PushStyleColor(ImGuiCol_ChildBg, kPageBg);
        ImGui::BeginChild("SettingsBodyNarrow", ImVec2(0.0f, -footerReserve), false);
        if (activeTab_ == SettingsTab::StorageAndLimits) {
            RenderStorageTab();
        } else if (activeTab_ == SettingsTab::GeneralAndPrivacy) {
            RenderGeneralTab();
        } else {
            RenderAboutTab();
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    } else {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, kPageBg);
        ImGui::BeginChild("SettingsNavWide", ImVec2(152.0f, -footerReserve), false);
        drawNavButton("存储与上限", SettingsTab::StorageAndLimits, -1.0f, false);
        drawNavButton("设置", SettingsTab::GeneralAndPrivacy, -1.0f, false);
        drawNavButton("关于", SettingsTab::About, -1.0f, false);
        ImGui::EndChild();

        ImGui::SameLine(0.0f, 20.0f);

        ImGui::BeginChild("SettingsBodyWide", ImVec2(0.0f, -footerReserve), false);
        if (activeTab_ == SettingsTab::StorageAndLimits) {
            RenderStorageTab();
        } else if (activeTab_ == SettingsTab::GeneralAndPrivacy) {
            RenderGeneralTab();
        } else {
            RenderAboutTab();
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    // 3. 底部反馈输出区（对应原型 output#msg）
    if (!feedbackMessage_.empty()) {
        ImGui::TextColored(kOutputTeal, "%s", feedbackMessage_.c_str());
    }

    RenderConfirmModal();

    if (activeModal_ == ConfirmModalKind::None && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (actions_.onBackToClipboard) {
            actions_.onBackToClipboard();
        }
    }

    ImGui::End();
    ImGui::PopStyleVar(1);
    ImGui::PopStyleColor(3);
}

void SettingsWindow::RenderStorageTab() {
    ImGui::TextColored(kTextPrimary, "存储与上限");
    ImGui::TextColored(kTextSub, "管理保留的历史条数与本地缓存空间。");
    ImGui::Dummy(ImVec2(0.0f, 6.0f));

    // 卡片 1：历史与缓存用量 + 15px 进度条（对应原型 meter）
    BeginArticleCard("##card_usage");
    ImGui::TextColored(kTextPrimary, "历史与缓存");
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
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.890f, 0.922f, 0.933f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, kPrimaryBtnBg);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::ProgressBar(ratio, ImVec2(-1.0f, 15.0f), "");
    ImGui::PopStyleVar(1);
    ImGui::PopStyleColor(2);

    ImGui::TextColored(kTextSub, "按最旧的非置顶记录优先清理；置顶记录不会被静默淘汰。");
    if (stats_.memoryFallbackMode) {
        ImGui::TextColored(kDangerRed, "当前处于内存临时降级模式（磁盘数据库异常，未覆盖原库）。");
    }
    EndArticleCard();

    // 卡片 2：双限额表单与实时淘汰预估
    BeginArticleCard("##card_limits");
    ImGui::TextColored(kTextPrimary, "双限额设置");
    ImGui::Spacing();

    ImGui::SetNextItemWidth(140.0f);
    ImGui::InputInt("历史上限（条，1~100000）", &draftMaxCount_);
    ImGui::SetNextItemWidth(140.0f);
    ImGui::InputInt("缓存配额（MiB，1~65536）", &draftQuotaMiB_);

    const bool inputValid =
        (draftMaxCount_ >= 1 && draftMaxCount_ <= 100000) &&
        (draftQuotaMiB_ >= 1 && draftQuotaMiB_ <= 65536);

    bool canApply = false;
    std::string estimateText;
    if (!inputValid) {
        estimateText = "请输入范围内的整数（条数 1~100000，配额 1~65536 MiB）。";
        ImGui::TextColored(kDangerRed, "%s", estimateText.c_str());
    } else {
        const auto est = storage_.EstimateEvictionForLimits(
            static_cast<std::uint32_t>(draftMaxCount_),
            static_cast<std::uint64_t>(draftQuotaMiB_) * kOneMiB);
        if (!est.applicable) {
            estimateText = "置顶记录已超过上限，请提高限额或先取消置顶。";
            ImGui::TextColored(kDangerRed, "%s", estimateText.c_str());
        } else {
            canApply = true;
            estimateText = "应用后将淘汰 " + std::to_string(est.willEvictCount) + " 条非置顶记录。";
            ImGui::TextColored(kOutputTeal, "%s", estimateText.c_str());
        }
    }

    ImGui::Spacing();
    ImGui::BeginDisabled(!canApply);
    if (DrawPrimaryButton("应用上限")) {
        pendingModal_ = ConfirmModalKind::ApplyLimits;
        modalTitle_ = "应用新上限？";
        modalDetail_ = estimateText + "\n取消则保留原配额与历史。";
    }
    ImGui::EndDisabled();
    EndArticleCard();

    // 卡片 3：清空历史
    BeginArticleCard("##card_clear");
    ImGui::TextColored(kTextPrimary, "清空历史");
    ImGui::Spacing();
    ImGui::Checkbox("同时删除置顶记录", &clearIncludePinned_);
    ImGui::Spacing();
    if (DrawOutlinedButton("清空历史…", true)) {
        pendingModal_ = ConfirmModalKind::ClearHistory;
        modalTitle_ = "清空历史？";
        modalDetail_ = clearIncludePinned_
                           ? "包括置顶记录。不会修改当前系统剪贴板。"
                           : "置顶记录将保留。不会修改当前系统剪贴板。";
    }
    EndArticleCard();
}

void SettingsWindow::RenderGeneralTab() {
    ImGui::TextColored(kTextPrimary, "设置");
    ImGui::Dummy(ImVec2(0.0f, 6.0f));

    // 卡片 1：记录与隐私
    BeginArticleCard("##card_privacy");
    ImGui::TextColored(kTextPrimary, "记录与隐私");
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
    ImGui::TextUnformatted("排除应用（每行一个进程名，例如：PasswordManager.exe）");
    ImGui::InputTextMultiline(
        "##excluded_apps",
        excludedAppsBuffer_.data(),
        excludedAppsBuffer_.size(),
        ImVec2(-1.0f, 84.0f));

    ImGui::Spacing();
    if (DrawPrimaryButton("保存排除应用")) {
        const auto parsed = ParseExcludedAppsMultiline(excludedAppsBuffer_.data());
        if (actions_.onSetExcludedApps) {
            actions_.onSetExcludedApps(parsed);
        }
        feedbackMessage_ = "已保存排除应用列表（共 " + std::to_string(parsed.size()) + " 项）。";
    }

    ImGui::Spacing();
    ImGui::TextColored(kTextSub, "声明禁止历史的内容始终跳过。未标记的密码可能与普通文本无异，不按位数猜测密码。");
    EndArticleCard();

    // 卡片 2：界面壁纸（保留原型卡片结构，原生渲染与持久化按设计归属第六阶段）
    BeginArticleCard("##card_wallpaper");
    ImGui::TextColored(kTextPrimary, "界面壁纸");
    ImGui::Spacing();
    ImGui::TextColored(kTextSub, "两个窗口支持独立设置壁纸与裁剪预览；正式本地原生纹理渲染与持久化将在第六阶段启用。");
    EndArticleCard();

    // 卡片 3：唤出方式
    BeginArticleCard("##card_hotkey");
    ImGui::TextColored(kTextPrimary, "唤出方式");
    ImGui::Spacing();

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
        ImGui::TextColored(kTextSub, "%s", hotkeyNotice_.c_str());
    }
    ImGui::TextColored(kTextSub, "系统冲突时自动启用精准接管或备用组合，并始终保留系统托盘入口。");
    EndArticleCard();

    // 恢复默认设置按钮
    if (DrawOutlinedButton("恢复默认设置…")) {
        pendingModal_ = ConfirmModalKind::ResetDefaults;
        modalTitle_ = "恢复默认设置？";
        modalDetail_ = "保留历史，重置上限（500 条 / 256 MiB）、隐私配置和快捷键（Win+V）。";
    }
}

void SettingsWindow::RenderAboutTab() {
    ImGui::TextColored(kTextPrimary, "关于");
    ImGui::Dummy(ImVec2(0.0f, 6.0f));

    BeginArticleCard("##card_about");
    ImGui::TextColored(kTextPrimary, "QuickClip");
    ImGui::Spacing();
    ImGui::TextUnformatted("Windows 本地剪贴板历史管理器");
    ImGui::Text("软件版本 v%s · 数据结构 v%d（SQLite3）", QUICKCLIP_VERSION_STRING, storage::kSupportedSchemaVersion);
    ImGui::Spacing();
    ImGui::TextWrapped("受管数据目录：%s", dataDirDisplay_.c_str());
    ImGui::TextWrapped("当前唤出方式：%s", activeHotkey_.empty() ? "仅系统托盘" : activeHotkey_.c_str());
    if (!hotkeyNotice_.empty()) {
        ImGui::TextColored(kTextSub, "热键状态：%s", hotkeyNotice_.c_str());
    }
    ImGui::Spacing();
    ImGui::TextColored(kTextSub, "所有历史数据与缓存均保存在用户目录，与安装目录分离，不上传云端。");
    EndArticleCard();
}

void SettingsWindow::RenderConfirmModal() {
    if (pendingModal_ != ConfirmModalKind::None) {
        activeModal_ = pendingModal_;
        pendingModal_ = ConfirmModalKind::None;
        ImGui::OpenPopup("QuickClipConfirmDialog");
    }

    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.725f, 0.792f, 0.808f, 1.00f));  // #B9CACE
    if (ImGui::BeginPopupModal("QuickClipConfirmDialog", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(kTextPrimary, "%s", modalTitle_.c_str());
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::PushTextWrapPos(380.0f);
        ImGui::TextUnformatted(modalDetail_.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();

        if (DrawOutlinedButton("取消") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            activeModal_ = ConfirmModalKind::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (DrawPrimaryButton("确认")) {
            if (activeModal_ == ConfirmModalKind::ApplyLimits && actions_.onApplyLimits) {
                std::uint64_t evicted = 0;
                const std::uint64_t newBytes = static_cast<std::uint64_t>(draftQuotaMiB_) * kOneMiB;
                if (actions_.onApplyLimits(static_cast<std::uint32_t>(draftMaxCount_), newBytes, evicted)) {
                    appliedQuotaBytes_ = newBytes;
                    feedbackMessage_ = "上限已应用（淘汰 " + std::to_string(evicted) + " 条非置顶记录）。";
                    dirty_ = true;
                } else {
                    feedbackMessage_ = "应用失败：置顶记录已超过新上限。";
                }
            } else if (activeModal_ == ConfirmModalKind::ClearHistory && actions_.onClearHistory) {
                actions_.onClearHistory(clearIncludePinned_);
                feedbackMessage_ = clearIncludePinned_ ? "历史已清理（包含置顶）。" : "历史已清理（已保留置顶）。";
                dirty_ = true;
            } else if (activeModal_ == ConfirmModalKind::ResetDefaults && actions_.onResetDefaults) {
                actions_.onResetDefaults();
                feedbackMessage_ = "已恢复默认设置。";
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
