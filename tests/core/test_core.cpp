/**
 * @file test_core.cpp
 * @brief 核心基础模块（SHA-256、配置管理、脱敏日志、异常体系、热键解析）单元测试
 * @author MumeTrace
 * @date 2026-12-08
 */

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/exceptions.h"
#include "core/logger.h"
#include "core/sha256.h"
#include "hotkey/hotkey_manager.h"
#include "ui/settings_window.h"
#include "test_framework.h"

namespace {

using namespace quickclip::core;
using namespace quickclip::hotkey;

/**
 * @brief 验证 SHA-256 与 RFC 6234 标准测试向量及分块流式计算完全一致
 */
QC_TEST(Sha256StandardVectorsAndStreaming) {
    // 1. 空消息向量
    const auto emptyDigest = Sha256::Compute(std::string_view(""));
    QC_ASSERT_EQ(
        std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
        Sha256::ToHex(emptyDigest));

    // 2. "abc" 向量
    const auto abcDigest = Sha256::Compute(std::string_view("abc"));
    QC_ASSERT_EQ(
        std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
        Sha256::ToHex(abcDigest));

    // 3. 跨 64 字节多块消息向量
    const std::string_view longMsg = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const auto longDigest = Sha256::Compute(longMsg);
    QC_ASSERT_EQ(
        std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"),
        Sha256::ToHex(longDigest));

    // 4. 分片流式计算应与一次性计算字节级等价
    Sha256 streamHasher;
    streamHasher.Update(longMsg.substr(0, 7));
    streamHasher.Update(longMsg.substr(7, 29));
    streamHasher.Update(longMsg.substr(36));
    QC_ASSERT_EQ(Sha256::ToHex(longDigest), Sha256::ToHex(streamHasher.Finalize()));
}

/**
 * @brief 验证配置原子保存与重新加载后所有字段准确还原
 */
QC_TEST(ConfigSaveAndLoadRoundTrip) {
    const auto uniqueTag = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path tempDir =
        std::filesystem::temp_directory_path() / ("quickclip_cfg_test_" + std::to_string(uniqueTag));
    const std::filesystem::path cfgFile = tempDir / "config.ini";

    AppConfig original;
    original.maxHistoryCount = 128;
    original.maxCacheBytes = 64ULL * 1024ULL * 1024ULL;
    original.maxTextBytes = 512ULL * 1024ULL;
    original.paused = true;
    original.strictMode = true;
    original.primaryHotkey = "Win+V";
    original.fallbackHotkey = "Ctrl+Alt+V";
    original.excludedApps = {"KeePass.exe", "  1Password.EXE  "};
    original.dataDir = tempDir;

    QC_ASSERT_TRUE(ConfigManager::Save(cfgFile, original));

    const AppConfig loaded = ConfigManager::Load(cfgFile, tempDir);
    QC_ASSERT_EQ(128U, loaded.maxHistoryCount);
    QC_ASSERT_EQ(original.maxCacheBytes, loaded.maxCacheBytes);
    QC_ASSERT_EQ(original.maxTextBytes, loaded.maxTextBytes);
    QC_ASSERT_TRUE(loaded.paused);
    QC_ASSERT_TRUE(loaded.strictMode);
    QC_ASSERT_EQ(std::string("Win+V"), loaded.primaryHotkey);
    QC_ASSERT_EQ(std::string("Ctrl+Alt+V"), loaded.fallbackHotkey);
    QC_ASSERT_EQ(static_cast<std::size_t>(2), loaded.excludedApps.size());
    QC_ASSERT_EQ(std::string("keepass.exe"), loaded.excludedApps[0]);
    QC_ASSERT_EQ(std::string("1password.exe"), loaded.excludedApps[1]);

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

/**
 * @brief 验证脱敏日志器仅输出模块、原因码、耗时和计数，且格式化稳定
 */
QC_TEST(LoggerEmitsStructuredMetricsOnly) {
    std::vector<std::string> lines;
    Logger::Instance().SetSink([&lines](const std::string& line) {
        lines.push_back(line);
    });

    Logger::Instance().Log(LogLevel::Warn, {"clipboard", "CLIPBOARD_BUSY", 1520, 5});
    Logger::Instance().SetSink(nullptr);

    QC_ASSERT_EQ(static_cast<std::size_t>(1), lines.size());
    QC_ASSERT_TRUE(lines[0].find("[WARN]") != std::string::npos);
    QC_ASSERT_TRUE(lines[0].find("module=clipboard") != std::string::npos);
    QC_ASSERT_TRUE(lines[0].find("reason=CLIPBOARD_BUSY") != std::string::npos);
    QC_ASSERT_TRUE(lines[0].find("duration_us=1520") != std::string::npos);
    QC_ASSERT_TRUE(lines[0].find("count=5") != std::string::npos);
}

/**
 * @brief 验证异常错误码映射准确
 */
QC_TEST(ExceptionCodesMatchSpecification) {
    const ClipboardBusyException busy("busy");
    QC_ASSERT_EQ(ErrorCode::ClipboardBusy, busy.Code());

    const InvalidClipboardDataException invalid("bad");
    QC_ASSERT_EQ(ErrorCode::InvalidClipboardData, invalid.Code());

    const HotkeyRegistrationException hotkey("conflict");
    QC_ASSERT_EQ(ErrorCode::HotkeyRegistrationFailed, hotkey.Code());

    const DiskSpaceException full("full");
    QC_ASSERT_EQ(ErrorCode::DiskSpaceInsufficient, full.Code());

    const AlreadyRunningException running("dup");
    QC_ASSERT_EQ(ErrorCode::AlreadyRunning, running.Code());
}

/**
 * @brief 验证热键解析器：接受合法组合并拒绝纯单键或仅 Win 键
 */
QC_TEST(HotkeyParserValidatesCombinations) {
    HotkeySpec spec;
    QC_ASSERT_TRUE(HotkeyManager::ParseHotkey("Win+V", spec));
    QC_ASSERT_EQ(static_cast<UINT>(MOD_WIN | MOD_NOREPEAT), spec.modifiers);
    QC_ASSERT_EQ(static_cast<UINT>('V'), spec.virtualKey);

    QC_ASSERT_TRUE(HotkeyManager::ParseHotkey("Ctrl+Alt+V", spec));
    QC_ASSERT_EQ(static_cast<UINT>(MOD_CONTROL | MOD_ALT | MOD_NOREPEAT), spec.modifiers);
    QC_ASSERT_EQ(static_cast<UINT>('V'), spec.virtualKey);

    // 禁止吞掉单键或单独 Win 键
    QC_ASSERT_FALSE(HotkeyManager::ParseHotkey("Win", spec));
    QC_ASSERT_FALSE(HotkeyManager::ParseHotkey("V", spec));
    QC_ASSERT_FALSE(HotkeyManager::ParseHotkey("", spec));
}

/**
 * @brief 验证 Win+V 低级钩子匹配逻辑：仅拦截纯 Win+V 按下，不影响其他 Win 组合键
 */
QC_TEST(WinVHookFilterPreciseMatching) {
    // 纯 Win+V 按下 -> 必须拦截
    QC_ASSERT_TRUE(HotkeyManager::ShouldInterceptWinVPress('V', true, true, false, false, false, false));

    // 其他 Win 组合键与单独按键 -> 全部放行
    QC_ASSERT_FALSE(HotkeyManager::ShouldInterceptWinVPress('E', true, true, false, false, false, false));
    QC_ASSERT_FALSE(HotkeyManager::ShouldInterceptWinVPress(VK_LWIN, true, true, false, false, false, false));
    QC_ASSERT_FALSE(HotkeyManager::ShouldInterceptWinVPress('V', true, true, false, false, true, false));
    QC_ASSERT_FALSE(HotkeyManager::ShouldInterceptWinVPress('V', true, true, true, false, false, false));
    QC_ASSERT_FALSE(HotkeyManager::ShouldInterceptWinVPress('V', true, true, false, true, false, false));
    QC_ASSERT_FALSE(HotkeyManager::ShouldInterceptWinVPress('V', true, false, false, false, false, false));
    QC_ASSERT_FALSE(HotkeyManager::ShouldInterceptWinVPress('V', false, true, false, false, false, false));
    QC_ASSERT_FALSE(HotkeyManager::ShouldInterceptWinVPress('V', true, true, false, false, false, true));

    // 快按连击容忍（GetAsyncKeyState 尚未刷新但在 80ms 窗口内仍视为按下）
    bool tracked = true;
    QC_ASSERT_TRUE(HotkeyManager::EvaluateModifierDown(tracked, 1000ULL, 1025ULL, false));
    QC_ASSERT_TRUE(tracked);

    // 超过快按窗口且异步状态已松开（如提权窗口丢失 KEYUP）-> 自动自愈清零，不误劫持普通按键
    QC_ASSERT_FALSE(HotkeyManager::EvaluateModifierDown(tracked, 1000ULL, 1200ULL, false));
    QC_ASSERT_FALSE(tracked);

    // 异步态本身为按下（例如长按 Win 或从提权窗口切回）-> 始终判定为按下
    bool trackedOff = false;
    QC_ASSERT_TRUE(HotkeyManager::EvaluateModifierDown(trackedOff, 0ULL, 2000ULL, true));
}

/**
 * @brief 验证设置中心排除应用多行解析：支持 CRLF/LF、去空行、大小写归一化与去重
 */
QC_TEST(SettingsExcludedAppsMultilineParser) {
    const auto parsed = quickclip::ui::SettingsWindow::ParseExcludedAppsMultiline(
        "  KeePass.exe \r\n\n1Password.EXE\r\nkeepass.exe\n  Bitwarden.exe  ");
    QC_ASSERT_EQ(static_cast<std::size_t>(3), parsed.size());
    QC_ASSERT_EQ(std::string("keepass.exe"), parsed[0]);
    QC_ASSERT_EQ(std::string("1password.exe"), parsed[1]);
    QC_ASSERT_EQ(std::string("bitwarden.exe"), parsed[2]);
}

}  // namespace

int main() {
    return quickclip::test::RunAllTests();
}
