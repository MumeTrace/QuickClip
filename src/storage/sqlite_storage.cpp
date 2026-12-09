/**
 * @file sqlite_storage.cpp
 * @brief QuickClip SQLite3 持久化存储、图片受管缓存与内存降级实现
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "storage/sqlite_storage.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <unordered_set>

#ifdef _WIN32
#include <windows.h>
#endif

#include "core/exceptions.h"
#include "core/logger.h"
#include "core/sha256.h"
#include "modules/text/text_codec.h"

namespace quickclip::storage {

namespace {

/**
 * @brief v1 建表 DDL（clip / asset 表与相关索引）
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
 */
bool IsDiskFullError(int rc) noexcept {
    return rc == SQLITE_FULL || rc == SQLITE_IOERR_WRITE;
}

/**
 * @brief 根据 SQLite 错误码抛出对应领域异常
 */
[[noreturn]] void ThrowSqliteError(int rc, const std::string& context) {
    if (IsDiskFullError(rc)) {
        throw core::DiskSpaceException(context + " (SQLITE_FULL)");
    }
    throw core::StorageException(context + " (rc=" + std::to_string(rc) + ")");
}

/**
 * @brief 对 SQLite LIKE 模式串中的通配符进行转义（使用 '\' 作为转义符）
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

/**
 * @brief 生成 32 位随机小写十六进制文件名主体，避免外部显示名污染缓存路径
 */
std::string GenerateRandomHexId() {
    thread_local std::mt19937_64 rng([]() {
        std::random_device rd;
        return (static_cast<std::uint64_t>(rd()) << 32U) ^ static_cast<std::uint64_t>(rd());
    }());
    const std::uint64_t hi = rng();
    const std::uint64_t lo = rng();
    char buf[33]{};
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(hi),
                  static_cast<unsigned long long>(lo));
    return std::string(buf);
}

/**
 * @brief 将受管图片格式标识映射为安全文件后缀
 */
const char* SafeImageExtension(std::string_view format) noexcept {
    if (format == "png") {
        return ".png";
    }
    if (format == "dibv5") {
        return ".dibv5";
    }
    return ".dib";
}

/**
 * @brief 校验相对路径是否仅由程序生成的受管子路径组成（拒绝绝对路径、盘符、反斜杠与上跳）
 */
bool IsValidManagedRelpath(std::string_view relpath) noexcept {
    if (relpath.empty() || relpath.size() > 512U) {
        return false;
    }
    if (relpath.front() == '/' || relpath.front() == '\\' || relpath.find(':') != std::string_view::npos) {
        return false;
    }
    if (relpath.find('\\') != std::string_view::npos || relpath.find("..") != std::string_view::npos) {
        return false;
    }
    return relpath.rfind("images/", 0) == 0 || relpath.rfind("files/", 0) == 0;
}

/**
 * @brief 将 UTF-8 相对路径构造为 std::filesystem::path（保留中文与全部 Unicode 字符）
 */
std::filesystem::path Utf8ToPath(std::string_view utf8) {
    return std::filesystem::path(std::u8string(
        reinterpret_cast<const char8_t*>(utf8.data()),
        reinterpret_cast<const char8_t*>(utf8.data() + utf8.size())));
}

/**
 * @brief 检查目标路径是否为 Windows 重解析点（符号链接/挂载点），清理时跳过此类对象
 */
bool IsReparsePointPath(const std::filesystem::path& targetPath) noexcept {
#ifdef _WIN32
    const DWORD attrs = GetFileAttributesW(targetPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    std::error_code ec;
    return std::filesystem::is_symlink(targetPath, ec);
#endif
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
    memoryAssetBlobs_.clear();

    std::error_code ec;
    if (dbPath.has_parent_path()) {
        std::filesystem::create_directories(dbPath.parent_path(), ec);
        if (ec) {
            throw core::StorageException("Failed to create database directory");
        }
        cacheRoot_ = (dbPath.parent_path() / "cache").lexically_normal();
    } else {
        cacheRoot_ = (std::filesystem::current_path() / "cache").lexically_normal();
    }
    std::filesystem::create_directories(cacheRoot_ / "images", ec);
    std::filesystem::create_directories(cacheRoot_ / "files", ec);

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
        // 打开或校验失败时关闭句柄，不覆盖原损坏数据库文件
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
    memoryAssetBlobs_.clear();
    cacheRoot_.clear();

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
    activeClipboardRelpaths_.clear();
    FlushDeferredDeletesLocked();
    if (db_ != nullptr) {
        sqlite3_close_v2(db_);
        db_ = nullptr;
    }
    memoryFallbackMode_ = false;
    memoryAssetBlobs_.clear();
}

bool SqliteStorage::IsMemoryFallbackMode() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return memoryFallbackMode_;
}

std::filesystem::path SqliteStorage::CacheRoot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cacheRoot_;
}

