/**
 * @file sqlite_storage.h
 * @brief QuickClip SQLite3 持久化存储与内存降级封装接口
 * @details 基于 clip/asset 表结构（user_version = 1）提供历史记录持久化能力：
 *          - 连接属性：PRAGMA foreign_keys=ON、有限 busy_timeout、WAL 模式；
 *          - 单写者短事务提交，摘要命中后核对实际正文再合并并保留置顶状态；
 *          - 按最旧非置顶项自动淘汰，置顶占满时拒绝新增且不静默删置顶；
 *          - 损坏库不覆盖，高于支持版本拒绝写入，存储异常时支持切换内存临时模式。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/models.h"
#include "modules/file/file_snapshot.h"

struct sqlite3;

namespace quickclip::storage {

/**
 * @brief 当前代码支持的数据库架构版本号（对应 PRAGMA user_version）
 */
inline constexpr int kSupportedSchemaVersion = 1;

/**
 * @brief 文本入库（插入或去重合并）结果状态
 */
enum class UpsertStatus {
    /** 作为新记录成功插入 */
    Inserted = 0,
    /** 命中去重规则并成功更新最近复制时间（保留原置顶状态） */
    UpdatedDuplicate = 1,
    /** 置顶条目已占满上限，拒绝在不删除置顶的前提下新增 */
    RejectedPinnedFull = 2,
    /** 文本超出单条字节上限被拒绝 */
    RejectedTooLarge = 3
};

/**
 * @brief 文本入库操作返回值
 */
struct UpsertResult {
    /** 入库状态 */
    UpsertStatus status = UpsertStatus::Inserted;
    /** 新增或命中的记录主键 ID */
    std::int64_t clipId = 0;
    /** 本次入库触发自动淘汰的非置顶记录数量 */
    std::uint64_t evictedCount = 0;
};

/**
 * @brief 调整上下限前的预估淘汰结果
 */
struct LimitEstimate {
    /** 新上限是否可应用（若置顶本身超过新上限则为 false） */
    bool applicable = true;
    /** 应用新上限后预计淘汰的非置顶条数 */
    std::uint64_t willEvictCount = 0;
};

/**
 * @brief SQLite3 历史记录存储管理器（线程安全，内部串行写队列）
 */
class SqliteStorage {
public:
    /**
     * @brief 构造未打开的存储管理器
     */
    SqliteStorage() = default;

    /**
     * @brief 析构并安全关闭数据库连接
     */
    ~SqliteStorage();

    SqliteStorage(const SqliteStorage&) = delete;
    SqliteStorage& operator=(const SqliteStorage&) = delete;

    /**
     * @brief 打开或初始化 SQLite 数据库文件并执行完整性与版本校验
     *
     * @param dbPath 数据库文件路径（位于 %AppData%\QuickClip\）
     * @throws core::StorageException 当数据库损坏、结构版本高于支持版本或无法打开时抛出
     */
    void Open(const std::filesystem::path& dbPath);

    /**
     * @brief 切换为纯内存临时模式（磁盘故障或数据库损坏时的降级模式）
     */
    void EnableMemoryFallback();

    /**
     * @brief 安全关闭当前数据库连接
     */
    void Close() noexcept;

    /**
     * @brief 查询是否处于内存降级模式
     *
     * @return true 正在使用内存临时历史
     */
    bool IsMemoryFallbackMode() const noexcept;

    /**
     * @brief 插入或去重合并一条 UTF-8 纯文本记录，并按配额自动淘汰最旧非置顶项
     *
     * @param utf8Text 解码后的 UTF-8 原文
     * @param timestampMs UTC 毫秒时间戳
     * @param maxHistoryCount 条数上限
     * @param maxCacheBytes 总字节上限
     * @param maxTextBytes 单条文本字节上限
     * @return UpsertResult 入库结果与淘汰计数
     */
    UpsertResult UpsertText(const std::string& utf8Text,
                            std::int64_t timestampMs,
                            std::uint32_t maxHistoryCount,
                            std::uint64_t maxCacheBytes,
                            std::uint64_t maxTextBytes = core::kDefaultMaxTextBytes);

