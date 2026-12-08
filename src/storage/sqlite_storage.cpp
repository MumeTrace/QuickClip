/**
 * @file sqlite_storage.cpp
 * @brief QuickClip SQLite3 持久化存储与内存降级实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "storage/sqlite_storage.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstring>

#include "core/exceptions.h"
#include "core/logger.h"
#include "core/sha256.h"
#include "modules/text/text_codec.h"

namespace quickclip::storage {

namespace {

/**
 * @brief 严格对应 docs/数据库表设计/数据库ddl.sql 的 v1 建表 DDL
 */
constexpr const char* kSchemaV1Ddl = R"SQL(
PRAGMA foreign_keys=ON;
BEGIN;
CREATE TABLE clip(
    id INTEGER PRIMARY KEY,
    kind TEXT NOT NULL CHECK(kind IN ('text','image','file')),
    digest BLOB NOT NULL CHECK(length(digest)=32),
    bytes INTEGER NOT NULL CHECK(bytes>=0),
    last_ms INTEGER NOT NULL,
    pinned INTEGER NOT NULL DEFAULT 0 CHECK(pinned IN(0,1)),
    body TEXT,
    CHECK((kind='text')=(body IS NOT NULL))
);
CREATE INDEX clip_recent ON clip(pinned DESC,last_ms DESC,id DESC);
CREATE INDEX clip_lookup ON clip(kind,digest);
CREATE TABLE asset(
    clip_id INTEGER NOT NULL REFERENCES clip(id) ON DELETE CASCADE,
    ordinal INTEGER NOT NULL CHECK(ordinal>=0),
    relpath TEXT NOT NULL UNIQUE,
    display_name TEXT NOT NULL,
    format TEXT NOT NULL,
    bytes INTEGER NOT NULL CHECK(bytes>=0),
    PRIMARY KEY(clip_id,ordinal)
);
PRAGMA user_version=1;
COMMIT;
)SQL";

/**
 * @brief sqlite3_stmt RAII 自动释放包装器，避免异常路径句柄泄漏
 */
class StatementGuard {
public:
    explicit StatementGuard(sqlite3_stmt* stmt = nullptr) noexcept : stmt_(stmt) {}
    ~StatementGuard() {
        if (stmt_ != nullptr) {
            sqlite3_finalize(stmt_);
        }
    }

    StatementGuard(const StatementGuard&) = delete;
    StatementGuard& operator=(const StatementGuard&) = delete;

    sqlite3_stmt* Get() const noexcept { return stmt_; }
    sqlite3_stmt** AddressOf() noexcept { return &stmt_; }

private:
    sqlite3_stmt* stmt_ = nullptr;
};

/**
 * @brief 检查 SQLite 错误码是否属于磁盘空间不足
 *
 * @param rc SQLite 返回码
 * @return true 磁盘满错误
 */
bool IsDiskFullError(int rc) noexcept {
    return rc == SQLITE_FULL || rc == SQLITE_IOERR_WRITE;
}

/**
 * @brief 根据 SQLite 错误码抛出对应领域异常
 *
 * @param rc SQLite 错误码
 * @param context 错误上下文说明（不含敏感数据）
 */
[[noreturn]] void ThrowSqliteError(int rc, const std::string& context) {
    if (IsDiskFullError(rc)) {
        throw core::DiskSpaceException(context + " (SQLITE_FULL)");
    }
    throw core::StorageException(context + " (rc=" + std::to_string(rc) + ")");
}

/**
 * @brief 对 SQLite LIKE 模式串中的通配符进行转义（使用 '\' 作为转义符）
 *
 * @param query 用户搜索词
 * @return 转义后可安全用于 LIKE ... ESCAPE '\' 的模式串
 */