void SqliteStorage::InitializeSchemaLocked(sqlite3* dbHandle, bool isMemoryDb) {
    // 1. 每个连接开启外键约束并设置有限 busy_timeout
    sqlite3_busy_timeout(dbHandle, busyTimeoutMs_);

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
        // 2. 非内存库先执行轻量完整性校验，损坏数据库不覆盖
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

    // 4. 全新空库按 v1 DDL 初始化表与索引
    if (userVersion == 0) {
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

    // 5. 文件库启用 WAL 模式提升读写稳定性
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

std::optional<std::filesystem::path> SqliteStorage::ResolveManagedPathLocked(std::string_view relpath) const noexcept {
    if (cacheRoot_.empty() || !IsValidManagedRelpath(relpath)) {
        return std::nullopt;
    }

    const std::filesystem::path candidate = (cacheRoot_ / Utf8ToPath(relpath)).lexically_normal();
    const std::wstring rootStr = cacheRoot_.wstring();
    const std::wstring candStr = candidate.wstring();
    if (candStr.size() <= rootStr.size() || candStr.compare(0, rootStr.size(), rootStr) != 0) {
        return std::nullopt;
    }
    const wchar_t sep = candStr[rootStr.size()];
    if (sep != L'\\' && sep != L'/') {
        return std::nullopt;
    }
    return candidate;
}

void SqliteStorage::CleanupEmptyFileGroupDirsLocked(const std::filesystem::path& deletedFilePath) noexcept {
    if (cacheRoot_.empty()) {
        return;
    }
    const std::filesystem::path filesRoot = (cacheRoot_ / "files").lexically_normal();
    std::filesystem::path current = deletedFilePath.parent_path().lexically_normal();

    // 最多向上清理两层（<ordinal> 与 <groupId>），且不越过 cache/files 根目录
    for (int depth = 0; depth < 2; ++depth) {
        if (current.empty() || current == filesRoot || current == cacheRoot_) {
            break;
        }
        const std::wstring filesRootStr = filesRoot.wstring();
        const std::wstring curStr = current.wstring();
        if (curStr.size() <= filesRootStr.size() || curStr.compare(0, filesRootStr.size(), filesRootStr) != 0) {
            break;
        }
        if (IsReparsePointPath(current)) {
            break;
        }
        std::error_code ec;
        if (!std::filesystem::is_empty(current, ec) || ec) {
            break;
        }
        std::filesystem::remove(current, ec);
        current = current.parent_path().lexically_normal();
    }
}

void SqliteStorage::DeleteManagedFilesLocked(const std::vector<std::string>& relpaths) noexcept {
    for (const std::string& relpath : relpaths) {
        // 若当前系统剪贴板仍引用此受管快照，则延后回收避免刚写回即被淘汰导致粘贴失败
        if (activeClipboardRelpaths_.contains(relpath)) {
            deferredDeleteRelpaths_.insert(relpath);
            continue;
        }
        if (memoryFallbackMode_) {
            memoryAssetBlobs_.erase(relpath);
            continue;
        }
        const auto fullPathOpt = ResolveManagedPathLocked(relpath);
        if (!fullPathOpt.has_value() || IsReparsePointPath(*fullPathOpt)) {
            continue;
        }
        std::error_code ec;
        std::filesystem::remove(*fullPathOpt, ec);
        CleanupEmptyFileGroupDirsLocked(*fullPathOpt);
    }
}

void SqliteStorage::FlushDeferredDeletesLocked() noexcept {
    if (deferredDeleteRelpaths_.empty()) {
        return;
    }
    std::vector<std::string> readyToDelete;
    for (auto it = deferredDeleteRelpaths_.begin(); it != deferredDeleteRelpaths_.end();) {
        if (!activeClipboardRelpaths_.contains(*it)) {
            readyToDelete.push_back(*it);
            it = deferredDeleteRelpaths_.erase(it);
        } else {
            ++it;
        }
    }
    if (!readyToDelete.empty()) {
        DeleteManagedFilesLocked(readyToDelete);
    }
}

bool SqliteStorage::CompareTwoManagedAssetsLocked(std::string_view existingRelpath,
                                                  std::string_view stagedRelpath,
                                                  std::span<const std::uint8_t> stagedMemoryBytes) const noexcept {
    if (memoryFallbackMode_) {
        const auto it = memoryAssetBlobs_.find(std::string(existingRelpath));
        if (it == memoryAssetBlobs_.end() || it->second.size() != stagedMemoryBytes.size()) {
            return false;
        }
        return stagedMemoryBytes.empty() ||
               std::memcmp(it->second.data(), stagedMemoryBytes.data(), stagedMemoryBytes.size()) == 0;
    }

    const auto existingOpt = ResolveManagedPathLocked(existingRelpath);
    const auto stagedOpt = ResolveManagedPathLocked(stagedRelpath);
    if (!existingOpt.has_value() || !stagedOpt.has_value() ||
        IsReparsePointPath(*existingOpt) || IsReparsePointPath(*stagedOpt)) {
        return false;
    }

    std::error_code ec1;
    std::error_code ec2;
    const auto size1 = std::filesystem::file_size(*existingOpt, ec1);
    const auto size2 = std::filesystem::file_size(*stagedOpt, ec2);
    if (ec1 || ec2 || size1 != size2) {
        return false;
    }
    if (size1 == 0ULL) {
        return true;
    }

    std::ifstream f1(*existingOpt, std::ios::binary);
    std::ifstream f2(*stagedOpt, std::ios::binary);
    if (!f1.is_open() || !f2.is_open()) {
        return false;
    }

    constexpr std::size_t kChunk = 64 * 1024;
    std::vector<std::uint8_t> b1(kChunk);
    std::vector<std::uint8_t> b2(kChunk);
    std::uint64_t remaining = size1;
    while (remaining > 0ULL) {
        const std::size_t toRead = static_cast<std::size_t>(std::min<std::uint64_t>(kChunk, remaining));
        f1.read(reinterpret_cast<char*>(b1.data()), static_cast<std::streamsize>(toRead));
        f2.read(reinterpret_cast<char*>(b2.data()), static_cast<std::streamsize>(toRead));
        if (static_cast<std::size_t>(f1.gcount()) != toRead ||
            static_cast<std::size_t>(f2.gcount()) != toRead ||
            std::memcmp(b1.data(), b2.data(), toRead) != 0) {
            return false;
        }
        remaining -= toRead;
    }
    return true;
}

bool SqliteStorage::AreAllAssetsPresentLocked(std::int64_t clipId) const noexcept {
    if (db_ == nullptr) {
        return false;
    }
    StatementGuard stmt;
    if (sqlite3_prepare_v2(db_, "SELECT relpath FROM asset WHERE clip_id=?;", -1, stmt.AddressOf(), nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_int64(stmt.Get(), 1, clipId);

    int count = 0;
    while (sqlite3_step(stmt.Get()) == SQLITE_ROW) {
        ++count;
        const char* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 0));
        const int len = sqlite3_column_bytes(stmt.Get(), 0);
        if (p == nullptr || len <= 0) {
            return false;
        }
        const std::string_view rel(p, static_cast<std::size_t>(len));
        if (memoryFallbackMode_) {
            if (!memoryAssetBlobs_.contains(std::string(rel))) {
                return false;
            }
        } else {
            const auto fullOpt = ResolveManagedPathLocked(rel);
            std::error_code ec;
            if (!fullOpt.has_value() || IsReparsePointPath(*fullOpt) ||
                !std::filesystem::is_regular_file(*fullOpt, ec) || ec) {
                return false;
            }
        }
    }
    return count > 0;
}

std::string SqliteStorage::WriteImageAtomicallyLocked(std::span<const std::uint8_t> rawBytes,
                                                      std::string_view format) {
    const std::string relpath = "images/" + GenerateRandomHexId() + SafeImageExtension(format);

    if (memoryFallbackMode_) {
        memoryAssetBlobs_[relpath] = std::vector<std::uint8_t>(rawBytes.begin(), rawBytes.end());
        return relpath;
    }

    const auto targetPathOpt = ResolveManagedPathLocked(relpath);
    if (!targetPathOpt.has_value()) {
        throw core::StorageException("Managed image cache path invalid");
    }

    std::error_code ec;
    std::filesystem::create_directories(targetPathOpt->parent_path(), ec);
    if (ec) {
        throw core::StorageException("Failed to create managed image cache directory");
    }

    // 先写同卷临时文件再原子改名，避免崩溃留下半截图片文件
    const std::filesystem::path tempPath = targetPathOpt->wstring() + L".tmp";
    {
        std::ofstream ofs(tempPath, std::ios::binary | std::ios::out | std::ios::trunc);
        if (!ofs.is_open()) {
            throw core::StorageException("Failed to create temporary image cache file");
        }
        ofs.write(reinterpret_cast<const char*>(rawBytes.data()), static_cast<std::streamsize>(rawBytes.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            std::filesystem::remove(tempPath, ec);
            throw core::DiskSpaceException("Failed to write temporary image cache file");
        }
    }

#ifdef _WIN32
    if (!MoveFileExW(tempPath.c_str(), targetPathOpt->c_str(), MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tempPath, ec);
        throw core::StorageException("Failed to commit temporary image cache file");
    }
#else
    std::filesystem::rename(tempPath, *targetPathOpt, ec);
    if (ec) {
        std::filesystem::remove(tempPath, ec);
        throw core::StorageException("Failed to commit temporary image cache file");
    }
#endif

    return relpath;
}

bool SqliteStorage::CompareAssetBytesLocked(std::string_view relpath,
                                            std::span<const std::uint8_t> expectedBytes) const noexcept {
    if (memoryFallbackMode_) {
        const auto it = memoryAssetBlobs_.find(std::string(relpath));
        if (it == memoryAssetBlobs_.end() || it->second.size() != expectedBytes.size()) {
            return false;
        }
        return std::memcmp(it->second.data(), expectedBytes.data(), expectedBytes.size()) == 0;
    }

    const auto fullPathOpt = ResolveManagedPathLocked(relpath);
    if (!fullPathOpt.has_value() || IsReparsePointPath(*fullPathOpt)) {
        return false;
    }

    std::error_code ec;
    const auto fileSize = std::filesystem::file_size(*fullPathOpt, ec);
    if (ec || fileSize != expectedBytes.size()) {
        return false;
    }

    std::ifstream ifs(*fullPathOpt, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }

    constexpr std::size_t kChunkSize = 64 * 1024;
    std::vector<std::uint8_t> chunk(kChunkSize);
    std::size_t offset = 0;
    while (offset < expectedBytes.size()) {
        const std::size_t toRead = std::min(kChunkSize, expectedBytes.size() - offset);
        ifs.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(toRead));
        if (static_cast<std::size_t>(ifs.gcount()) != toRead) {
            return false;
        }
        if (std::memcmp(chunk.data(), expectedBytes.data() + offset, toRead) != 0) {
            return false;
        }
        offset += toRead;
    }
    return true;
}

std::vector<core::ClipAsset> SqliteStorage::LoadAssetsLocked(std::int64_t clipId) {
    std::vector<core::ClipAsset> assets;
    StatementGuard stmt;
    const int rc = sqlite3_prepare_v2(
        db_,
        "SELECT ordinal, relpath, display_name, format, bytes FROM asset WHERE clip_id=? ORDER BY ordinal ASC;",
        -1,
        stmt.AddressOf(),
        nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to prepare asset query");
    }
    sqlite3_bind_int64(stmt.Get(), 1, clipId);

    while (sqlite3_step(stmt.Get()) == SQLITE_ROW) {
        core::ClipAsset asset;
        asset.clipId = clipId;
        asset.ordinal = static_cast<std::uint32_t>(sqlite3_column_int(stmt.Get(), 0));
        if (const char* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 1))) {
            asset.relpath.assign(p, static_cast<std::size_t>(sqlite3_column_bytes(stmt.Get(), 1)));
        }
        if (const char* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 2))) {
            asset.displayName.assign(p, static_cast<std::size_t>(sqlite3_column_bytes(stmt.Get(), 2)));
        }
        if (const char* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 3))) {
            asset.format.assign(p, static_cast<std::size_t>(sqlite3_column_bytes(stmt.Get(), 3)));
        }
        asset.bytes = static_cast<std::uint64_t>(sqlite3_column_int64(stmt.Get(), 4));
        assets.push_back(std::move(asset));
    }
    return assets;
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
                                                 std::uint64_t& outEvictedCount,
                                                 std::vector<std::string>& outRemovedRelpaths) {
    outEvictedCount = 0;
    outRemovedRelpaths.clear();

    std::uint64_t totalCount = 0;
    std::uint64_t pinnedCount = 0;
    std::uint64_t totalBytes = 0;
    std::uint64_t pinnedBytes = 0;
    QueryCountsLocked(totalCount, pinnedCount, totalBytes, pinnedBytes);

    // 置顶项自身超出限额时，禁止静默删除置顶项
    if (pinnedCount > maxCount || pinnedBytes > maxBytes) {
        return false;
    }
    if (totalCount <= maxCount && totalBytes <= maxBytes) {
        return true;
    }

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

    StatementGuard assetStmt;
    rc = sqlite3_prepare_v2(db_, "SELECT relpath FROM asset WHERE clip_id=?;", -1, assetStmt.AddressOf(), nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to prepare eviction asset scan");
    }

    StatementGuard deleteStmt;
    rc = sqlite3_prepare_v2(db_, "DELETE FROM clip WHERE id=?;", -1, deleteStmt.AddressOf(), nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to prepare eviction delete");
    }

    for (std::int64_t id : idsToDelete) {
        sqlite3_reset(assetStmt.Get());
        sqlite3_bind_int64(assetStmt.Get(), 1, id);
        while (sqlite3_step(assetStmt.Get()) == SQLITE_ROW) {
            if (const char* p = reinterpret_cast<const char*>(sqlite3_column_text(assetStmt.Get(), 0))) {
                outRemovedRelpaths.emplace_back(p, static_cast<std::size_t>(sqlite3_column_bytes(assetStmt.Get(), 0)));
            }
        }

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

    std::vector<std::string> filesToDeleteAfterCommit;

    ExecSqlLocked("BEGIN IMMEDIATE;");
    bool transactionOpen = true;
    auto rollbackGuard = [&]() {
        if (transactionOpen) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            transactionOpen = false;
        }
    };

    try {
        // 1. 通过摘要索引定位候选记录，并核对实际正文完全一致后才合并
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
            // 命中去重：仅更新最近复制时间戳，保留原置顶状态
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
            // 2. 新记录插入前校验置顶配额是否已满，不静默删置顶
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

            std::uint64_t evictedCount = 0;
            if (!EvictWithinTransactionLocked(maxHistoryCount, maxCacheBytes, evictedCount, filesToDeleteAfterCommit)) {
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

    // 数据库提交后再回收被淘汰记录关联的受管缓存文件
    if (!filesToDeleteAfterCommit.empty()) {
        DeleteManagedFilesLocked(filesToDeleteAfterCommit);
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

UpsertResult SqliteStorage::UpsertImage(std::span<const std::uint8_t> rawBytes,
                                        std::string_view format,
                                        std::string_view displayName,
                                        std::int64_t timestampMs,
                                        std::uint32_t maxHistoryCount,
                                        std::uint64_t maxCacheBytes,
                                        std::uint64_t maxImageBytes) {
    const auto startTime = std::chrono::steady_clock::now();
    UpsertResult result;

    const std::uint64_t imgBytes = static_cast<std::uint64_t>(rawBytes.size());
    if (imgBytes == 0 || imgBytes > maxImageBytes || imgBytes > maxCacheBytes) {
        result.status = UpsertStatus::RejectedTooLarge;
        return result;
    }

    const core::Digest256 digest = core::Sha256::Compute(rawBytes);

    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) {
        throw core::StorageException("Database is not open");
    }

    // 1. 先检查摘要候选：若命中且现有受管缓存载荷完好并逐字节一致，可直接合并更新时间而无需多写文件
    std::optional<std::int64_t> matchedId;
    {
        StatementGuard lookupStmt;
        const int rc = sqlite3_prepare_v2(
            db_,
            "SELECT c.id, a.relpath FROM clip c "
            "JOIN asset a ON a.clip_id = c.id AND a.ordinal = 0 "
            "WHERE c.kind='image' AND c.digest=? AND a.format=?;",
            -1,
            lookupStmt.AddressOf(),
            nullptr);
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "Failed to prepare image duplicate lookup");
        }
        sqlite3_bind_blob(lookupStmt.Get(), 1, digest.data(), static_cast<int>(digest.size()), SQLITE_STATIC);
        sqlite3_bind_text(lookupStmt.Get(), 2, format.data(), static_cast<int>(format.size()), SQLITE_STATIC);

        while (sqlite3_step(lookupStmt.Get()) == SQLITE_ROW) {
            const std::int64_t candidateId = sqlite3_column_int64(lookupStmt.Get(), 0);
            const char* relPtr = reinterpret_cast<const char*>(sqlite3_column_text(lookupStmt.Get(), 1));
            const int relLen = sqlite3_column_bytes(lookupStmt.Get(), 1);
            if (relPtr != nullptr && relLen > 0) {
                const std::string_view candidateRel(relPtr, static_cast<std::size_t>(relLen));
                if (CompareAssetBytesLocked(candidateRel, rawBytes)) {
                    matchedId = candidateId;
                    break;
                }
            }
        }
    }

    if (matchedId.has_value()) {
        ExecSqlLocked("BEGIN IMMEDIATE;");
        try {
            StatementGuard updateStmt;
            int rc = sqlite3_prepare_v2(db_, "UPDATE clip SET last_ms=? WHERE id=?;", -1, updateStmt.AddressOf(), nullptr);
            if (rc != SQLITE_OK) {
                ThrowSqliteError(rc, "Failed to prepare image duplicate update");
            }
            sqlite3_bind_int64(updateStmt.Get(), 1, timestampMs);
            sqlite3_bind_int64(updateStmt.Get(), 2, *matchedId);
            rc = sqlite3_step(updateStmt.Get());
            if (rc != SQLITE_DONE) {
                ThrowSqliteError(rc, "Failed to update image duplicate timestamp");
            }
            ExecSqlLocked("COMMIT;");
        } catch (...) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            throw;
        }

        result.status = UpsertStatus::UpdatedDuplicate;
        result.clipId = *matchedId;
        const auto elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::steady_clock::now() - startTime)
                                   .count();
        core::Logger::Instance().Log(
            core::LogLevel::Debug,
            {"storage", "IMAGE_DEDUP_UPDATED", elapsedUs, static_cast<std::int64_t>(imgBytes)});
        return result;
    }

    // 2. 新图片：先将原图载荷原子写入受管缓存（临时文件 + 同卷改名），再开启短事务提交数据库
    const std::string stagedRelpath = WriteImageAtomicallyLocked(rawBytes, format);
    std::vector<std::string> filesToDeleteAfterCommit;

    ExecSqlLocked("BEGIN IMMEDIATE;");
    bool transactionOpen = true;
    auto rollbackAndCleanupStaged = [&]() {
        if (transactionOpen) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            transactionOpen = false;
        }
        DeleteManagedFilesLocked({stagedRelpath});
    };

    try {
        std::uint64_t totalCount = 0;
        std::uint64_t pinnedCount = 0;
        std::uint64_t totalBytes = 0;
        std::uint64_t pinnedBytes = 0;
        QueryCountsLocked(totalCount, pinnedCount, totalBytes, pinnedBytes);

        if (pinnedCount >= maxHistoryCount || pinnedBytes + imgBytes > maxCacheBytes) {
            rollbackAndCleanupStaged();
            result.status = UpsertStatus::RejectedPinnedFull;
            core::Logger::Instance().Log(
                core::LogLevel::Warn,
                {"storage", "PINNED_QUOTA_FULL", -1, static_cast<std::int64_t>(pinnedCount)});
            return result;
        }

        // 插入 clip 主行（kind='image', body=NULL）
        StatementGuard clipStmt;
        int rc = sqlite3_prepare_v2(
            db_,
            "INSERT INTO clip(kind, digest, bytes, last_ms, pinned, body) VALUES('image', ?, ?, ?, 0, NULL);",
            -1,
            clipStmt.AddressOf(),
            nullptr);
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "Failed to prepare image clip insert");
        }
        sqlite3_bind_blob(clipStmt.Get(), 1, digest.data(), static_cast<int>(digest.size()), SQLITE_STATIC);
        sqlite3_bind_int64(clipStmt.Get(), 2, static_cast<sqlite3_int64>(imgBytes));
        sqlite3_bind_int64(clipStmt.Get(), 3, timestampMs);

        rc = sqlite3_step(clipStmt.Get());
        if (rc != SQLITE_DONE) {
            ThrowSqliteError(rc, "Failed to insert image clip record");
        }
        const std::int64_t insertedId = sqlite3_last_insert_rowid(db_);

        // 插入关联 asset 子行（ordinal = 0）
        StatementGuard assetStmt;
        rc = sqlite3_prepare_v2(
            db_,
            "INSERT INTO asset(clip_id, ordinal, relpath, display_name, format, bytes) VALUES(?, 0, ?, ?, ?, ?);",
            -1,
            assetStmt.AddressOf(),
            nullptr);
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "Failed to prepare image asset insert");
        }
        sqlite3_bind_int64(assetStmt.Get(), 1, insertedId);
        sqlite3_bind_text(assetStmt.Get(), 2, stagedRelpath.data(), static_cast<int>(stagedRelpath.size()), SQLITE_STATIC);
        sqlite3_bind_text(assetStmt.Get(), 3, displayName.data(), static_cast<int>(displayName.size()), SQLITE_STATIC);
        sqlite3_bind_text(assetStmt.Get(), 4, format.data(), static_cast<int>(format.size()), SQLITE_STATIC);
        sqlite3_bind_int64(assetStmt.Get(), 5, static_cast<sqlite3_int64>(imgBytes));

        rc = sqlite3_step(assetStmt.Get());
        if (rc != SQLITE_DONE) {
            ThrowSqliteError(rc, "Failed to insert image asset record");
        }

        std::uint64_t evictedCount = 0;
        if (!EvictWithinTransactionLocked(maxHistoryCount, maxCacheBytes, evictedCount, filesToDeleteAfterCommit)) {
            rollbackAndCleanupStaged();
            result.status = UpsertStatus::RejectedPinnedFull;
            return result;
        }

        ExecSqlLocked("COMMIT;");
        transactionOpen = false;

        result.status = UpsertStatus::Inserted;
        result.clipId = insertedId;
        result.evictedCount = evictedCount;
    } catch (...) {
        rollbackAndCleanupStaged();
        throw;
    }

    // 事务提交成功后回收被淘汰记录关联的受管缓存文件
    if (!filesToDeleteAfterCommit.empty()) {
        DeleteManagedFilesLocked(filesToDeleteAfterCommit);
    }

    const auto elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                               std::chrono::steady_clock::now() - startTime)
                               .count();
    core::Logger::Instance().Log(
        core::LogLevel::Debug,
        {"storage", "IMAGE_INSERTED", elapsedUs, static_cast<std::int64_t>(imgBytes)});
    return result;
}

