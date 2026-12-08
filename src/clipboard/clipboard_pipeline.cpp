/**
 * @file clipboard_pipeline.cpp
 * @brief 剪贴板异步解码、字节限流与自写抑制管线实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "clipboard/clipboard_pipeline.h"

#include <random>

#include "core/exceptions.h"
#include "core/logger.h"
#include "modules/text/text_codec.h"

namespace quickclip::clipboard {

SelfWriteGuard::SelfWriteGuard() {
    // 使用高熵随机数生成进程内非零自写标识，避免跨进程误撞
    std::random_device rd;
    std::mt19937_64 gen((static_cast<std::uint64_t>(rd()) << 32U) ^ static_cast<std::uint64_t>(rd()));
    processToken_ = gen();
    if (processToken_ == 0) {
        processToken_ = 0x51434C4950544F4BULL;
    }
}

std::uint64_t SelfWriteGuard::ProcessToken() const noexcept {
    return processToken_;
}

void SelfWriteGuard::ArmOneShot(std::uint32_t writeSequence) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    armed_ = true;
    expectedSequence_ = writeSequence;
}

bool SelfWriteGuard::TryConsumeSuppression(std::optional<std::uint64_t> markerToken,
                                           std::uint32_t currentSequence) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!armed_) {
        return false;
    }

    // 同时核对进程内随机标识与写回序列号，命中后立即消费一次性状态
    if (markerToken.has_value() && *markerToken == processToken_ && currentSequence == expectedSequence_) {
        armed_ = false;
        expectedSequence_ = 0;
        return true;
    }

    // 若外部已有更新写入导致序列号前进且无本进程标记，自动失效旧抑制状态
    if (!markerToken.has_value() || *markerToken != processToken_) {
        armed_ = false;
        expectedSequence_ = 0;
    }
    return false;
}

ClipboardPipeline::ClipboardPipeline(storage::SqliteStorage& storage,
                                     PrivacyPolicy& policy,
                                     std::uint64_t maxQueueBytes)
    : storage_(storage), policy_(policy), maxQueueBytes_(maxQueueBytes) {}

ClipboardPipeline::~ClipboardPipeline() {
    Stop();
}

void ClipboardPipeline::UpdateConfig(const core::AppConfig& config) {
    std::lock_guard<std::mutex> lock(configMutex_);
    maxHistoryCount_ = config.maxHistoryCount;
    maxCacheBytes_ = config.maxCacheBytes;
    maxTextBytes_ = config.maxTextBytes;
}

void ClipboardPipeline::SetHistoryChangedCallback(HistoryChangedCallback callback) {
    std::lock_guard<std::mutex> lock(configMutex_);
    onHistoryChanged_ = std::move(callback);
}

void ClipboardPipeline::SetLatestSequenceProvider(LatestSequenceProvider provider) {
    std::lock_guard<std::mutex> lock(configMutex_);
    latestSequenceProvider_ = std::move(provider);
}

void ClipboardPipeline::Start() {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (running_) {
        return;
    }
    stopping_ = false;
    running_ = true;
    workerThread_ = std::thread(&ClipboardPipeline::WorkerLoop, this);
}

void ClipboardPipeline::Stop() {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (!running_) {
            return;
        }
        stopping_ = true;
        queue_.clear();
        queuedBytes_ = 0;
    }
    queueCv_.notify_all();

    if (workerThread_.joinable()) {
        workerThread_.join();
    }

    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        running_ = false;
        processingTask_ = false;
    }
    idleCv_.notify_all();
}

bool ClipboardPipeline::Enqueue(TextCaptureTask task) {
    const std::uint64_t taskBytes = static_cast<std::uint64_t>(task.rawBytes.size());

    // 单任务字节本身超过队列上限时直接拒收并统计，防止无界内存膨胀
    if (taskBytes > maxQueueBytes_) {
        {
            std::lock_guard<std::mutex> mLock(metricsMutex_);
            ++metrics_.queueDroppedCount;
        }
        policy_.RecordSkip(core::SkipReason::QueueLimitExceeded);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (stopping_ || !running_) {
            return false;
        }

        // 若队列中有相同序列号的冗余任务，先合并淘汰旧项
        if (!queue_.empty() && queue_.back().sequenceNumber == task.sequenceNumber) {
            queuedBytes_ -= static_cast<std::uint64_t>(queue_.back().rawBytes.size());
            queue_.pop_back();
            std::lock_guard<std::mutex> mLock(metricsMutex_);
            ++metrics_.supersededCount;
        }

        // 队列剩余字节不足时，丢弃队首最旧待处理任务以保障最新复制优先，并记录丢弃统计
        while (!queue_.empty() && queuedBytes_ + taskBytes > maxQueueBytes_) {
            queuedBytes_ -= static_cast<std::uint64_t>(queue_.front().rawBytes.size());
            queue_.pop_front();
            {
                std::lock_guard<std::mutex> mLock(metricsMutex_);
                ++metrics_.queueDroppedCount;
            }
            policy_.RecordSkip(core::SkipReason::QueueLimitExceeded);
        }

        if (queuedBytes_ + taskBytes > maxQueueBytes_) {
            {
                std::lock_guard<std::mutex> mLock(metricsMutex_);
                ++metrics_.queueDroppedCount;
            }
            policy_.RecordSkip(core::SkipReason::QueueLimitExceeded);
            return false;
        }

        queuedBytes_ += taskBytes;
        queue_.push_back(std::move(task));
    }

    queueCv_.notify_one();
    return true;
}

void ClipboardPipeline::WaitUntilIdle() {
    std::unique_lock<std::mutex> lock(queueMutex_);
    idleCv_.wait(lock, [this]() { return (queue_.empty() && !processingTask_) || !running_; });
}

PipelineMetrics ClipboardPipeline::GetMetrics() const {
    std::lock_guard<std::mutex> lock(metricsMutex_);
    return metrics_;
}

void ClipboardPipeline::WorkerLoop() {
    while (true) {
        TextCaptureTask task;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
            if (stopping_) {
                break;
            }

            task = std::move(queue_.front());
            queue_.pop_front();
            queuedBytes_ -= static_cast<std::uint64_t>(task.rawBytes.size());
            processingTask_ = true;
        }

        try {
            ProcessTask(task);
        } catch (const core::QuickClipException& ex) {
            // 后台工作线程顶层兜底捕获，记录原因码并防止线程异常终止
            core::Logger::Instance().Log(
                core::LogLevel::Error,
                {"pipeline", core::ErrorCodeToString(ex.Code()), -1, 1});
        } catch (...) {
            core::Logger::Instance().Log(
                core::LogLevel::Error,
                {"pipeline", "UNEXPECTED_WORKER_EXCEPTION", -1, 1});
        }

        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            processingTask_ = false;
            if (queue_.empty()) {
                idleCv_.notify_all();
            }
        }
    }
}

void ClipboardPipeline::ProcessTask(const TextCaptureTask& task) {
    // 1. 出队后先核对策略代次：若期间发生暂停或清空，立即取消本次在途任务
    if (task.policyEpoch != policy_.CurrentEpoch() || policy_.IsPaused()) {
        {
            std::lock_guard<std::mutex> mLock(metricsMutex_);
            ++metrics_.epochCancelledCount;
        }
        policy_.RecordSkip(core::SkipReason::PolicyEpochChanged);
        return;
    }

    std::uint32_t maxHistoryCount = core::kDefaultMaxHistoryCount;
    std::uint64_t maxCacheBytes = core::kDefaultMaxCacheBytes;
    std::uint64_t maxTextBytes = core::kDefaultMaxTextBytes;
    HistoryChangedCallback callback;
    LatestSequenceProvider seqProvider;
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        maxHistoryCount = maxHistoryCount_;
        maxCacheBytes = maxCacheBytes_;
        maxTextBytes = maxTextBytes_;
        callback = onHistoryChanged_;
        seqProvider = latestSequenceProvider_;
    }

    // 2. 若系统剪贴板已有更新序号且队列中还有更新快照，检查并避免乱序覆盖
    if (seqProvider) {
        const std::uint32_t latestSeq = seqProvider();
        if (latestSeq != 0 && task.sequenceNumber != 0 && latestSeq != task.sequenceNumber) {
            // 若当前队列里已经存在更新的捕获任务，放弃过时的旧快照
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (!queue_.empty()) {
                std::lock_guard<std::mutex> mLock(metricsMutex_);
                ++metrics_.supersededCount;
                policy_.RecordSkip(core::SkipReason::SequenceSuperseded);
                return;
            }
        }
    }

    // 3. 在剪贴板锁外严格解码文本（不持有任何系统剪贴板句柄）
    modules::text::TextDecodeResult decoded;
    if (task.encoding == RawTextEncoding::Utf16) {
        decoded = modules::text::TextCodec::DecodeUtf16Buffer(task.rawBytes, maxTextBytes);
    } else {
        decoded = modules::text::TextCodec::DecodeAnsiBuffer(task.rawBytes, task.codePage, maxTextBytes);
    }

    if (!decoded.success) {
        policy_.RecordSkip(decoded.skipReason);
        return;
    }

    // 4. 提交入库前再次核对策略代次，确保暂停/清空瞬间不出现竞态残留
    if (task.policyEpoch != policy_.CurrentEpoch() || policy_.IsPaused()) {
        {
            std::lock_guard<std::mutex> mLock(metricsMutex_);
            ++metrics_.epochCancelledCount;
        }
        policy_.RecordSkip(core::SkipReason::PolicyEpochChanged);
        return;
    }

    // 5. 写入 SQLite 存储层（若遇极端磁盘/锁故障，交由上层或内存降级兜底）
    storage::UpsertResult upsertResult;
    try {
        upsertResult = storage_.UpsertText(
            decoded.utf8Text,
            task.capturedMs,
            maxHistoryCount,
            maxCacheBytes,
            maxTextBytes);
    } catch (const core::StorageException& ex) {
        core::Logger::Instance().Log(
            core::LogLevel::Error,
            {"storage", core::ErrorCodeToString(ex.Code()), -1, 1});
        // 极端存储失败时自动降级为纯内存暂存，保障后台进程不崩溃
        if (!storage_.IsMemoryFallbackMode()) {
            storage_.EnableMemoryFallback();
            upsertResult = storage_.UpsertText(
                decoded.utf8Text,
                task.capturedMs,
                maxHistoryCount,
                maxCacheBytes,
                maxTextBytes);
        } else {
            return;
        }
    }

    if (upsertResult.status == storage::UpsertStatus::RejectedPinnedFull) {
        policy_.RecordSkip(core::SkipReason::PinnedQuotaFull);
    } else if (upsertResult.status == storage::UpsertStatus::RejectedTooLarge) {
        policy_.RecordSkip(core::SkipReason::SizeLimitExceeded);
    } else {
        std::lock_guard<std::mutex> mLock(metricsMutex_);
        ++metrics_.committedCount;
    }

    if (callback) {
        callback(upsertResult);
    }
}

}  // namespace quickclip::clipboard