std::string EscapeLikePattern(std::string_view query) {
    std::string escaped;
    escaped.reserve(query.size() + 4U);
    escaped.push_back('%');
    for (char ch : query) {
        if (ch == '%' || ch == '_' || ch == '\\') {
            escaped.push_back('\\');
        }
        escaped.push_back(ch);
    }
    escaped.push_back('%');
    return escaped;
}

}  // namespace

SqliteStorage::~SqliteStorage() {
    Close();
}

void SqliteStorage::Open(const std::filesystem::path& dbPath) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ != nullptr) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }
    memoryFallbackMode_ = false;

    std::error_code ec;
    if (dbPath.has_parent_path()) {
        std::filesystem::create_directories(dbPath.parent_path(), ec);
        if (ec) {
            throw core::StorageException("Failed to create database directory");
        }
    }

    // 使用 UTF-8 路径打开数据库连接，开启读写与按需创建标志
    const std::u8string u8Path = dbPath.u8string();
    const std::string pathStr(reinterpret_cast<const char*>(u8Path.data()), u8Path.size());

    sqlite3* handle = nullptr;
    const int rc = sqlite3_open_v2(
        pathStr.c_str(),
        &handle,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);

    if (rc != SQLITE_OK || handle == nullptr) {
        if (handle != nullptr) {
            sqlite3_close_v2(handle);
        }
        ThrowSqliteError(rc, "Failed to open SQLite database");
    }

    try {
        InitializeSchemaLocked(handle, false);
        db_ = handle;
    } catch (...) {
        // 打开或校验失败时关闭句柄，绝不覆盖原损坏数据库文件
        sqlite3_close_v2(handle);
        throw;
    }
}

void SqliteStorage::EnableMemoryFallback() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ != nullptr) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }

    sqlite3* handle = nullptr;
    const int rc = sqlite3_open_v2(
        ":memory:",
        &handle,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);

    if (rc != SQLITE_OK || handle == nullptr) {
        if (handle != nullptr) {
            sqlite3_close_v2(handle);
        }
        ThrowSqliteError(rc, "Failed to open in-memory fallback SQLite database");
    }

    try {
        InitializeSchemaLocked(handle, true);
        db_ = handle;
        memoryFallbackMode_ = true;
        core::Logger::Instance().Log(
            core::LogLevel::Warn,
            {"storage", "MEMORY_FALLBACK_ENABLED", -1, 1});
    } catch (...) {
        sqlite3_close_v2(handle);
        throw;
    }
}

void SqliteStorage::Close() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ != nullptr) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }
    memoryFallbackMode_ = false;
}

bool SqliteStorage::IsMemoryFallbackMode() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return memoryFallbackMode_;
}