UpsertResult SqliteStorage::UpsertFileGroup(const modules::file::StagedFileGroup& staged,
                                            std::int64_t timestampMs,
                                            std::uint32_t maxHistoryCount,
                                            std::uint64_t maxCacheBytes) {
    const auto startTime = std::chrono::steady_clock::now();
    UpsertResult result;

    if (!staged.success || staged.members.empty()) {
        result.status = UpsertStatus::RejectedTooLarge;
        return result;
    }
    if (staged.totalBytes > maxCacheBytes) {
        result.status = UpsertStatus::RejectedTooLarge;
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<std::string> stagedPaths;
        for (const auto& m : staged.members) {
            stagedPaths.push_back(m.relpath);
        }
        DeleteManagedFilesLocked(stagedPaths);
        return result;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) {
        throw core::StorageException("Database is not open");
    }

    auto cleanupStagedFiles = [&]() {
        std::vector<std::string> stagedPaths;
        stagedPaths.reserve(staged.members.size());
        for (const auto& m : staged.members) {
            stagedPaths.push_back(m.relpath);
        }
        DeleteManagedFilesLocked(stagedPaths);
    };

    // 1. 按摘要索引定位候选文件组，并逐项核对顺序、原文件名、大小及受管文件内容一致后才合并
    std::optional<std::int64_t> matchedId;
    {
        StatementGuard lookupStmt;
        const int rc = sqlite3_prepare_v2(
            db_,
            "SELECT id FROM clip WHERE kind='file' AND digest=?;",
            -1,
            lookupStmt.AddressOf(),
            nullptr);
        if (rc != SQLITE_OK) {
            cleanupStagedFiles();
            ThrowSqliteError(rc, "Failed to prepare file group duplicate lookup");
        }
        sqlite3_bind_blob(lookupStmt.Get(), 1, staged.groupDigest.data(), static_cast<int>(staged.groupDigest.size()), SQLITE_STATIC);

        while (sqlite3_step(lookupStmt.Get()) == SQLITE_ROW) {
            const std::int64_t candidateId = sqlite3_column_int64(lookupStmt.Get(), 0);
            const auto existingAssets = LoadAssetsLocked(candidateId);
            if (existingAssets.size() != staged.members.size()) {
                continue;
            }
            bool allMatch = true;
            for (std::size_t i = 0; i < existingAssets.size(); ++i) {
                const auto& ex = existingAssets[i];
                const auto& st = staged.members[i];
                if (ex.ordinal != st.ordinal ||
                    ex.displayName != st.displayName ||
                    ex.bytes != st.bytes ||
                    !CompareTwoManagedAssetsLocked(ex.relpath, st.relpath, st.memoryBytes)) {
                    allMatch = false;
                    break;
                }
            }
            if (allMatch) {
                matchedId = candidateId;
                break;
            }
        }
    }

    if (matchedId.has_value()) {
        ExecSqlLocked("BEGIN IMMEDIATE;");
        try {
            StatementGuard updateStmt;
            int rc = sqlite3_prepare_v2(db_, "UPDATE clip SET last_ms=? WHERE id=?;", -1, updateStmt.AddressOf(), nullptr);
            if (rc != SQLITE_OK) {
                ThrowSqliteError(rc, "Failed to prepare file group duplicate update");
            }
            sqlite3_bind_int64(updateStmt.Get(), 1, timestampMs);
            sqlite3_bind_int64(updateStmt.Get(), 2, *matchedId);
            rc = sqlite3_step(updateStmt.Get());
            if (rc != SQLITE_DONE) {
                ThrowSqliteError(rc, "Failed to update file group timestamp");
            }
            ExecSqlLocked("COMMIT;");
        } catch (...) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            cleanupStagedFiles();
            throw;
        }

        // 命中去重后清理本次冗余暂存目录，保留原有受管缓存与置顶状态
        cleanupStagedFiles();
        result.status = UpsertStatus::UpdatedDuplicate;
        result.clipId = *matchedId;

        const auto elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::steady_clock::now() - startTime)
                                   .count();
        core::Logger::Instance().Log(
            core::LogLevel::Debug,
            {"storage", "FILE_GROUP_DEDUP_UPDATED", elapsedUs, static_cast<std::int64_t>(staged.totalBytes)});
        return result;
    }

    // 2. 新文件组入库（短事务写入 clip + 全部 asset 并执行最旧非置顶淘汰）
    std::vector<std::string> filesToDeleteAfterCommit;
    ExecSqlLocked("BEGIN IMMEDIATE;");
    bool transactionOpen = true;
    auto rollbackAndCleanup = [&]() {
        if (transactionOpen) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            transactionOpen = false;
        }
        cleanupStagedFiles();
    };

    try {
        std::uint64_t totalCount = 0;
        std::uint64_t pinnedCount = 0;
        std::uint64_t totalBytes = 0;
        std::uint64_t pinnedBytes = 0;
        QueryCountsLocked(totalCount, pinnedCount, totalBytes, pinnedBytes);

        if (pinnedCount >= maxHistoryCount || pinnedBytes + staged.totalBytes > maxCacheBytes) {
            rollbackAndCleanup();
            result.status = UpsertStatus::RejectedPinnedFull;
            core::Logger::Instance().Log(
                core::LogLevel::Warn,
                {"storage", "PINNED_QUOTA_FULL", -1, static_cast<std::int64_t>(pinnedCount)});
            return result;
        }

        StatementGuard clipStmt;
        int rc = sqlite3_prepare_v2(
            db_,
            "INSERT INTO clip(kind, digest, bytes, last_ms, pinned, body) VALUES('file', ?, ?, ?, 0, NULL);",
            -1,
            clipStmt.AddressOf(),
            nullptr);
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "Failed to prepare file clip insert");
        }
        sqlite3_bind_blob(clipStmt.Get(), 1, staged.groupDigest.data(), static_cast<int>(staged.groupDigest.size()), SQLITE_STATIC);
        sqlite3_bind_int64(clipStmt.Get(), 2, static_cast<sqlite3_int64>(staged.totalBytes));
        sqlite3_bind_int64(clipStmt.Get(), 3, timestampMs);
        rc = sqlite3_step(clipStmt.Get());
        if (rc != SQLITE_DONE) {
            ThrowSqliteError(rc, "Failed to insert file clip record");
        }
        const std::int64_t insertedId = sqlite3_last_insert_rowid(db_);

        StatementGuard assetStmt;
        rc = sqlite3_prepare_v2(
            db_,
            "INSERT INTO asset(clip_id, ordinal, relpath, display_name, format, bytes) VALUES(?, ?, ?, ?, ?, ?);",
            -1,
            assetStmt.AddressOf(),
            nullptr);
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "Failed to prepare file asset insert");
        }

        for (const auto& m : staged.members) {
            sqlite3_reset(assetStmt.Get());
            sqlite3_bind_int64(assetStmt.Get(), 1, insertedId);
            sqlite3_bind_int(assetStmt.Get(), 2, static_cast<int>(m.ordinal));
            sqlite3_bind_text(assetStmt.Get(), 3, m.relpath.data(), static_cast<int>(m.relpath.size()), SQLITE_STATIC);
            sqlite3_bind_text(assetStmt.Get(), 4, m.displayName.data(), static_cast<int>(m.displayName.size()), SQLITE_STATIC);
            sqlite3_bind_text(assetStmt.Get(), 5, m.format.data(), static_cast<int>(m.format.size()), SQLITE_STATIC);
            sqlite3_bind_int64(assetStmt.Get(), 6, static_cast<sqlite3_int64>(m.bytes));
            rc = sqlite3_step(assetStmt.Get());
            if (rc != SQLITE_DONE) {
                ThrowSqliteError(rc, "Failed to insert file asset row");
            }
        }

        std::uint64_t evictedCount = 0;
        if (!EvictWithinTransactionLocked(maxHistoryCount, maxCacheBytes, evictedCount, filesToDeleteAfterCommit)) {
            rollbackAndCleanup();
            result.status = UpsertStatus::RejectedPinnedFull;
            return result;
        }

        ExecSqlLocked("COMMIT;");
        transactionOpen = false;

        if (memoryFallbackMode_) {
            for (const auto& m : staged.members) {
                memoryAssetBlobs_[m.relpath] = m.memoryBytes;
            }
        }

        result.status = UpsertStatus::Inserted;
        result.clipId = insertedId;
        result.evictedCount = evictedCount;
    } catch (...) {
        rollbackAndCleanup();
        throw;
    }

    if (!filesToDeleteAfterCommit.empty()) {
        DeleteManagedFilesLocked(filesToDeleteAfterCommit);
    }

    const auto elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                               std::chrono::steady_clock::now() - startTime)
                               .count();
    core::Logger::Instance().Log(
        core::LogLevel::Debug,
        {"storage", "FILE_GROUP_INSERTED", elapsedUs, static_cast<std::int64_t>(staged.totalBytes)});
    return result;
}