    /**
     * @brief 插入或去重合并一条图片记录（原子落盘原图后再提交数据库，并联动回收淘汰缓存）
     *
     * @param rawBytes 原始图片编码或位图字节流（逐字节保存，不做压缩）
     * @param format 格式标识（"png" / "dibv5" / "dib"）
     * @param displayName 界面展示标题（如 "图片 · 1920×1080 PNG"）
     * @param timestampMs UTC 毫秒时间戳
     * @param maxHistoryCount 条数上限
     * @param maxCacheBytes 总字节上限
     * @param maxImageBytes 单张图片最大字节上限
     * @return UpsertResult 入库结果与淘汰计数
     */
    UpsertResult UpsertImage(std::span<const std::uint8_t> rawBytes,
                             std::string_view format,
                             std::string_view displayName,
                             std::int64_t timestampMs,
                             std::uint32_t maxHistoryCount,
                             std::uint64_t maxCacheBytes,
                             std::uint64_t maxImageBytes = core::kDefaultMaxImageBytes);

    /**
     * @brief 插入或去重合并一组已暂存到受管缓存的文件记录
     * @details 若命中同摘要且逐项核对成员顺序、原文件名与字节内容一致则合并更新时间并清理冗余暂存目录；
     *          若置顶配额已满或事务失败则回滚并清理本次暂存目录。
     *
     * @param staged 已由 FileSnapshot::StageGroup 完成原子暂存的文件组
     * @param timestampMs UTC 毫秒时间戳
     * @param maxHistoryCount 条数上限
     * @param maxCacheBytes 总字节上限
     * @return UpsertResult 入库结果与淘汰计数
     */
    UpsertResult UpsertFileGroup(const modules::file::StagedFileGroup& staged,
                                 std::int64_t timestampMs,
                                 std::uint32_t maxHistoryCount,
                                 std::uint64_t maxCacheBytes);

    /**
     * @brief 解析文件组全部成员的受管快照完整路径（用于构造 CF_HDROP 回填）
     * @details 只要组内任意一个成员缓存缺失，即抛出 CacheFileMissingException 禁用整组回填。
     *
     * @param clipId 文件组主记录 ID
     * @param outRelpaths 输出对应的受管相对路径列表（供登记延后回收保护）
     * @return std::vector<std::wstring> 按组内序号排列的受管快照完整宽字符路径
     * @throws core::CacheFileMissingException 任意成员缺失或处于无磁盘路径的内存模式时抛出
     */
    std::vector<std::wstring> ResolveFileGroupPaths(std::int64_t clipId,
                                                    std::vector<std::string>& outRelpaths) const;

    /**
     * @brief 登记当前系统剪贴板正在引用的受管资源路径集合，延后回收避免写回后立即淘汰导致粘贴失败
     *
     * @param relpaths 当前被系统剪贴板引用的受管相对路径列表
     */
    void SetActiveClipboardAssets(const std::vector<std::string>& relpaths) noexcept;

    /**
     * @brief 释放当前剪贴板引用保护并清理所有延后回收的待删受管缓存文件
     */
    void ReleaseActiveClipboardAssets() noexcept;

    /**
     * @brief 读取受管缓存中的资源原始字节
     *
     * @param relpath 数据库 asset.relpath 中记录的受管相对路径
     * @return std::vector<std::uint8_t> 原始字节内容
     * @throws core::CacheFileMissingException 路径非法或缓存文件已缺失时抛出
     */
    std::vector<std::uint8_t> ReadAssetBytes(std::string_view relpath) const;

    /**
     * @brief 检查受管缓存相对路径对应的文件当前是否存在
     *
     * @param relpath 数据库 asset.relpath
     * @return true 受管缓存文件存在且可读
     */
    bool AssetExists(std::string_view relpath) const noexcept;

    /**
     * @brief 扫描受管缓存目录并清理数据库中无引用的孤儿缓存文件与残留临时文件
     *
     * @return std::uint64_t 实际清理的孤儿文件数量
     */
    std::uint64_t ReconcileCache();

    /**
     * @brief 获取当前受管缓存根目录路径
     *
     * @return std::filesystem::path 受管缓存根路径
     */
    std::filesystem::path CacheRoot() const;