void SqliteStorage::InitializeSchemaLocked(sqlite3* dbHandle, bool isMemoryDb) {
    // 1. 每个连接必须开启外键约束并设置有限 busy_timeout（3 秒）
    sqlite3_busy_timeout(dbHandle, 3000);

    char* errMsg = nullptr;
    int rc = sqlite3_exec(dbHandle, "PRAGMA foreign_keys=ON;", nullptr, nullptr, &errMsg);
    if (errMsg != nullptr) {
        sqlite3_free(errMsg);
        errMsg = nullptr;
    }
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to enable SQLite foreign_keys");
    }

    if (!isMemoryDb) {
        // 2. 非内存库先执行轻量完整性校验，损坏数据库绝不覆盖
        StatementGuard checkStmt;
        rc = sqlite3_prepare_v2(dbHandle, "PRAGMA quick_check(1);", -1, checkStmt.AddressOf(), nullptr);
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "SQLite database integrity check prepare failed");
        }
        rc = sqlite3_step(checkStmt.Get());
        if (rc != SQLITE_ROW) {
            ThrowSqliteError(rc, "SQLite database integrity check step failed");
        }
        const unsigned char* checkText = sqlite3_column_text(checkStmt.Get(), 0);
        if (checkText == nullptr || std::strcmp(reinterpret_cast<const char*>(checkText), "ok") != 0) {
            throw core::StorageException("SQLite database corrupted; refusing to overwrite");
        }
    }

    // 3. 检查架构版本 user_version：高于支持版本拒绝写入
    int userVersion = 0;
    {
        StatementGuard verStmt;
        rc = sqlite3_prepare_v2(dbHandle, "PRAGMA user_version;", -1, verStmt.AddressOf(), nullptr);
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "Failed to query PRAGMA user_version");
        }
        if (sqlite3_step(verStmt.Get()) == SQLITE_ROW) {
            userVersion = sqlite3_column_int(verStmt.Get(), 0);
        }
    }

    if (userVersion > kSupportedSchemaVersion) {
        throw core::StorageException("Database schema version is newer than supported version");
    }

    // 4. 若为全新空库（user_version == 0），按标准 DDL 初始化表和索引
    if (userVersion == 0) {
        // 核对是否已有非空表避免覆盖未知结构库
        int tableCount = 0;
        {
            StatementGuard tblStmt;
            rc = sqlite3_prepare_v2(
                dbHandle,
                "SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name NOT LIKE 'sqlite_%';",
                -1,
                tblStmt.AddressOf(),
                nullptr);
            if (rc != SQLITE_OK) {
                ThrowSqliteError(rc, "Failed to inspect existing tables");
            }
            if (sqlite3_step(tblStmt.Get()) == SQLITE_ROW) {
                tableCount = sqlite3_column_int(tblStmt.Get(), 0);
            }
        }
        if (tableCount > 0) {
            throw core::StorageException("Unversioned non-empty database detected; refusing to overwrite");
        }

        rc = sqlite3_exec(dbHandle, kSchemaV1Ddl, nullptr, nullptr, &errMsg);
        if (errMsg != nullptr) {
            sqlite3_free(errMsg);
            errMsg = nullptr;
        }
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "Failed to initialize QuickClip schema v1");
        }
    }

    // 5. 文件库启用 WAL 模式提升并发读与写入稳定性
    if (!isMemoryDb) {
        rc = sqlite3_exec(dbHandle, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;", nullptr, nullptr, &errMsg);
        if (errMsg != nullptr) {
            sqlite3_free(errMsg);
            errMsg = nullptr;
        }
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "Failed to configure WAL mode");
        }
    }
}

void SqliteStorage::ExecSqlLocked(const char* sql) {
    char* errMsg = nullptr;
    const int rc = sqlite3_exec(db_, sql, nullptr, nullptr, &errMsg);
    if (errMsg != nullptr) {
        sqlite3_free(errMsg);
    }
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "SQLite execution failed");
    }
}

void SqliteStorage::QueryCountsLocked(std::uint64_t& totalCount,
                                      std::uint64_t& pinnedCount,
                                      std::uint64_t& totalBytes,
                                      std::uint64_t& pinnedBytes) {
    StatementGuard stmt;
    const char* sql =
        "SELECT COUNT(*), "
        "COALESCE(SUM(CASE WHEN pinned=1 THEN 1 ELSE 0 END), 0), "
        "COALESCE(SUM(bytes), 0), "
        "COALESCE(SUM(CASE WHEN pinned=1 THEN bytes ELSE 0 END), 0) "
        "FROM clip;";

    const int rc = sqlite3_prepare_v2(db_, sql, -1, stmt.AddressOf(), nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to prepare stats query");
    }
    if (sqlite3_step(stmt.Get()) == SQLITE_ROW) {
        totalCount = static_cast<std::uint64_t>(sqlite3_column_int64(stmt.Get(), 0));
        pinnedCount = static_cast<std::uint64_t>(sqlite3_column_int64(stmt.Get(), 1));
        totalBytes = static_cast<std::uint64_t>(sqlite3_column_int64(stmt.Get(), 2));
        pinnedBytes = static_cast<std::uint64_t>(sqlite3_column_int64(stmt.Get(), 3));
    }
}