std::vector<std::wstring> SqliteStorage::ResolveFileGroupPaths(std::int64_t clipId,
                                                               std::vector<std::string>& outRelpaths) const {
    outRelpaths.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr || memoryFallbackMode_) {
        throw core::CacheFileMissingException("File group cannot resolve disk snapshot in current mode");
    }

    StatementGuard stmt;
    const int rc = sqlite3_prepare_v2(
        db_,
        "SELECT relpath FROM asset WHERE clip_id=? ORDER BY ordinal ASC;",
        -1,
        stmt.AddressOf(),
        nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to query file group assets");
    }
    sqlite3_bind_int64(stmt.Get(), 1, clipId);

    std::vector<std::wstring> paths;
    while (sqlite3_step(stmt.Get()) == SQLITE_ROW) {
        const char* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 0));
        const int len = sqlite3_column_bytes(stmt.Get(), 0);
        if (p == nullptr || len <= 0) {
            throw core::CacheFileMissingException("File group member relpath missing");
        }
        std::string rel(p, static_cast<std::size_t>(len));
        const auto fullOpt = ResolveManagedPathLocked(rel);
        std::error_code ec;
        if (!fullOpt.has_value() || IsReparsePointPath(*fullOpt) ||
            !std::filesystem::is_regular_file(*fullOpt, ec) || ec) {
            // 任意成员缓存缺失即整组禁用回填
            throw core::CacheFileMissingException("One or more managed file snapshots are missing");
        }
        paths.push_back(fullOpt->wstring());
        outRelpaths.push_back(std::move(rel));
    }

    if (paths.empty()) {
        throw core::CacheFileMissingException("File group has no managed assets");
    }
    return paths;
}

