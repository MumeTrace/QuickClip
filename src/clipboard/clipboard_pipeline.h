/**
 * @file clipboard_pipeline.h
 * @brief 剪贴板异步解码、字节限流与自写抑制管线接口
 * @details 后台文本解码与入库管线：
 *          - 与 Win32 句柄解耦，接收关闭剪贴板后的独立字节快照；
 *          - 队列按字节限流并统计合并与丢弃；
 *          - 解码和提交前核对策略代次与最新序列号，避免旧任务或暂停前任务写入历史；
 *          - 提供进程内随机自写标识与一次性序列号抑制逻辑。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <variant>
#include <vector>

#include "clipboard/privacy_policy.h"
#include "core/models.h"
#include "modules/file/file_snapshot.h"
#include "modules/image/image_codec.h"
#include "storage/sqlite_storage.h"

namespace quickclip::clipboard {

/**
 * @brief 独立快照中的原始文本编码格式类型
 */
enum class RawTextEncoding {
    /** CF_UNICODETEXT 原始 UTF-16LE 字节流 */
    Utf16 = 0,
    /** CF_TEXT 原始 ANSI 字节流（需配合 codePage 转换） */
    Ansi = 1
};

/**
 * @brief 关闭剪贴板锁后投递到后台工作线程的独立文本快照
 */
struct TextCaptureTask {
    /** 原始字节拷贝（不持有任何 Win32 HGLOBAL 句柄） */
    std::vector<std::uint8_t> rawBytes;
    /** 原始编码格式 */
    RawTextEncoding encoding = RawTextEncoding::Utf16;
    /** ANSI 格式使用的代码页（Utf16 时忽略） */
    std::uint32_t codePage = 0;
    /** 捕获该快照时的系统剪贴板序列号 */
    std::uint32_t sequenceNumber = 0;
    /** 捕获该快照时的隐私策略代次 */
    std::uint64_t policyEpoch = 0;
    /** 捕获时间（UTC 毫秒） */
    std::int64_t capturedMs = 0;
};

/**
 * @brief 关闭剪贴板锁后投递到后台工作线程的独立图片快照
 */
struct ImageCaptureTask {
    /** 原始 PNG 或 DIBV5 / DIB 字节拷贝（不持有任何 Win32 HGLOBAL 句柄） */
    std::vector<std::uint8_t> rawBytes;
    /** 原始图片载荷格式 */
    modules::image::ImagePayloadFormat format = modules::image::ImagePayloadFormat::Dib;
    /** 捕获该快照时的系统剪贴板序列号 */
    std::uint32_t sequenceNumber = 0;
    /** 捕获该快照时的隐私策略代次 */
    std::uint64_t policyEpoch = 0;
    /** 捕获时间（UTC 毫秒） */
    std::int64_t capturedMs = 0;
};

/**
 * @brief 关闭剪贴板锁后投递到后台工作线程的文件路径列表捕获任务
 */
struct FileCaptureTask {
    /** 从 CF_HDROP 提取的源文件路径列表（保留原顺序与完整 Unicode） */
    std::vector<std::wstring> sourcePaths;
    /** 捕获该快照时的系统剪贴板序列号 */
    std::uint32_t sequenceNumber = 0;
    /** 捕获该快照时的隐私策略代次 */
    std::uint64_t policyEpoch = 0;
    /** 捕获时间（UTC 毫秒） */
    std::int64_t capturedMs = 0;
};

/**
 * @brief 后台管线运行统计计数（用于脱敏诊断与单元测试校验）
 */
struct PipelineMetrics {
    /** 成功入库（新增或去重更新）次数 */
    std::uint64_t committedCount = 0;
    /** 因队列字节限流丢弃的旧/新任务次数 */
    std::uint64_t queueDroppedCount = 0;
    /** 因更新序列号到来而被合并淘汰的任务次数 */
    std::uint64_t supersededCount = 0;
    /** 因策略代次变更取消的任务次数 */
    std::uint64_t epochCancelledCount = 0;
};

/**
 * @brief 进程内一次性自写抑制追踪器
 * @details 回写剪贴板时附带进程内随机 64 位 token 并登记写回后的剪贴板序列号，
 *          仅抑制该次自身回写触发的 WM_CLIPBOARDUPDATE；外部再次复制相同内容不受影响。
 */