bool SqliteStorage::EvictWithinTransactionLocked(std::uint32_t maxCount,
                                                 std::uint64_t maxBytes,
                                                 std::uint64_t& outEvictedCount) {
    outEvictedCount = 0;

    std::uint64_t totalCount = 0;
    std::uint64_t pinnedCount = 0;
    std::uint64_t totalBytes = 0;
    std::uint64_t pinnedBytes = 0;
    QueryCountsLocked(totalCount, pinnedCount, totalBytes, pinnedBytes);

    // 置顶项自身超出限额时，按规则禁止静默删除置顶项
    if (pinnedCount > maxCount || pinnedBytes > maxBytes) {
        return false;
    }

    if (totalCount <= maxCount && totalBytes <= maxBytes) {
        return true;
    }

    // 逐条按最旧非置顶（last_ms ASC, id ASC）淘汰，直到同时满足条数和字节双配额
    StatementGuard selectStmt;
    int rc = sqlite3_prepare_v2(
        db_,
        "SELECT id, bytes FROM clip WHERE pinned=0 ORDER BY last_ms ASC, id ASC;",
        -1,
        selectStmt.AddressOf(),
        nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to prepare eviction scan");
    }

    std::vector<std::int64_t> idsToDelete;
    while ((totalCount > maxCount || totalBytes > maxBytes) && sqlite3_step(selectStmt.Get()) == SQLITE_ROW) {
        const std::int64_t id = sqlite3_column_int64(selectStmt.Get(), 0);
        const std::uint64_t bytes = static_cast<std::uint64_t>(sqlite3_column_int64(selectStmt.Get(), 1));
        idsToDelete.push_back(id);
        --totalCount;
        totalBytes = (totalBytes >= bytes) ? (totalBytes - bytes) : 0;
    }

    if (totalCount > maxCount || totalBytes > maxBytes) {
        return false;
    }

    StatementGuard deleteStmt;
    rc = sqlite3_prepare_v2(db_, "DELETE FROM clip WHERE id=?;", -1, deleteStmt.AddressOf(), nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to prepare eviction delete");
    }

    for (std::int64_t id : idsToDelete) {
        sqlite3_reset(deleteStmt.Get());
        sqlite3_bind_int64(deleteStmt.Get(), 1, id);
        rc = sqlite3_step(deleteStmt.Get());
        if (rc != SQLITE_DONE) {
            ThrowSqliteError(rc, "Failed to delete evicted record");
        }
        ++outEvictedCount;
    }

    return true;
}