void SqliteStorage::SetActiveClipboardAssets(const std::vector<std::string>& relpaths) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    activeClipboardRelpaths_.clear();
    for (const auto& r : relpaths) {
        activeClipboardRelpaths_.insert(r);
    }
    FlushDeferredDeletesLocked();
}

void SqliteStorage::ReleaseActiveClipboardAssets() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    activeClipboardRelpaths_.clear();
    FlushDeferredDeletesLocked();
}

std::vector<std::uint8_t> SqliteStorage::ReadAssetBytes(std::string_view relpath) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (memoryFallbackMode_) {
        const auto it = memoryAssetBlobs_.find(std::string(relpath));
        if (it == memoryAssetBlobs_.end()) {
            throw core::CacheFileMissingException("In-memory asset missing");
        }
        return it->second;
    }

    const auto fullPathOpt = ResolveManagedPathLocked(relpath);
    if (!fullPathOpt.has_value() || IsReparsePointPath(*fullPathOpt)) {
        throw core::CacheFileMissingException("Asset path invalid or reparse point");
    }

    std::error_code ec;
    if (!std::filesystem::exists(*fullPathOpt, ec) || ec) {
        throw core::CacheFileMissingException("Managed cache file missing");
    }

    const auto size = std::filesystem::file_size(*fullPathOpt, ec);
    if (ec) {
        throw core::CacheFileMissingException("Managed cache file unreadable");
    }
    if (size == 0ULL) {
        return {};
    }

    std::ifstream ifs(*fullPathOpt, std::ios::binary);
    if (!ifs.is_open()) {
        throw core::CacheFileMissingException("Failed to open managed cache file");
    }

    std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
    ifs.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    if (static_cast<std::uint64_t>(ifs.gcount()) != size) {
        throw core::CacheFileMissingException("Managed cache file truncated during read");
    }
    return data;
}

