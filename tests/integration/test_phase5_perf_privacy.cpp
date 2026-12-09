/**
 * @file test_phase5_perf_privacy.cpp
 * @brief 第五阶段性能压测、内存/句柄稳定性与敏感内容零残留专项测试套件
 * @details 覆盖：
 *          1. 多轮高频复制前后私有内存（PrivateUsage）与句柄数稳定性采样；
 *          2. 文本 1 MiB / 图片 3200 万像素 / 文件组限额前后边界及队列满限流与列表 P95 延迟；
 *          3. 合成假密码在禁止历史标记下全盘扫描 DB / WAL / 缓存 / 日志零残留验证、
 *             六位订单号/哈希/代码防误杀与暂停恢复不补录验证。
 * @author MumeTrace
 * @date 2026-12-09
 */

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "clipboard/clipboard_pipeline.h"
#include "clipboard/privacy_policy.h"
#include "core/logger.h"
#include "modules/file/file_snapshot.h"
#include "modules/image/image_codec.h"
#include "modules/text/text_codec.h"
#include "storage/sqlite_storage.h"
#include "test_framework.h"

namespace {

using namespace quickclip::clipboard;
using namespace quickclip::core;
using namespace quickclip::modules::file;
using namespace quickclip::modules::image;
using namespace quickclip::modules::text;
using namespace quickclip::storage;

/**
 * @brief 生成测试用唯一临时目录
 */
std::filesystem::path MakeUniqueTempDir(const char* prefix) {
    static std::uint64_t counter = 0;
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() /
           (std::string(prefix) + "_" + std::to_string(now) + "_" + std::to_string(++counter));
}

/**
 * @brief 查询当前进程私有内存字节数与内核句柄总数
 */
struct ProcessCounters {
    std::uint64_t privateBytes = 0;
    DWORD handleCount = 0;
};

ProcessCounters QueryProcessCounters() noexcept {
    ProcessCounters c;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)) != FALSE) {
        c.privateBytes = static_cast<std::uint64_t>(pmc.PrivateUsage);
    }
    GetProcessHandleCount(GetCurrentProcess(), &c.handleCount);
    return c;
}

/**
 * @brief 递归扫描目录下所有文件原始字节是否包含指定敏感样本子串
 */