UpsertResult SqliteStorage::UpsertText(const std::string& utf8Text,
                                       std::int64_t timestampMs,
                                       std::uint32_t maxHistoryCount,
                                       std::uint64_t maxCacheBytes,
                                       std::uint64_t maxTextBytes) {
    const auto startTime = std::chrono::steady_clock::now();
    UpsertResult result;

    // 再次按 UTF-8 实际字节数检查单条文本上限与总配额
    const std::uint64_t textBytes = static_cast<std::uint64_t>(utf8Text.size());
    if (textBytes == 0 || textBytes > maxTextBytes || textBytes > maxCacheBytes) {
        result.status = UpsertStatus::RejectedTooLarge;
        return result;
    }

    const core::Digest256 digest = core::Sha256::Compute(utf8Text);

    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) {
        throw core::StorageException("Database is not open");
    }

    ExecSqlLocked("BEGIN IMMEDIATE;");
    bool transactionOpen = true;
    auto rollbackGuard = [&]() {
        if (transactionOpen) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            transactionOpen = false;
        }
    };

    try {
        // 1. 通过 clip_lookup 摘要索引定位候选记录，并核对实际正文完全一致后才合并
        std::optional<std::int64_t> matchedId;
        {
            StatementGuard lookupStmt;
            const int rc = sqlite3_prepare_v2(
                db_,
                "SELECT id, body FROM clip WHERE kind='text' AND digest=?;",
                -1,
                lookupStmt.AddressOf(),
                nullptr);
            if (rc != SQLITE_OK) {
                ThrowSqliteError(rc, "Failed to prepare duplicate lookup");
            }
            sqlite3_bind_blob(lookupStmt.Get(), 1, digest.data(), static_cast<int>(digest.size()), SQLITE_STATIC);

            while (sqlite3_step(lookupStmt.Get()) == SQLITE_ROW) {
                const char* existingPtr = reinterpret_cast<const char*>(sqlite3_column_text(lookupStmt.Get(), 1));
                const int existingLen = sqlite3_column_bytes(lookupStmt.Get(), 1);
                if (existingPtr != nullptr &&
                    static_cast<std::size_t>(existingLen) == utf8Text.size() &&
                    std::memcmp(existingPtr, utf8Text.data(), utf8Text.size()) == 0) {
                    matchedId = sqlite3_column_int64(lookupStmt.Get(), 0);
                    break;
                }
            }
        }

        if (matchedId.has_value()) {
            // 命中去重：仅更新最近复制时间戳，严格保留原置顶状态
            StatementGuard updateStmt;
            int rc = sqlite3_prepare_v2(db_, "UPDATE clip SET last_ms=? WHERE id=?;", -1, updateStmt.AddressOf(), nullptr);
            if (rc != SQLITE_OK) {
                ThrowSqliteError(rc, "Failed to prepare duplicate timestamp update");
            }
            sqlite3_bind_int64(updateStmt.Get(), 1, timestampMs);
            sqlite3_bind_int64(updateStmt.Get(), 2, *matchedId);
            rc = sqlite3_step(updateStmt.Get());
            if (rc != SQLITE_DONE) {
                ThrowSqliteError(rc, "Failed to update duplicate clip timestamp");
            }

            ExecSqlLocked("COMMIT;");
            transactionOpen = false;

            result.status = UpsertStatus::UpdatedDuplicate;
            result.clipId = *matchedId;
        } else {
            // 2. 新记录插入前校验置顶配额是否已满，绝不静默删置顶
            std::uint64_t totalCount = 0;
            std::uint64_t pinnedCount = 0;
            std::uint64_t totalBytes = 0;
            std::uint64_t pinnedBytes = 0;
            QueryCountsLocked(totalCount, pinnedCount, totalBytes, pinnedBytes);

            if (pinnedCount >= maxHistoryCount || pinnedBytes + textBytes > maxCacheBytes) {
                rollbackGuard();
                result.status = UpsertStatus::RejectedPinnedFull;
                core::Logger::Instance().Log(
                    core::LogLevel::Warn,
                    {"storage", "PINNED_QUOTA_FULL", -1, static_cast<std::int64_t>(pinnedCount)});
                return result;
            }

            // 3. 插入新文本记录
            StatementGuard insertStmt;
            int rc = sqlite3_prepare_v2(
                db_,
                "INSERT INTO clip(kind, digest, bytes, last_ms, pinned, body) VALUES('text', ?, ?, ?, 0, ?);",
                -1,
                insertStmt.AddressOf(),
                nullptr);
            if (rc != SQLITE_OK) {
                ThrowSqliteError(rc, "Failed to prepare clip insert");
            }
            sqlite3_bind_blob(insertStmt.Get(), 1, digest.data(), static_cast<int>(digest.size()), SQLITE_STATIC);
            sqlite3_bind_int64(insertStmt.Get(), 2, static_cast<sqlite3_int64>(textBytes));
            sqlite3_bind_int64(insertStmt.Get(), 3, timestampMs);
            sqlite3_bind_text(insertStmt.Get(), 4, utf8Text.data(), static_cast<int>(utf8Text.size()), SQLITE_STATIC);

            rc = sqlite3_step(insertStmt.Get());
            if (rc != SQLITE_DONE) {
                ThrowSqliteError(rc, "Failed to insert clip record");
            }
            const std::int64_t insertedId = sqlite3_last_insert_rowid(db_);

            // 4. 在同一短事务内按最旧非置顶策略完成淘汰
            std::uint64_t evictedCount = 0;
            if (!EvictWithinTransactionLocked(maxHistoryCount, maxCacheBytes, evictedCount)) {
                rollbackGuard();
                result.status = UpsertStatus::RejectedPinnedFull;
                return result;
            }

            ExecSqlLocked("COMMIT;");
            transactionOpen = false;

            result.status = UpsertStatus::Inserted;
            result.clipId = insertedId;
            result.evictedCount = evictedCount;
        }
    } catch (...) {
        rollbackGuard();
        throw;
    }

    const auto elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                               std::chrono::steady_clock::now() - startTime)
                               .count();
    core::Logger::Instance().Log(
        core::LogLevel::Debug,
        {"storage",
         result.status == UpsertStatus::Inserted ? "TEXT_INSERTED" : "TEXT_DEDUP_UPDATED",
         elapsedUs,
         static_cast<std::int64_t>(textBytes)});
    return result;
}