bool SqliteStorage::AssetExists(std::string_view relpath) const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (memoryFallbackMode_) {
        return memoryAssetBlobs_.contains(std::string(relpath));
    }
    const auto fullPathOpt = ResolveManagedPathLocked(relpath);
    if (!fullPathOpt.has_value() || IsReparsePointPath(*fullPathOpt)) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::is_regular_file(*fullPathOpt, ec) && !ec;
}

std::uint64_t SqliteStorage::ReconcileCache() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr || memoryFallbackMode_ || cacheRoot_.empty()) {
        return 0;
    }

    // 收集当前数据库仍在引用的受管相对路径集合
    std::unordered_set<std::string> referenced;
    {
        StatementGuard stmt;
        const int rc = sqlite3_prepare_v2(db_, "SELECT relpath FROM asset;", -1, stmt.AddressOf(), nullptr);
        if (rc != SQLITE_OK) {
            ThrowSqliteError(rc, "Failed to query asset paths during reconcile");
        }
        while (sqlite3_step(stmt.Get()) == SQLITE_ROW) {
            if (const char* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 0))) {
                referenced.emplace(p, static_cast<std::size_t>(sqlite3_column_bytes(stmt.Get(), 0)));
            }
        }
    }

    const std::filesystem::path imagesDir = cacheRoot_ / "images";
    std::error_code ec;
    std::uint64_t removedCount = 0;

    if (std::filesystem::exists(imagesDir, ec) && !ec) {
        for (const auto& entry : std::filesystem::directory_iterator(imagesDir, ec)) {
            if (ec) {
                break;
            }
            const std::filesystem::path p = entry.path();
            if (IsReparsePointPath(p) || !entry.is_regular_file(ec) || ec) {
                continue;
            }

            const std::u8string fileNameU8 = p.filename().u8string();
            const std::string relpath = "images/" + std::string(reinterpret_cast<const char*>(fileNameU8.data()), fileNameU8.size());
            if (!referenced.contains(relpath) && !activeClipboardRelpaths_.contains(relpath)) {
                std::filesystem::remove(p, ec);
                if (!ec) {
                    ++removedCount;
                }
            }
        }
    }

    // 同步对账受管文件快照目录（cache/files/），清理未引用孤儿文件、残留 .tmp 目录与空目录
    const std::filesystem::path filesDir = cacheRoot_ / "files";
    ec.clear();
    if (std::filesystem::exists(filesDir, ec) && !ec) {
        std::vector<std::filesystem::path> dirsToCheckEmpty;
        for (const auto& groupEntry : std::filesystem::directory_iterator(filesDir, ec)) {
            if (ec) {
                break;
            }
            const std::filesystem::path groupPath = groupEntry.path();
            if (IsReparsePointPath(groupPath)) {
                continue;
            }
            const std::u8string groupNameU8 = groupPath.filename().u8string();
            const std::string groupName(reinterpret_cast<const char*>(groupNameU8.data()), groupNameU8.size());

            // 残留的 .tmp_* 目录为异常中断产物，直接清理
            if (groupName.rfind(".tmp_", 0) == 0) {
                std::filesystem::remove_all(groupPath, ec);
                if (!ec) {
                    ++removedCount;
                }
                continue;
            }

            if (groupEntry.is_regular_file(ec) && !ec) {
                std::filesystem::remove(groupPath, ec);
                if (!ec) {
                    ++removedCount;
                }
                continue;
            }

            if (!groupEntry.is_directory(ec) || ec) {
                continue;
            }

            for (const auto& ordEntry : std::filesystem::directory_iterator(groupPath, ec)) {
                if (ec) {
                    break;
                }
                const std::filesystem::path ordPath = ordEntry.path();
                if (IsReparsePointPath(ordPath)) {
                    continue;
                }
                if (!ordEntry.is_directory(ec) || ec) {
                    std::filesystem::remove(ordPath, ec);
                    if (!ec) {
                        ++removedCount;
                    }
                    continue;
                }

                const std::u8string ordNameU8 = ordPath.filename().u8string();
                const std::string ordName(reinterpret_cast<const char*>(ordNameU8.data()), ordNameU8.size());

                for (const auto& fileEntry : std::filesystem::directory_iterator(ordPath, ec)) {
                    if (ec) {
                        break;
                    }
                    const std::filesystem::path fPath = fileEntry.path();
                    if (IsReparsePointPath(fPath) || !fileEntry.is_regular_file(ec) || ec) {
                        continue;
                    }
                    const std::u8string fNameU8 = fPath.filename().u8string();
                    const std::string fName(reinterpret_cast<const char*>(fNameU8.data()), fNameU8.size());
                    const std::string relpath = "files/" + groupName + "/" + ordName + "/" + fName;
                    if (!referenced.contains(relpath) && !activeClipboardRelpaths_.contains(relpath)) {
                        std::filesystem::remove(fPath, ec);
                        if (!ec) {
                            ++removedCount;
                        }
                    }
                }
                dirsToCheckEmpty.push_back(ordPath);
            }
            dirsToCheckEmpty.push_back(groupPath);
        }

        for (const auto& dirPath : dirsToCheckEmpty) {
            std::error_code dirEc;
            if (!IsReparsePointPath(dirPath) && std::filesystem::is_empty(dirPath, dirEc) && !dirEc) {
                std::filesystem::remove(dirPath, dirEc);
            }
        }
    }

    if (removedCount > 0) {
        core::Logger::Instance().Log(
            core::LogLevel::Info,
            {"storage", "ORPHAN_CACHE_RECONCILED", -1, static_cast<std::int64_t>(removedCount)});
    }
    return removedCount;
}

