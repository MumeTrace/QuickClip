/**
 * @file clipboard_pipeline.cpp
 * @brief 剪贴板异步解码、字节限流与自写抑制管线实现（支持文本与无损图片）
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "clipboard/clipboard_pipeline.h"

#include <random>

#include "core/exceptions.h"
#include "core/logger.h"
#include "modules/text/text_codec.h"

namespace quickclip::clipboard {

SelfWriteGuard::SelfWriteGuard() {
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
    maxImageBytes_ = config.maxImageBytes;
    maxImagePixels_ = config.maxImagePixels;
    maxFileGroupBytes_ = config.maxFileGroupBytes;
    maxFileGroupCount_ = config.maxFileGroupCount;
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

std::uint64_t ClipboardPipeline::TaskByteSize(const QueuedTask& task) noexcept {
    if (std::holds_alternative<TextCaptureTask>(task)) {
        return static_cast<std::uint64_t>(std::get<TextCaptureTask>(task).rawBytes.size());
    }
    if (std::holds_alternative<ImageCaptureTask>(task)) {
        return static_cast<std::uint64_t>(std::get<ImageCaptureTask>(task).rawBytes.size());
    }
    const auto& fileTask = std::get<FileCaptureTask>(task);
    std::uint64_t pathBytes = 0;
    for (const auto& p : fileTask.sourcePaths) {
        pathBytes += static_cast<std::uint64_t>(p.size()) * sizeof(wchar_t);
    }
    return pathBytes;
}

std::uint32_t ClipboardPipeline::TaskSequence(const QueuedTask& task) noexcept {
    return std::visit([](const auto& t) -> std::uint32_t {
        return t.sequenceNumber;
    }, task);
}

bool ClipboardPipeline::Enqueue(TextCaptureTask task) {
    return EnqueueVariant(std::move(task));
}

bool ClipboardPipeline::EnqueueImage(ImageCaptureTask task) {
    return EnqueueVariant(std::move(task));
}

bool ClipboardPipeline::EnqueueFiles(FileCaptureTask task) {
    return EnqueueVariant(std::move(task));
}

bool ClipboardPipeline::EnqueueVariant(QueuedTask task) {
    const std::uint64_t taskBytes = TaskByteSize(task);
    const std::uint32_t taskSeq = TaskSequence(task);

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

        // 合并相同序列号的冗余任务
        if (!queue_.empty() && TaskSequence(queue_.back()) == taskSeq && taskSeq != 0) {
            queuedBytes_ -= TaskByteSize(queue_.back());
            queue_.pop_back();
            std::lock_guard<std::mutex> mLock(metricsMutex_);
            ++metrics_.supersededCount;
        }

        // 队列剩余字节不足时丢弃最旧待处理任务，保障最新复制优先
        while (!queue_.empty() && queuedBytes_ + taskBytes > maxQueueBytes_) {
            queuedBytes_ -= TaskByteSize(queue_.front());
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
        QueuedTask task;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
            if (stopping_) {
                break;
            }

            task = std::move(queue_.front());
            queue_.pop_front();
            queuedBytes_ -= TaskByteSize(task);
            processingTask_ = true;
        }

        try {
            if (std::holds_alternative<TextCaptureTask>(task)) {
                ProcessTextTask(std::get<TextCaptureTask>(task));
            } else if (std::holds_alternative<ImageCaptureTask>(task)) {
                ProcessImageTask(std::get<ImageCaptureTask>(task));
            } else {
                ProcessFileTask(std::get<FileCaptureTask>(task));
            }
        } catch (const core::QuickClipException& ex) {
            // 工作线程顶层异常捕获，记录原因码并避免线程异常终止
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

void ClipboardPipeline::ProcessTextTask(const TextCaptureTask& task) {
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

    if (seqProvider) {
        const std::uint32_t latestSeq = seqProvider();
        if (latestSeq != 0 && task.sequenceNumber != 0 && latestSeq != task.sequenceNumber) {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (!queue_.empty()) {
                std::lock_guard<std::mutex> mLock(metricsMutex_);
                ++metrics_.supersededCount;
                policy_.RecordSkip(core::SkipReason::SequenceSuperseded);
                return;
            }
        }
    }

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

    if (task.policyEpoch != policy_.CurrentEpoch() || policy_.IsPaused()) {
        {
            std::lock_guard<std::mutex> mLock(metricsMutex_);
            ++metrics_.epochCancelledCount;
        }
        policy_.RecordSkip(core::SkipReason::PolicyEpochChanged);
        return;
    }

    storage::UpsertResult upsertResult;
    try {
        upsertResult = storage_.UpsertText(
            decoded.utf8Text,
            task.capturedMs,
            maxHistoryCount,
            maxCacheBytes,
            maxTextBytes);
    } catch (const core::DiskSpaceException& ex) {
        core::Logger::Instance().Log(
            core::LogLevel::Error,
            {"storage", core::ErrorCodeToString(ex.Code()), -1, 1});
        // 磁盘满等严重持久化故障时切换内存临时降级，避免崩溃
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
    } catch (const core::StorageException& ex) {
        // 短暂写锁超时等可恢复异常不关闭磁盘数据库，记录原因码并保留后续持久化恢复能力
        core::Logger::Instance().Log(
            core::LogLevel::Error,
            {"storage", core::ErrorCodeToString(ex.Code()), -1, 1});
        return;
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

void ClipboardPipeline::ProcessImageTask(const ImageCaptureTask& task) {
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
    std::uint64_t maxImageBytes = core::kDefaultMaxImageBytes;
    std::uint64_t maxImagePixels = core::kDefaultMaxImagePixels;
    HistoryChangedCallback callback;
    LatestSequenceProvider seqProvider;
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        maxHistoryCount = maxHistoryCount_;
        maxCacheBytes = maxCacheBytes_;
        maxImageBytes = maxImageBytes_;
        maxImagePixels = maxImagePixels_;
        callback = onHistoryChanged_;
        seqProvider = latestSequenceProvider_;
    }

    if (seqProvider) {
        const std::uint32_t latestSeq = seqProvider();
        if (latestSeq != 0 && task.sequenceNumber != 0 && latestSeq != task.sequenceNumber) {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (!queue_.empty()) {
                std::lock_guard<std::mutex> mLock(metricsMutex_);
                ++metrics_.supersededCount;
                policy_.RecordSkip(core::SkipReason::SequenceSuperseded);
                return;
            }
        }
    }

    // 先校验头与像素上限，再完整解码验证数据无截断损坏；保存时仍逐字节写回原载荷
    const auto decoded = modules::image::ImageCodec::ValidateAndDecode(
        task.rawBytes, task.format, maxImageBytes, maxImagePixels);
    if (!decoded.success) {
        policy_.RecordSkip(decoded.skipReason);
        return;
    }

    if (task.policyEpoch != policy_.CurrentEpoch() || policy_.IsPaused()) {
        {
            std::lock_guard<std::mutex> mLock(metricsMutex_);
            ++metrics_.epochCancelledCount;
        }
        policy_.RecordSkip(core::SkipReason::PolicyEpochChanged);
        return;
    }

    const std::string displayName = modules::image::ImageCodec::BuildDisplayName(decoded.header, task.format);
    const char* formatStr = modules::image::ImageFormatToString(task.format);

    storage::UpsertResult upsertResult;
    try {
        upsertResult = storage_.UpsertImage(
            task.rawBytes,
            formatStr,
            displayName,
            task.capturedMs,
            maxHistoryCount,
            maxCacheBytes,
            maxImageBytes);
    } catch (const core::DiskSpaceException& ex) {
        core::Logger::Instance().Log(
            core::LogLevel::Error,
            {"storage", core::ErrorCodeToString(ex.Code()), -1, 1});
        if (!storage_.IsMemoryFallbackMode()) {
            storage_.EnableMemoryFallback();
            upsertResult = storage_.UpsertImage(
                task.rawBytes,
                formatStr,
                displayName,
                task.capturedMs,
                maxHistoryCount,
                maxCacheBytes,
                maxImageBytes);
        } else {
            return;
        }
    } catch (const core::StorageException& ex) {
        core::Logger::Instance().Log(
            core::LogLevel::Error,
            {"storage", core::ErrorCodeToString(ex.Code()), -1, 1});
        return;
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

void ClipboardPipeline::ProcessFileTask(const FileCaptureTask& task) {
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
    std::uint64_t maxFileGroupBytes = core::kDefaultMaxFileGroupBytes;
    std::uint32_t maxFileGroupCount = core::kDefaultMaxFileGroupCount;
    HistoryChangedCallback callback;
    LatestSequenceProvider seqProvider;
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        maxHistoryCount = maxHistoryCount_;
        maxCacheBytes = maxCacheBytes_;
        maxFileGroupBytes = maxFileGroupBytes_;
        maxFileGroupCount = maxFileGroupCount_;
        callback = onHistoryChanged_;
        seqProvider = latestSequenceProvider_;
    }

    if (seqProvider) {
        const std::uint32_t latestSeq = seqProvider();
        if (latestSeq != 0 && task.sequenceNumber != 0 && latestSeq != task.sequenceNumber) {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (!queue_.empty()) {
                std::lock_guard<std::mutex> mLock(metricsMutex_);
                ++metrics_.supersededCount;
                policy_.RecordSkip(core::SkipReason::SequenceSuperseded);
                return;
            }
        }
    }

    // 后台流式复制到受管缓存目录，并在复制前后核对文件身份、大小与修改时间
    const auto staged = modules::file::FileSnapshot::StageGroup(
        task.sourcePaths,
        storage_.CacheRoot(),
        storage_.IsMemoryFallbackMode(),
        maxFileGroupCount,
        maxFileGroupBytes);

    if (!staged.success) {
        if (staged.diskFull) {
            core::Logger::Instance().Log(
                core::LogLevel::Error,
                {"storage", core::ErrorCodeToString(core::ErrorCode::DiskSpaceInsufficient), -1, 1});
        }
        policy_.RecordSkip(staged.skipReason);
        return;
    }

    // 提交前二次核对策略代次，若期间暂停或清空则清理本次暂存文件并取消入库
    if (task.policyEpoch != policy_.CurrentEpoch() || policy_.IsPaused()) {
        if (!storage_.IsMemoryFallbackMode() && !storage_.CacheRoot().empty() && !staged.groupRelDir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(storage_.CacheRoot() / staged.groupRelDir, ec);
        }
        {
            std::lock_guard<std::mutex> mLock(metricsMutex_);
            ++metrics_.epochCancelledCount;
        }
        policy_.RecordSkip(core::SkipReason::PolicyEpochChanged);
        return;
    }

    storage::UpsertResult upsertResult;
    try {
        upsertResult = storage_.UpsertFileGroup(staged, task.capturedMs, maxHistoryCount, maxCacheBytes);
    } catch (const core::StorageException& ex) {
        core::Logger::Instance().Log(
            core::LogLevel::Error,
            {"storage", core::ErrorCodeToString(ex.Code()), -1, 1});
        return;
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