std::vector<core::ClipSummary> SqliteStorage::ListSummaries(std::string_view searchQuery,
                                                            std::size_t limit,
                                                            std::size_t offset) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) {
        return {};
    }

    std::vector<core::ClipSummary> summaries;
    StatementGuard stmt;

    // 列表分页只读取正文前缀用于生成摘要，避免大文本全量拷入 UI 列表
    if (searchQuery.empty()) {
        const char* sql =
            "SELECT id, kind, bytes, last_ms, pinned, substr(COALESCE(body, ''), 1, 512) "
            "FROM clip "
            "ORDER BY pinned DESC, last_ms DESC, id DESC "
            "LIMIT ? OFFSET ?;";
        const int rc = sqlite3_prepare_v2(db_, sql, -1, stmt.AddressOf(), nullptr);
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "Failed to prepare summary list query");
        }
        sqlite3_bind_int64(stmt.Get(), 1, static_cast<sqlite3_int64>(limit));
        sqlite3_bind_int64(stmt.Get(), 2, static_cast<sqlite3_int64>(offset));
    } else {
        const char* sql =
            "SELECT id, kind, bytes, last_ms, pinned, substr(COALESCE(body, ''), 1, 512) "
            "FROM clip "
            "WHERE kind='text' AND body LIKE ? ESCAPE '\\' "
            "ORDER BY pinned DESC, last_ms DESC, id DESC "
            "LIMIT ? OFFSET ?;";
        const int rc = sqlite3_prepare_v2(db_, sql, -1, stmt.AddressOf(), nullptr);
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "Failed to prepare filtered summary query");
        }
        const std::string likePattern = EscapeLikePattern(searchQuery);
        sqlite3_bind_text(stmt.Get(), 1, likePattern.data(), static_cast<int>(likePattern.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt.Get(), 2, static_cast<sqlite3_int64>(limit));
        sqlite3_bind_int64(stmt.Get(), 3, static_cast<sqlite3_int64>(offset));
    }

    while (sqlite3_step(stmt.Get()) == SQLITE_ROW) {
        core::ClipSummary summary;
        summary.id = sqlite3_column_int64(stmt.Get(), 0);

        const char* kindStr = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 1));
        if (kindStr != nullptr && std::strcmp(kindStr, "image") == 0) {
            summary.kind = core::ClipKind::Image;
        } else if (kindStr != nullptr && std::strcmp(kindStr, "file") == 0) {
            summary.kind = core::ClipKind::File;
        } else {
            summary.kind = core::ClipKind::Text;
        }

        summary.bytes = static_cast<std::uint64_t>(sqlite3_column_int64(stmt.Get(), 2));
        summary.lastMs = sqlite3_column_int64(stmt.Get(), 3);
        summary.pinned = (sqlite3_column_int(stmt.Get(), 4) != 0);

        const char* prefixPtr = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 5));
        const int prefixLen = sqlite3_column_bytes(stmt.Get(), 5);
        if (prefixPtr != nullptr && prefixLen > 0) {
            summary.previewText = modules::text::TextCodec::BuildPreviewSummary(
                std::string_view(prefixPtr, static_cast<std::size_t>(prefixLen)));
        }
        summaries.push_back(std::move(summary));
    }

    return summaries;
}