std::vector<core::ClipSummary> SqliteStorage::ListSummaries(std::string_view searchQuery,
                                                            std::size_t limit,
                                                            std::size_t offset,
                                                            std::optional<core::ClipKind> kindFilter) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) {
        return {};
    }

    std::vector<core::ClipSummary> summaries;
    StatementGuard stmt;

    // 联表读取首个受管资源与成员总数，分页仅读取文本前缀或首文件名
    std::string sql =
        "SELECT c.id, c.kind, c.bytes, c.last_ms, c.pinned, "
        "substr(COALESCE(c.body, ''), 1, 512), "
        "COALESCE(a.display_name, ''), COALESCE(a.relpath, ''), COALESCE(a.format, ''), "
        "(SELECT COUNT(*) FROM asset ax WHERE ax.clip_id = c.id) "
        "FROM clip c "
        "LEFT JOIN asset a ON a.clip_id = c.id AND a.ordinal = 0 "
        "WHERE 1=1";
    if (kindFilter.has_value()) {
        sql += " AND c.kind=?";
    }
    if (!searchQuery.empty()) {
        sql += " AND ((c.kind='text' AND c.body LIKE ? ESCAPE '\\') "
               "OR (c.kind<>'text' AND EXISTS (SELECT 1 FROM asset a2 WHERE a2.clip_id = c.id AND a2.display_name LIKE ? ESCAPE '\\')))";
    }
    sql += " ORDER BY c.pinned DESC, c.last_ms DESC, c.id DESC LIMIT ? OFFSET ?;";

    const int rc = sqlite3_prepare_v2(db_, sql.c_str(), -1, stmt.AddressOf(), nullptr);
    if (rc != SQLITE_OK) {
        ThrowSqliteError(rc, "Failed to prepare summary list query");
    }

    int bindIdx = 1;
    if (kindFilter.has_value()) {
        const char* kindStr = core::ClipKindToDbString(*kindFilter);
        sqlite3_bind_text(stmt.Get(), bindIdx++, kindStr, -1, SQLITE_STATIC);
    }
    std::string likePattern;
    if (!searchQuery.empty()) {
        likePattern = EscapeLikePattern(searchQuery);
        sqlite3_bind_text(stmt.Get(), bindIdx++, likePattern.data(), static_cast<int>(likePattern.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt.Get(), bindIdx++, likePattern.data(), static_cast<int>(likePattern.size()), SQLITE_TRANSIENT);
    }
    sqlite3_bind_int64(stmt.Get(), bindIdx++, static_cast<sqlite3_int64>(limit));
    sqlite3_bind_int64(stmt.Get(), bindIdx++, static_cast<sqlite3_int64>(offset));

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

        if (summary.kind == core::ClipKind::Text) {
            const char* prefixPtr = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 5));
            const int prefixLen = sqlite3_column_bytes(stmt.Get(), 5);
            if (prefixPtr != nullptr && prefixLen > 0) {
                summary.previewText = modules::text::TextCodec::BuildPreviewSummary(
                    std::string_view(prefixPtr, static_cast<std::size_t>(prefixLen)));
            }
        } else {
            const char* namePtr = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 6));
            const int nameLen = sqlite3_column_bytes(stmt.Get(), 6);
            if (namePtr != nullptr && nameLen > 0) {
                summary.previewText.assign(namePtr, static_cast<std::size_t>(nameLen));
            } else {
                summary.previewText = (summary.kind == core::ClipKind::Image) ? "图片" : "文件";
            }

            const char* relPtr = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 7));
            const int relLen = sqlite3_column_bytes(stmt.Get(), 7);
            if (relPtr != nullptr && relLen > 0) {
                summary.primaryAssetRelpath.assign(relPtr, static_cast<std::size_t>(relLen));
            }

            const char* fmtPtr = reinterpret_cast<const char*>(sqlite3_column_text(stmt.Get(), 8));
            const int fmtLen = sqlite3_column_bytes(stmt.Get(), 8);
            if (fmtPtr != nullptr && fmtLen > 0) {
                summary.primaryAssetFormat.assign(fmtPtr, static_cast<std::size_t>(fmtLen));
            }

            summary.assetCount = static_cast<std::uint32_t>(sqlite3_column_int(stmt.Get(), 9));
            if (summary.kind == core::ClipKind::File) {
                summary.previewText = modules::file::FileSnapshot::BuildGroupSummaryTitle(
                    summary.previewText, summary.assetCount);
                summary.assetMissing = !AreAllAssetsPresentLocked(summary.id);
            } else {
                // 图片探测首个受管缓存文件是否存在，缺失时不阻断列表展示
                if (summary.primaryAssetRelpath.empty()) {
                    summary.assetMissing = true;
                } else if (memoryFallbackMode_) {
                    summary.assetMissing = !memoryAssetBlobs_.contains(summary.primaryAssetRelpath);
                } else {
                    const auto fullPathOpt = ResolveManagedPathLocked(summary.primaryAssetRelpath);
                    std::error_code ec;
                    summary.assetMissing = !fullPathOpt.has_value() ||
                                           IsReparsePointPath(*fullPathOpt) ||
                                           !std::filesystem::is_regular_file(*fullPathOpt, ec) ||
                                           static_cast<bool>(ec);
                }
            }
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

    if (item.kind != core::ClipKind::Text) {
        item.assets = LoadAssetsLocked(item.id);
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

    std::vector<std::string> relpaths;
    bool deleted = false;

    ExecSqlLocked("BEGIN IMMEDIATE;");
    try {
        const auto assets = LoadAssetsLocked(clipId);
        for (const auto& a : assets) {
            relpaths.push_back(a.relpath);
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
        deleted = (sqlite3_changes(db_) > 0);
        ExecSqlLocked("COMMIT;");
    } catch (...) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        throw;
    }

    // 删除先提交数据库，再回收对应的受管缓存文件
    if (deleted && !relpaths.empty()) {
        DeleteManagedFilesLocked(relpaths);
    }
    return deleted;
}