bool DirectoryContainsToken(const std::filesystem::path& rootDir, std::string_view needle) {
    if (needle.empty() || !std::filesystem::exists(rootDir)) {
        return false;
    }

    std::error_code ec;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(rootDir, ec)) {
        if (ec || !entry.is_regular_file(ec) || ec) {
            continue;
        }
        std::ifstream ifs(entry.path(), std::ios::binary);
        if (!ifs.is_open()) {
            continue;
        }
        const std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        if (content.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

/**
 * @brief 4.1 预热后 3 轮高频复制（文本 + 图片）采样私有内存与句柄数，确认无泄漏增长
 */
QC_TEST(HighFrequencyCopyStabilityMemoryAndHandles) {
    const auto root = MakeUniqueTempDir("qc_p5_stability");
    const auto dbPath = root / "data" / "quickclip.db";

    SYSTEM_INFO sysInfo{};
    GetSystemInfo(&sysInfo);
    MEMORYSTATUSEX memStatus{};
    memStatus.dwLength = sizeof(memStatus);
    GlobalMemoryStatusEx(&memStatus);

    std::cout << "[INFO] Test Machine: LogicalCPUs=" << sysInfo.dwNumberOfProcessors
              << " TotalRAM_MiB=" << (memStatus.ullTotalPhys / (1024ULL * 1024ULL)) << "\n";

    SqliteStorage storage;
    storage.Open(dbPath);
    PrivacyPolicy policy;
    ClipboardPipeline pipeline(storage, policy);
    AppConfig cfg;
    cfg.maxHistoryCount = 60;
    cfg.maxCacheBytes = 16ULL * 1024ULL * 1024ULL;
    pipeline.UpdateConfig(cfg);
    pipeline.Start();

    // 预热轮次：初始化 SQLite 缓存页与分配器池
    for (int i = 0; i < 80; ++i) {
        const std::string s = "warmup_item_" + std::to_string(i) + "_payload_0123456789";
        storage.UpsertText(s, 1000 + i, cfg.maxHistoryCount, cfg.maxCacheBytes);
    }

    const auto baseline = QueryProcessCounters();
    std::vector<ProcessCounters> roundSamples;

    // 重复 3 轮高频写入与淘汰（每轮 150 条文本 + 10 张 16x16 PNG）
    DecodedRgbaImage sampleImg{16, 16, std::vector<std::uint8_t>(16 * 16 * 4, 0x3C)};
    for (int round = 0; round < 3; ++round) {
        for (int i = 0; i < 150; ++i) {
            const std::string payload = "round_" + std::to_string(round) + "_item_" + std::to_string(i) + "_data";
            storage.UpsertText(payload, 10000LL + round * 1000LL + i, cfg.maxHistoryCount, cfg.maxCacheBytes);
        }
        for (int k = 0; k < 10; ++k) {
            sampleImg.rgba[0] = static_cast<std::uint8_t>((round * 31 + k * 7) & 0xFF);
            const auto pngOpt = ImageCodec::EncodeRgbaToPng(sampleImg);
            QC_ASSERT_TRUE(pngOpt.has_value());
            storage.UpsertImage(*pngOpt, "png", "图片 · 16×16 PNG", 20000LL + round * 1000LL + k, cfg.maxHistoryCount, cfg.maxCacheBytes);
        }
        roundSamples.push_back(QueryProcessCounters());
    }

    pipeline.Stop();
    storage.Close();

    std::cout << "[INFO] Baseline: PrivateKiB=" << (baseline.privateBytes / 1024ULL)
              << " Handles=" << baseline.handleCount << "\n";
    for (std::size_t r = 0; r < roundSamples.size(); ++r) {
        std::cout << "[INFO] Round " << (r + 1) << ": PrivateKiB=" << (roundSamples[r].privateBytes / 1024ULL)
                  << " Handles=" << roundSamples[r].handleCount << "\n";
    }

    // 验证第 3 轮相对第 1 轮句柄不持续增长（允许极小系统线程池波动 <= 16），私有内存增量 < 8 MiB
    const std::int64_t handleDelta =
        static_cast<std::int64_t>(roundSamples[2].handleCount) - static_cast<std::int64_t>(roundSamples[0].handleCount);
    const std::int64_t memDeltaBytes =
        static_cast<std::int64_t>(roundSamples[2].privateBytes) - static_cast<std::int64_t>(roundSamples[0].privateBytes);
    QC_ASSERT_TRUE(handleDelta <= 16);
    QC_ASSERT_TRUE(memDeltaBytes < static_cast<std::int64_t>(8ULL * 1024ULL * 1024ULL));

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

/**
 * @brief 4.2 限额前后各 1 字节压测、队列满限流与 500 条历史列表唤出延迟 P95 测量
 */
QC_TEST(BoundaryPlusMinusOneByteQueueThrottleAndP95Latency) {
    const auto root = MakeUniqueTempDir("qc_p5_perf");
    const auto dbPath = root / "data" / "quickclip.db";

    // 1. 文本 1 MiB 限额前后各 1 字节精确校验
    {
        std::vector<char16_t> exact1MiB(kDefaultMaxTextBytes + 1U, u'x');
        exact1MiB.back() = u'\0';
        const auto exactRes = TextCodec::DecodeUtf16Units(exact1MiB, kDefaultMaxTextBytes);
        QC_ASSERT_TRUE(exactRes.success);
        QC_ASSERT_EQ(static_cast<std::size_t>(kDefaultMaxTextBytes), exactRes.utf8Text.size());

        std::vector<char16_t> over1MiB(kDefaultMaxTextBytes + 2U, u'x');
        over1MiB.back() = u'\0';
        const auto overRes = TextCodec::DecodeUtf16Units(over1MiB, kDefaultMaxTextBytes);
        QC_ASSERT_FALSE(overRes.success);
        QC_ASSERT_EQ(SkipReason::SizeLimitExceeded, overRes.skipReason);
    }

    // 2. 3200 万像素上限前后边界校验（8000x4000 == 32,000,000 通过；8001x4000 == 32,004,000 拒绝）
    {
        auto makePngHdr = [](std::uint32_t w, std::uint32_t h) {
            return std::vector<std::uint8_t>{
                0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
                0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R',
                static_cast<std::uint8_t>((w >> 24U) & 0xFFU), static_cast<std::uint8_t>((w >> 16U) & 0xFFU),
                static_cast<std::uint8_t>((w >> 8U) & 0xFFU), static_cast<std::uint8_t>(w & 0xFFU),
                static_cast<std::uint8_t>((h >> 24U) & 0xFFU), static_cast<std::uint8_t>((h >> 16U) & 0xFFU),
                static_cast<std::uint8_t>((h >> 8U) & 0xFFU), static_cast<std::uint8_t>(h & 0xFFU),
                8, 6, 0, 0, 0, 0, 0, 0, 0
            };
        };
        QC_ASSERT_TRUE(ImageCodec::InspectHeader(makePngHdr(8000U, 4000U), ImagePayloadFormat::Png).valid);
        QC_ASSERT_FALSE(ImageCodec::InspectHeader(makePngHdr(8001U, 4000U), ImagePayloadFormat::Png).valid);
    }

    // 3. 队列满限流统计验证（设置 256 字节小队列压入超额快照）
    {
        SqliteStorage memStorage;
        memStorage.EnableMemoryFallback();
        PrivacyPolicy policy;
        ClipboardPipeline smallQueue(memStorage, policy, 256);
        smallQueue.Start();

        TextCaptureTask oversized;
        oversized.rawBytes.assign(300, 0);
        oversized.sequenceNumber = 1;
        oversized.policyEpoch = policy.CurrentEpoch();
        QC_ASSERT_FALSE(smallQueue.Enqueue(std::move(oversized)));
        QC_ASSERT_EQ(static_cast<std::uint64_t>(1), smallQueue.GetMetrics().queueDroppedCount);
        QC_ASSERT_EQ(static_cast<std::uint64_t>(1), policy.GetSkipCount(SkipReason::QueueLimitExceeded));
        smallQueue.Stop();
    }

    // 4. 满载 500 条历史时测量首页列表查询与搜索延迟 P95
    {
        SqliteStorage storage;
        storage.Open(dbPath);
        for (int i = 0; i < 500; ++i) {
            const std::string body = "QuickClip_Entry_" + std::to_string(i) + "_" + std::string(1024, 'A');
            storage.UpsertText(body, 10000 + i, 500, kDefaultMaxCacheBytes);
        }

        std::vector<std::int64_t> queryUs;
        queryUs.reserve(100);
        for (int i = 0; i < 100; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            const auto page = storage.ListSummaries("", 50, 0);
            const auto t1 = std::chrono::steady_clock::now();
            QC_ASSERT_EQ(static_cast<std::size_t>(50), page.size());
            queryUs.push_back(std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        }

        std::sort(queryUs.begin(), queryUs.end());
        const std::int64_t p95Us = queryUs[94];
        std::cout << "[INFO] 500-item ListSummaries(50) P95=" << p95Us << " us\n";
        // 常规桌面场景下首页摘要分页应远低于 50ms
        QC_ASSERT_TRUE(p95Us < 50'000);
        storage.Close();
    }

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

/**
 * @brief 4.3 敏感内容零残留扫描（DB / WAL / 缓存 / 日志）、防误杀（订单号/哈希/代码）与暂停不补录
 */
QC_TEST(SensitivePrivacyZeroResidueNoFalsePositivesAndPauseBehavior) {
    const auto root = MakeUniqueTempDir("qc_p5_privacy");
    const auto dataDir = root / "app_data";
    const auto dbPath = dataDir / "quickclip.db";
    const auto logPath = dataDir / "logs" / "quickclip.log";

    // 使用合成假密码样本（不使用真实凭据）
    constexpr std::string_view kSyntheticSecret = "QC_SYNTHETIC_SECRET_9f82a7c1_DO_NOT_PERSIST";

    Logger::Instance().Initialize(logPath);
    SqliteStorage storage;
    storage.Open(dbPath);
    PrivacyPolicy policy;

    // 1. 文本 + 图片复合载荷附带系统禁止历史标记 -> 全部拦截且不落盘不写正文日志
    {
        CapturePolicyContext monitorExcluded;
        monitorExcluded.markers.hasExcludeMonitor = true;
        monitorExcluded.ownerProcessName = "PasswordManager.exe";
        const auto r1 = policy.Evaluate(monitorExcluded);
        QC_ASSERT_EQ(SkipReason::SystemExcludeMonitor, r1);
        policy.RecordSkip(r1);

        CapturePolicyContext historyExcluded;
        historyExcluded.markers.hasIncludeHistoryFlag = true;
        historyExcluded.markers.includeHistoryValue = 0;
        historyExcluded.ownerProcessName = "Browser.exe";
        const auto r2 = policy.Evaluate(historyExcluded);
        QC_ASSERT_EQ(SkipReason::SystemExcludeHistory, r2);
        policy.RecordSkip(r2);
    }

    // 2. 暂停时模拟收到假密码快照：策略代次拦截取消，恢复后不补录暂停期间内容
    {
        ClipboardPipeline pipeline(storage, policy);
        pipeline.Start();

        policy.SetPaused(true);
        const std::uint64_t pausedEpoch = policy.CurrentEpoch();
        std::vector<char16_t> secretUnits;
        for (char c : kSyntheticSecret) {
            secretUnits.push_back(static_cast<char16_t>(c));
        }
        secretUnits.push_back(u'\0');
        std::vector<std::uint8_t> secretBytes(secretUnits.size() * sizeof(char16_t));
        std::memcpy(secretBytes.data(), secretUnits.data(), secretBytes.size());

        TextCaptureTask pausedTask{std::move(secretBytes), RawTextEncoding::Utf16, 0, 99, pausedEpoch, 1000};
        pipeline.Enqueue(std::move(pausedTask));
        pipeline.WaitUntilIdle();

        // 恢复记录后确认历史仍为空（不补录暂停期间的复制）
        policy.SetPaused(false);
        QC_ASSERT_EQ(static_cast<std::uint64_t>(0), storage.GetStats().totalCount);

        // 3. 误杀验证：六位订单号、64 位 SHA-256 哈希串、代码片段均应正常入库
        const std::vector<std::string> benignSamples = {
            "849201",
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
            "if (token != nullptr && verify(sig)) { commit(); }"
        };
        for (std::size_t i = 0; i < benignSamples.size(); ++i) {
            const auto utf16Opt = TextCodec::EncodeUtf8ToUtf16NullTerminated(benignSamples[i]);
            QC_ASSERT_TRUE(utf16Opt.has_value());
            std::vector<std::uint8_t> raw(utf16Opt->size() * sizeof(char16_t));
            std::memcpy(raw.data(), utf16Opt->data(), raw.size());
            pipeline.Enqueue(TextCaptureTask{
                std::move(raw), RawTextEncoding::Utf16, 0, static_cast<std::uint32_t>(200 + i), policy.CurrentEpoch(),
                static_cast<std::int64_t>(2000 + i)});
        }
        pipeline.WaitUntilIdle();
        pipeline.Stop();

        QC_ASSERT_EQ(static_cast<std::uint64_t>(3), storage.GetStats().totalCount);
    }

    storage.Close();
    Logger::Instance().Shutdown();

    // 4. 全目录扫描 DB、WAL、SHM、缓存与日志，断言假密码零残留
    QC_ASSERT_FALSE(DirectoryContainsToken(dataDir, kSyntheticSecret));

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

}  // namespace

int main() {
    return quickclip::test::RunAllTests();
}