    /**
     * @brief 按置顶优先、最近时间降序、ID 降序分页查询列表摘要
     *
     * @param searchQuery 可选搜索关键字（为空时返回全部；子串匹配）
     * @param limit 本页最大条数
     * @param offset 分页偏移量
     * @param kindFilter 可选记录类型筛选（为空时返回全部类型）
     * @return std::vector<core::ClipSummary> 轻量摘要列表
     */
    std::vector<core::ClipSummary> ListSummaries(std::string_view searchQuery,
                                                 std::size_t limit,
                                                 std::size_t offset,
                                                 std::optional<core::ClipKind> kindFilter = std::nullopt);

    /**
     * @brief 按稳定记录 ID 读取完整剪贴板条目（用于回填写回与详情查看）
     *
     * @param clipId 记录主键 ID
     * @return std::optional<core::ClipItem> 找到时返回完整记录，否则返回空
     */
    std::optional<core::ClipItem> GetById(std::int64_t clipId);

    /**
     * @brief 设置指定记录的置顶状态
     *
     * @param clipId 记录主键 ID
     * @param pinned true 置顶；false 取消置顶
     * @return true 目标记录存在并更新成功；false 记录不存在
     */
    bool SetPinned(std::int64_t clipId, bool pinned);

    /**
     * @brief 删除单条历史记录
     *
     * @param clipId 记录主键 ID
     * @return true 删除成功；false 记录不存在
     */
    bool DeleteById(std::int64_t clipId);

    /**
     * @brief 清空历史记录（逻辑删除，不改动当前系统剪贴板）
     *
     * @param includePinned true 同时删除置顶记录；false 保留置顶记录
     * @return std::uint64_t 实际删除的记录条数
     */
    std::uint64_t ClearHistory(bool includePinned);

    /**
     * @brief 获取当前历史条数、置顶数及字节用量统计
     *
     * @return core::StorageStats 用量统计结构
     */
    core::StorageStats GetStats();

    /**
     * @brief 预估新双限额下的淘汰数量（只读预估，不修改数据库）
     *
     * @param newMaxCount 目标条数上限
     * @param newMaxBytes 目标字节上限
     * @return LimitEstimate 预估结果
     */
    LimitEstimate EstimateEvictionForLimits(std::uint32_t newMaxCount, std::uint64_t newMaxBytes);

    /**
     * @brief 原子应用新上限并淘汰超出范围的最旧非置顶记录
     *
     * @param newMaxCount 目标条数上限
     * @param newMaxBytes 目标字节上限
     * @param outEvictedCount 输出实际淘汰条数
     * @return true 应用成功；false 置顶项本身已超出新上限，拒绝应用
     */
    bool ApplyLimits(std::uint32_t newMaxCount, std::uint64_t newMaxBytes, std::uint64_t& outEvictedCount);

    /**
     * @brief 设置 SQLite 锁等待超时时间（毫秒，默认 3000ms）
     *
     * @param timeoutMs 超时毫秒数（>= 0）
     */
    void SetBusyTimeoutMs(int timeoutMs) noexcept;

    /**
     * @brief 获取当前数据库 user_version 版本号
     *
     * @return int 数据库架构版本号
     */
    int GetSchemaVersion();

private:
    /**
     * @brief 内部辅助：初始化数据库连接属性与建表 DDL
     *
     * @param dbHandle 已打开的 sqlite3 句柄
     * @param isMemoryDb 是否为内存降级库
     */
    void InitializeSchemaLocked(sqlite3* dbHandle, bool isMemoryDb);

    /**
     * @brief 内部辅助：执行无结果集 SQL 语句
     *
     * @param sql SQL 文本
     */
    void ExecSqlLocked(const char* sql);

    /**
     * @brief 内部辅助：在已开启事务内淘汰超出限额的最旧非置顶记录，并收集待回收的资源路径
     *
     * @param maxCount 条数上限
     * @param maxBytes 字节上限
     * @param outEvictedCount 输出淘汰条数
     * @param outRemovedRelpaths 输出被删记录关联的受管资源相对路径
     * @return true 淘汰后满足限额；false 置顶项本身超限导致无法满足
     */
    bool EvictWithinTransactionLocked(std::uint32_t maxCount,
                                      std::uint64_t maxBytes,
                                      std::uint64_t& outEvictedCount,
                                      std::vector<std::string>& outRemovedRelpaths);