class SelfWriteGuard {
public:
    /**
     * @brief 构造并生成进程内随机 64 位非零标识
     */
    SelfWriteGuard();

    /**
     * @brief 获取当前进程唯一的 64 位自写随机标识
     *
     * @return std::uint64_t 进程内随机标识
     */
    std::uint64_t ProcessToken() const noexcept;

    /**
     * @brief 登记一次刚刚完成的自身剪贴板写回
     *
     * @param writeSequence 写回后立即读取到的系统剪贴板序列号
     */
    void ArmOneShot(std::uint32_t writeSequence) noexcept;

    /**
     * @brief 判断当前剪贴板更新是否应被一次性抑制，命中后立即消耗抑制状态
     *
     * @param markerToken 从剪贴板自定义格式读取到的 token（不存在时为空）
     * @param currentSequence 当前系统剪贴板序列号
     * @return true 确认为本次自身回写，应当抑制；false 属于外部复制，应当正常捕获
     */
    bool TryConsumeSuppression(std::optional<std::uint64_t> markerToken,
                               std::uint32_t currentSequence) noexcept;

private:
    /** 进程启动时生成的随机 64 位标识 */
    std::uint64_t processToken_ = 0;
    /** 保护一次性序列号状态的互斥锁 */
    std::mutex mutex_;
    /** 待消费的自写抑制开关 */
    bool armed_ = false;
    /** 预期抑制的自写序列号 */
    std::uint32_t expectedSequence_ = 0;
};

/**
 * @brief 剪贴板文本异步解码与入库管线（独立工作线程，支持无窗口单测）
 */
class ClipboardPipeline {
public:
    /** 历史变更回调（投递给 UI 刷新列表） */
    using HistoryChangedCallback = std::function<void(const storage::UpsertResult&)>;
    /** 获取最新系统序列号的探针（测试可注入假探针） */
    using LatestSequenceProvider = std::function<std::uint32_t()>;

    /**
     * @brief 构造后台捕获管线
     *
     * @param storage SQLite 存储管理器引用
     * @param policy 隐私策略管理器引用
     * @param maxQueueBytes 队列允许的最大在途字节上限
     */
    ClipboardPipeline(storage::SqliteStorage& storage,
                      PrivacyPolicy& policy,
                      std::uint64_t maxQueueBytes = core::kDefaultMaxQueueBytes);

    /**
     * @brief 析构并确保工作线程安全退出
     */
    ~ClipboardPipeline();

    ClipboardPipeline(const ClipboardPipeline&) = delete;
    ClipboardPipeline& operator=(const ClipboardPipeline&) = delete;

    /**
     * @brief 更新运行时配额配置（条数上限、缓存上限、单条文本上限）
     *
     * @param config 应用配置
     */
    void UpdateConfig(const core::AppConfig& config);

    /**
     * @brief 注册历史写入成功或置顶满状态通知回调
     *
     * @param callback 回调函数
     */
    void SetHistoryChangedCallback(HistoryChangedCallback callback);

    /**
     * @brief 注册最新序列号查询器（用于后台出队前二次核对是否已被新复制覆盖）
     *
     * @param provider 序列号查询回调
     */
    void SetLatestSequenceProvider(LatestSequenceProvider provider);

    /**
     * @brief 启动后台解码与入库工作线程
     */
    void Start();

    /**
     * @brief 停止后台工作线程并清空未处理队列（按退出顺序安全收敛）
     */
    void Stop();

    /**
     * @brief 投递一个关闭剪贴板后采集的独立文本快照
     *
     * @param task 独立文本快照任务
     * @return true 已接收进队列；false 因超队列限流被丢弃
     */
    bool Enqueue(TextCaptureTask task);

    /**
     * @brief 投递一个关闭剪贴板后采集的独立图片快照
     *
     * @param task 独立图片快照任务
     * @return true 已接收进队列；false 因超队列限流被丢弃
     */
    bool EnqueueImage(ImageCaptureTask task);

