/**
 * @file test_clipboard_logic.cpp
 * @brief 隐私过滤、策略代次、自写抑制与后台异步捕获管线单元测试
 * @author MumeTrace
 * @date 2026-12-08
 */

#include <cstring>
#include <string>
#include <vector>

#include "clipboard/clipboard_pipeline.h"
#include "clipboard/privacy_policy.h"
#include "storage/sqlite_storage.h"
#include "test_framework.h"

namespace {

using namespace quickclip::clipboard;
using namespace quickclip::core;
using namespace quickclip::storage;

/**
 * @brief 将 ASCII 字符串封装为带 NUL 终止符的 UTF-16LE 原始字节向量
 */
std::vector<std::uint8_t> MakeUtf16Bytes(std::string_view ascii) {
    std::vector<char16_t> units;
    units.reserve(ascii.size() + 1U);
    for (char ch : ascii) {
        units.push_back(static_cast<char16_t>(static_cast<unsigned char>(ch)));
    }
    units.push_back(u'\0');

    std::vector<std::uint8_t> bytes(units.size() * sizeof(char16_t));
    std::memcpy(bytes.data(), units.data(), bytes.size());
    return bytes;
}

/**
 * @brief 验证系统隐私标记、损坏标记、云同步标记、排除应用与严格模式全部规则
 */
QC_TEST(PrivacyPolicyRulesStrictlyEnforced) {
    PrivacyPolicy policy;
    policy.SetExcludedApps({"KeePass.exe"});

    // 1. ExcludeClipboardContentFromMonitorProcessing 必跳过
    {
        CapturePolicyContext ctx;
        ctx.markers.hasExcludeMonitor = true;
        ctx.ownerProcessName = "notepad.exe";
        QC_ASSERT_EQ(SkipReason::SystemExcludeMonitor, policy.Evaluate(ctx));
    }

    // 2. CanIncludeInClipboardHistory == 0 必跳过
    {
        CapturePolicyContext ctx;
        ctx.markers.hasIncludeHistoryFlag = true;
        ctx.markers.includeHistoryValue = 0;
        QC_ASSERT_EQ(SkipReason::SystemExcludeHistory, policy.Evaluate(ctx));
    }

    // 3. 标记损坏保守跳过
    {
        CapturePolicyContext ctx;
        ctx.markers.hasIncludeHistoryFlag = true;
        ctx.markers.includeHistoryCorrupted = true;
        QC_ASSERT_EQ(SkipReason::CorruptedPrivacyMarker, policy.Evaluate(ctx));
    }

    // 4. 禁止云同步不等同于禁止本地历史（仍应允许捕获）
    {
        CapturePolicyContext ctx;
        ctx.markers.hasCloudUploadFlag = true;
        ctx.markers.cloudUploadValue = 0;
        ctx.ownerProcessName = "notepad.exe";
        QC_ASSERT_EQ(SkipReason::None, policy.Evaluate(ctx));
    }

    // 5. 排除应用大小写不敏感跳过
    {
        CapturePolicyContext ctx;
        ctx.ownerProcessName = "KEEPASS.EXE";
        QC_ASSERT_EQ(SkipReason::ExcludedApplication, policy.Evaluate(ctx));
    }

    // 6. 严格模式下来源不明跳过；普通模式下允许
    {
        CapturePolicyContext ctx;
        ctx.ownerProcessName.clear();
        QC_ASSERT_EQ(SkipReason::None, policy.Evaluate(ctx));

        policy.SetStrictMode(true);
        QC_ASSERT_EQ(SkipReason::StrictModeUnknownSource, policy.Evaluate(ctx));
    }

    // 7. 暂停开关递增策略代次并拦截后续捕获
    const std::uint64_t epochBefore = policy.CurrentEpoch();
    policy.SetPaused(true);
    QC_ASSERT_TRUE(policy.CurrentEpoch() > epochBefore);
    {
        CapturePolicyContext ctx;
        ctx.ownerProcessName = "notepad.exe";
        QC_ASSERT_EQ(SkipReason::Paused, policy.Evaluate(ctx));
    }
}

/**
 * @brief 验证进程内自写一次性抑制：自身回写被抑制一次，外部再复制相同内容不受影响
 */
QC_TEST(SelfWriteGuardOneShotSuppression) {
    SelfWriteGuard guard;
    const std::uint64_t token = guard.ProcessToken();
    QC_ASSERT_NE(static_cast<std::uint64_t>(0), token);

    // 尚未登记自写时，不应误抑制
    QC_ASSERT_FALSE(guard.TryConsumeSuppression(token, 42));

    // 登记序列号 42 后，首次匹配被抑制并消耗
    guard.ArmOneShot(42);
    QC_ASSERT_TRUE(guard.TryConsumeSuppression(token, 42));

    // 第二次（哪怕同 token/序列号）不得再次抑制
    QC_ASSERT_FALSE(guard.TryConsumeSuppression(token, 42));

    // 外部覆盖（无 token 且序列号前进）不应被抑制，且清除旧抑制态
    guard.ArmOneShot(50);
    QC_ASSERT_FALSE(guard.TryConsumeSuppression(std::nullopt, 51));
    QC_ASSERT_FALSE(guard.TryConsumeSuppression(token, 50));
}

/**
 * @brief 验证后台管线端到端入库、畸形后恢复、策略代次取消与队列字节限流
 */
QC_TEST(ClipboardPipelineEndToEndEpochAndQuota) {
    SqliteStorage storage;
    storage.EnableMemoryFallback();
    PrivacyPolicy policy;

    // 队列字节上限设为 64 字节以测试限流
    ClipboardPipeline pipeline(storage, policy, 64);
    pipeline.Start();

    // 1. 投递畸形无终止符任务，再投递正常任务，验证仅畸形项跳过、正常项成功入库
    TextCaptureTask badTask;
    badTask.rawBytes = {'A', 0x00, 'B', 0x00};  // 缺少 UTF-16 NUL 终止符
    badTask.encoding = RawTextEncoding::Utf16;
    badTask.sequenceNumber = 1;
    badTask.policyEpoch = policy.CurrentEpoch();
    badTask.capturedMs = 1000;
    QC_ASSERT_TRUE(pipeline.Enqueue(std::move(badTask)));

    TextCaptureTask goodTask;
    goodTask.rawBytes = MakeUtf16Bytes("hello");
    goodTask.encoding = RawTextEncoding::Utf16;
    goodTask.sequenceNumber = 2;
    goodTask.policyEpoch = policy.CurrentEpoch();
    goodTask.capturedMs = 2000;
    QC_ASSERT_TRUE(pipeline.Enqueue(std::move(goodTask)));

    pipeline.WaitUntilIdle();
    QC_ASSERT_EQ(static_cast<std::uint64_t>(1), storage.GetStats().totalCount);
    QC_ASSERT_EQ(static_cast<std::uint64_t>(1), policy.GetSkipCount(SkipReason::InvalidEncoding));

    // 2. 过期策略代次的任务应被后台安全取消，不落盘
    const std::uint64_t oldEpoch = policy.CurrentEpoch();
    policy.AdvanceEpoch();
    TextCaptureTask staleTask;
    staleTask.rawBytes = MakeUtf16Bytes("stale");
    staleTask.encoding = RawTextEncoding::Utf16;
    staleTask.sequenceNumber = 3;
    staleTask.policyEpoch = oldEpoch;
    staleTask.capturedMs = 3000;
    QC_ASSERT_TRUE(pipeline.Enqueue(std::move(staleTask)));

    pipeline.WaitUntilIdle();
    QC_ASSERT_EQ(static_cast<std::uint64_t>(1), storage.GetStats().totalCount);
    QC_ASSERT_EQ(static_cast<std::uint64_t>(1), pipeline.GetMetrics().epochCancelledCount);

    // 3. 单任务超出队列字节上限（64 字节）应被直接拒收并统计
    TextCaptureTask oversizedQueueTask;
    oversizedQueueTask.rawBytes.assign(100, 0);
    oversizedQueueTask.sequenceNumber = 4;
    oversizedQueueTask.policyEpoch = policy.CurrentEpoch();
    oversizedQueueTask.capturedMs = 4000;
    QC_ASSERT_FALSE(pipeline.Enqueue(std::move(oversizedQueueTask)));
    QC_ASSERT_EQ(static_cast<std::uint64_t>(1), pipeline.GetMetrics().queueDroppedCount);

    pipeline.Stop();
}

}  // namespace

int main() {
    return quickclip::test::RunAllTests();
}