    /**
     * @brief 内部辅助：将受管相对路径安全解析为缓存根目录内的完整路径
     *
     * @param relpath 数据库中的相对路径
     * @return std::optional<std::filesystem::path> 合法且位于缓存根内时返回完整路径，否则返回空
     */
    std::optional<std::filesystem::path> ResolveManagedPathLocked(std::string_view relpath) const noexcept;

    /**
     * @brief 内部辅助：删除受管缓存目录内的一批资源文件（或内存降级映射项）
     *
     * @param relpaths 待回收的相对路径列表
     */
    void DeleteManagedFilesLocked(const std::vector<std::string>& relpaths) noexcept;

    /**
     * @brief 内部辅助：生成唯一的图片缓存相对路径并将原图字节通过临时文件同卷改名落盘
     *
     * @param rawBytes 原始字节
     * @param format 格式后缀标识
     * @return std::string 生成的相对路径（如 images/xxxx.png）
     */
    std::string WriteImageAtomicallyLocked(std::span<const std::uint8_t> rawBytes, std::string_view format);

    /**
     * @brief 内部辅助：比对现有受管资源载荷是否与给定原始字节逐字节一致
     *
     * @param relpath 已有资源的相对路径
     * @param expectedBytes 待比对的原始字节
     * @return true 完全一致
     */
    bool CompareAssetBytesLocked(std::string_view relpath, std::span<const std::uint8_t> expectedBytes) const noexcept;

    /**
     * @brief 内部辅助：比较两个受管缓存文件的内容是否逐字节一致（支持 0 字节文件）
     */
    bool CompareTwoManagedAssetsLocked(std::string_view existingRelpath,
                                       std::string_view stagedRelpath,
                                       std::span<const std::uint8_t> stagedMemoryBytes) const noexcept;

    /**
     * @brief 内部辅助：检查单条文件记录的全部成员受管缓存是否完整存在
     */
    bool AreAllAssetsPresentLocked(std::int64_t clipId) const noexcept;

    /**
     * @brief 内部辅助：清理不再受保护的延后待删受管缓存文件
     */
    void FlushDeferredDeletesLocked() noexcept;

    /**
     * @brief 内部辅助：安全清理指定组相对目录（files/<groupId>）下已空的受管子目录
     */
    void CleanupEmptyFileGroupDirsLocked(const std::filesystem::path& deletedFilePath) noexcept;

    /**
     * @brief 内部辅助：查询指定记录关联的所有 asset 行
     *
     * @param clipId 记录主键 ID
     * @return std::vector<core::ClipAsset> 资源列表
     */
    std::vector<core::ClipAsset> LoadAssetsLocked(std::int64_t clipId);

    /**
     * @brief 内部辅助：统计当前总条数、置顶条数、总字节数与置顶字节数
     *
     * @param totalCount 总条数输出
     * @param pinnedCount 置顶条数输出
     * @param totalBytes 总字节数输出
     * @param pinnedBytes 置顶字节数输出
     */
    void QueryCountsLocked(std::uint64_t& totalCount,
                           std::uint64_t& pinnedCount,
                           std::uint64_t& totalBytes,
                           std::uint64_t& pinnedBytes);

    /** 串行化全部读写访问的互斥锁（落实单写者约束） */
    mutable std::mutex mutex_;
    /** SQLite3 原生连接句柄 */
    sqlite3* db_ = nullptr;
    /** SQLite 锁等待超时时间（毫秒） */
    int busyTimeoutMs_ = 3000;
    /** 是否处于极端异常后的内存临时降级模式 */
    bool memoryFallbackMode_ = false;
    /** 受管缓存根目录（%AppData%\QuickClip\cache） */
    std::filesystem::path cacheRoot_;
    /** 内存临时降级模式下的资源载荷表（key 为 relpath） */
    std::unordered_map<std::string, std::vector<std::uint8_t>> memoryAssetBlobs_;
    /** 当前系统剪贴板仍引用的受管相对路径集合（避免写回后立即淘汰导致粘贴失效） */
    std::unordered_set<std::string> activeClipboardRelpaths_;
    /** 已从数据库移除但因剪贴板仍在引用而延后回收的受管相对路径集合 */
    std::unordered_set<std::string> deferredDeleteRelpaths_;
};

}  // namespace quickclip::storage