std::uint64_t SqliteStorage::ClearHistory(bool includePinned) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_ == nullptr) {
        return 0;
    }

    std::vector<std::string> relpaths;
    std::uint64_t deleted = 0;

    ExecSqlLocked("BEGIN IMMEDIATE;");
    try {
        {
            StatementGuard assetStmt;
            const char* assetSql = includePinned
                                       ? "SELECT relpath FROM asset;"
                                       : "SELECT a.relpath FROM asset a JOIN clip c ON c.id = a.clip_id WHERE c.pinned=0;";
            const int rc = sqlite3_prepare_v2(db_, assetSql, -1, assetStmt.AddressOf(), nullptr);
            if (rc != SQLITE_OK) {
                ThrowSqliteError(rc, "Failed to query assets before ClearHistory");
            }
            while (sqlite3_step(assetStmt.Get()) == SQLITE_ROW) {
                if (const char* p = reinterpret_cast<const char*>(sqlite3_column_text(assetStmt.Get(), 0))) {
                    relpaths.emplace_back(p, static_cast<std::size_t>(sqlite3_column_bytes(assetStmt.Get(), 0)));
                }
            }
        }

        const char* sql = includePinned ? "DELETE FROM clip;" : "DELETE FROM clip WHERE pinned=0;";
        ExecSqlLocked(sql);
        deleted = static_cast<std::uint64_t>(sqlite3_changes(db_));
        ExecSqlLocked("COMMIT;");
    } catch (...) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        throw;
    }

    if (!relpaths.empty()) {
        DeleteManagedFilesLocked(relpaths);
    }

    core::Logger::Instance().Log(
        core::LogLevel::Info,
        {"storage", includePinned ? "HISTORY_CLEARED_ALL" : "HISTORY_CLEARED_UNPINNED", -1, static_cast<std::int64_t>(deleted)});
    return deleted;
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

    std::vector<std::string> removedRelpaths;
    ExecSqlLocked("BEGIN IMMEDIATE;");
    try {
        if (!EvictWithinTransactionLocked(newMaxCount, newMaxBytes, outEvictedCount, removedRelpaths)) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
        ExecSqlLocked("COMMIT;");
    } catch (...) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        throw;
    }

    if (!removedRelpaths.empty()) {
        DeleteManagedFilesLocked(removedRelpaths);
    }
    return true;
}

void SqliteStorage::SetBusyTimeoutMs(int timeoutMs) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    busyTimeoutMs_ = (timeoutMs >= 0) ? timeoutMs : 0;
    if (db_ != nullptr) {
        sqlite3_busy_timeout(db_, busyTimeoutMs_);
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