std::optional<core::ClipItem> SqliteStorage::GetById(std::int64_t clipId) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) {
        return std::nullopt;
    }

    StatementGuard stmt;
    const char* sql =
        "SELECT id, kind, digest, bytes, last_ms, pinned, body "
        "FROM clip WHERE id=?;";
    const int rc = sqlite3_prepare_v2(db_, sql, -1, stmt.AddressOf(), nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to prepare GetById query");
    }
    sqlite3_bind_int64(stmt.Get(), 1, clipId);

    if (sqlite3_step(stmt.Get()) != SQLITE_ROW) {
        return std::nullopt;
    }

    core::ClipItem item;
    item.id = sqlite3_column_int64(stmt.Get(), 0);

    const char* kindStr = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 1));
    if (kindStr != nullptr && std::strcmp(kindStr, "image") == 0) {
        item.kind = core::ClipKind::Image;
    } else if (kindStr != nullptr && std::strcmp(kindStr, "file") == 0) {
        item.kind = core::ClipKind::File;
    } else {
        item.kind = core::ClipKind::Text;
    }

    const void* digestBlob = sqlite3_column_blob(stmt.Get(), 2);
    const int digestLen = sqlite3_column_bytes(stmt.Get(), 2);
    if (digestBlob != nullptr && digestLen == static_cast<int>(item.digest.size())) {
        std::memcpy(item.digest.data(), digestBlob, item.digest.size());
    }

    item.bytes = static_cast<std::uint64_t>(sqlite3_column_int64(stmt.Get(), 3));
    item.lastMs = sqlite3_column_int64(stmt.Get(), 4);
    item.pinned = (sqlite3_column_int(stmt.Get(), 5) != 0);

    const char* bodyPtr = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 6));
    const int bodyLen = sqlite3_column_bytes(stmt.Get(), 6);
    if (bodyPtr != nullptr && bodyLen > 0) {
        item.body.assign(bodyPtr, static_cast<std::size_t>(bodyLen));
    }

    return item;
}

bool SqliteStorage::SetPinned(std::int64_t clipId, bool pinned) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) {
        return false;
    }

    StatementGuard stmt;
    const int rc = sqlite3_prepare_v2(db_, "UPDATE clip SET pinned=? WHERE id=?;", -1, stmt.AddressOf(), nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to prepare SetPinned update");
    }
    sqlite3_bind_int(stmt.Get(), 1, pinned ? 1 : 0);
    sqlite3_bind_int64(stmt.Get(), 2, clipId);

    const int stepRc = sqlite3_step(stmt.Get());
    if (stepRc != SQLITE_DONE) {
        ThrowSqliteError(stepRc, "Failed to execute SetPinned update");
    }
    return sqlite3_changes(db_) > 0;
}

bool SqliteStorage::DeleteById(std::int64_t clipId) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) {
        return false;
    }

    StatementGuard stmt;
    const int rc = sqlite3_prepare_v2(db_, "DELETE FROM clip WHERE id=?;", -1, stmt.AddressOf(), nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to prepare DeleteById");
    }
    sqlite3_bind_int64(stmt.Get(), 1, clipId);

    const int stepRc = sqlite3_step(stmt.Get());
    if (stepRc != SQLITE_DONE) {
        ThrowSqliteError(stepRc, "Failed to execute DeleteById");
    }
    return sqlite3_changes(db_) > 0;
}