    /**
     * @brief 投递一个关闭剪贴板后采集的 CF_HDROP 文件路径组任务
     *
     * @param task 文件路径组捕获任务
     * @return true 已接收进队列；false 因超队列限流被丢弃
     */
    bool EnqueueFiles(FileCaptureTask task);

    /**
     * @brief 阻塞等待当前队列内已入队任务全部处理完毕（用于单元测试同步断言）
     */
    void WaitUntilIdle();

    /**
     * @brief 获取管线统计指标快照
     *
     * @return PipelineMetrics 指标结构
     */
    PipelineMetrics GetMetrics() const;

private:
    /** 队列统一任务类型（支持文本、图片与文件组快照） */
    using QueuedTask = std::variant<TextCaptureTask, ImageCaptureTask, FileCaptureTask>;

    /**
     * @brief 内部辅助：获取任务原始字节长度与序列号
     */
    static std::uint64_t TaskByteSize(const QueuedTask& task) noexcept;
    static std::uint32_t TaskSequence(const QueuedTask& task) noexcept;

    /**
     * @brief 内部辅助：按字节限流将任务压入队列
     */
    bool EnqueueVariant(QueuedTask task);

    /**
     * @brief 后台工作线程主循环
     */
    void WorkerLoop();

    /**
     * @brief 执行单个文本快照任务的代次校验、编码解码与存储提交
     *
     * @param task 独立文本快照任务
     */
    void ProcessTextTask(const TextCaptureTask& task);

    /**
     * @brief 执行单个图片快照任务的头校验、完整性验证与原图落盘提交
     *
     * @param task 独立图片快照任务
     */
    void ProcessImageTask(const ImageCaptureTask& task);

    /**
     * @brief 执行单个文件组任务的后台流式复制、身份校验与入库提交
     *
     * @param task 文件组捕获任务
     */
    void ProcessFileTask(const FileCaptureTask& task);

    /** 存储层引用 */
    storage::SqliteStorage& storage_;
    /** 隐私策略引用 */
    PrivacyPolicy& policy_;
    /** 队列最大在途字节上限 */
    const std::uint64_t maxQueueBytes_;

    /** 配置保护锁 */
    mutable std::mutex configMutex_;
    /** 运行时条数上限 */
    std::uint32_t maxHistoryCount_ = core::kDefaultMaxHistoryCount;
    /** 运行时总缓存上限 */
    std::uint64_t maxCacheBytes_ = core::kDefaultMaxCacheBytes;
    /** 运行时单条文本上限 */
    std::uint64_t maxTextBytes_ = core::kDefaultMaxTextBytes;
    /** 运行时单张图片字节上限 */
    std::uint64_t maxImageBytes_ = core::kDefaultMaxImageBytes;
    /** 运行时单张图片像素上限 */
    std::uint64_t maxImagePixels_ = core::kDefaultMaxImagePixels;
    /** 运行时文件组总字节上限 */
    std::uint64_t maxFileGroupBytes_ = core::kDefaultMaxFileGroupBytes;
    /** 运行时文件组最大数量上限 */
    std::uint32_t maxFileGroupCount_ = core::kDefaultMaxFileGroupCount;
    /** 历史变更回调 */
    HistoryChangedCallback onHistoryChanged_;
    /** 最新序列号提供器 */
    LatestSequenceProvider latestSequenceProvider_;

    /** 任务队列保护锁 */
    mutable std::mutex queueMutex_;
    /** 任务到达与空闲条件变量 */
    std::condition_variable queueCv_;
    /** 空闲等待条件变量 */
    std::condition_variable idleCv_;
    /** 待处理独立快照队列 */
    std::deque<QueuedTask> queue_;
    /** 队列中当前累计字节数 */
    std::uint64_t queuedBytes_ = 0;
    /** 工作线程是否正在执行单个任务 */
    bool processingTask_ = false;
    /** 停止标志 */
    bool stopping_ = false;
    /** 是否已启动 */
    bool running_ = false;
    /** 后台工作线程句柄 */
    std::thread workerThread_;

    /** 统计指标保护锁 */
    mutable std::mutex metricsMutex_;
    /** 管线统计数据 */
    PipelineMetrics metrics_;
};

}  // namespace quickclip::clipboard