std::uint64_t SqliteStorage::ClearHistory(bool includePinned) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) {
        return 0;
    }

    ExecSqlLocked("BEGIN IMMEDIATE;");
    try {
        const char* sql = includePinned ? "DELETE FROM clip;" : "DELETE FROM clip WHERE pinned=0;";
        ExecSqlLocked(sql);
        const std::uint64_t deleted = static_cast<std::uint64_t>(sqlite3_changes(db_));
        ExecSqlLocked("COMMIT;");
        core::Logger::Instance().Log(
            core::LogLevel::Info,
            {"storage", includePinned ? "HISTORY_CLEARED_ALL" : "HISTORY_CLEARED_UNPINNED", -1, static_cast<std::int64_t>(deleted)});
        return deleted;
    } catch (...) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        throw;
    }
}

core::StorageStats SqliteStorage::GetStats() {
    std::lock_guard<std::mutex> lock(mutex_);
    core::StorageStats stats;
    stats.memoryFallbackMode = memoryFallbackMode_;
    if (db_ == nullptr) {
        return stats;
    }

    std::uint64_t pinnedBytes = 0;
    QueryCountsLocked(stats.totalCount, stats.pinnedCount, stats.totalBytes, pinnedBytes);
    return stats;
}

LimitEstimate SqliteStorage::EstimateEvictionForLimits(std::uint32_t newMaxCount, std::uint64_t newMaxBytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    LimitEstimate estimate;
    if (db_ == nullptr) {
        return estimate;
    }

    std::uint64_t totalCount = 0;
    std::uint64_t pinnedCount = 0;
    std::uint64_t totalBytes = 0;
    std::uint64_t pinnedBytes = 0;
    QueryCountsLocked(totalCount, pinnedCount, totalBytes, pinnedBytes);

    if (pinnedCount > newMaxCount || pinnedBytes > newMaxBytes) {
        estimate.applicable = false;
        estimate.willEvictCount = 0;
        return estimate;
    }

    if (totalCount <= newMaxCount && totalBytes <= newMaxBytes) {
        return estimate;
    }

    StatementGuard stmt;
    const int rc = sqlite3_prepare_v2(
        db_,
        "SELECT bytes FROM clip WHERE pinned=0 ORDER BY last_ms ASC, id ASC;",
        -1,
        stmt.AddressOf(),
        nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to prepare eviction estimate query");
    }

    while ((totalCount > newMaxCount || totalBytes > newMaxBytes) && sqlite3_step(stmt.Get()) == SQLITE_ROW) {
        const std::uint64_t bytes = static_cast<std::uint64_t>(sqlite3_column_int64(stmt.Get(), 0));
        --totalCount;
        totalBytes = (totalBytes >= bytes) ? (totalBytes - bytes) : 0;
        ++estimate.willEvictCount;
    }

    estimate.applicable = (totalCount <= newMaxCount && totalBytes <= newMaxBytes);
    return estimate;
}

bool SqliteStorage::ApplyLimits(std::uint32_t newMaxCount,
                                std::uint64_t newMaxBytes,
                                std::uint64_t& outEvictedCount) {
    std::lock_guard<std::mutex> lock(mutex_);
    outEvictedCount = 0;
    if (db_ == nullptr) {
        return false;
    }

    ExecSqlLocked("BEGIN IMMEDIATE;");
    try {
        if (!EvictWithinTransactionLocked(newMaxCount, newMaxBytes, outEvictedCount)) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
        ExecSqlLocked("COMMIT;");
        return true;
    } catch (...) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        throw;
    }
}

int SqliteStorage::GetSchemaVersion() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) {
        return 0;
    }

    StatementGuard stmt;
    const int rc = sqlite3_prepare_v2(db_, "PRAGMA user_version;", -1, stmt.AddressOf(), nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to query schema version");
    }
    if (sqlite3_step(stmt.Get()) == SQLITE_ROW) {
        return sqlite3_column_int(stmt.Get(), 0);
    }
    return 0;
}

}  // namespace quickclip::storage
