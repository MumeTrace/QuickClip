/**
 * @file test_storage.cpp
 * @brief SQLite3 存储层（DDL 校验、去重、置顶保护、上限淘汰、损坏/高版本拒写、内存降级）单元测试
 * @author MumeTrace
 * @date 2026-12-08
 */

#include <sqlite3.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "core/exceptions.h"
#include "storage/sqlite_storage.h"
#include "test_framework.h"

namespace {

using namespace quickclip::core;
using namespace quickclip::storage;

/**
 * @brief 生成测试用唯一临时目录，保障每次用例完全隔离
 */
std::filesystem::path MakeUniqueTempDir(const char* prefix) {
    static std::uint64_t counter = 0;
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() /
           (std::string(prefix) + "_" + std::to_string(now) + "_" + std::to_string(++counter));
}

/**
 * @brief 验证建表 DDL、架构版本号、持久化重开与稳定排序
 */
QC_TEST(SchemaInitializationPersistenceAndStableOrdering) {
    const auto dir = MakeUniqueTempDir("qc_storage_init");
    const auto dbPath = dir / "quickclip.db";

    {
        SqliteStorage storage;
        storage.Open(dbPath);
        QC_ASSERT_EQ(kSupportedSchemaVersion, storage.GetSchemaVersion());
        QC_ASSERT_FALSE(storage.IsMemoryFallbackMode());

        // 同毫秒插入两条，按 id DESC 稳定排序
        const auto r1 = storage.UpsertText("first", 1000, 500, kDefaultMaxCacheBytes);
        const auto r2 = storage.UpsertText("second", 1000, 500, kDefaultMaxCacheBytes);
        QC_ASSERT_EQ(UpsertStatus::Inserted, r1.status);
        QC_ASSERT_EQ(UpsertStatus::Inserted, r2.status);
        QC_ASSERT_TRUE(r2.clipId > r1.clipId);

        const auto list = storage.ListSummaries("", 10, 0);
        QC_ASSERT_EQ(static_cast<std::size_t>(2), list.size());
        QC_ASSERT_EQ(r2.clipId, list[0].id);
        QC_ASSERT_EQ(r1.clipId, list[1].id);
    }

    // 重开数据库文件验证数据持久化完整
    {
        SqliteStorage reopened;
        reopened.Open(dbPath);
        const auto stats = reopened.GetStats();
        QC_ASSERT_EQ(static_cast<std::uint64_t>(2), stats.totalCount);
        const auto item = reopened.GetById(1);
        QC_ASSERT_TRUE(item.has_value());
        QC_ASSERT_EQ(std::string("first"), item->body);
    }

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

/**
 * @brief 验证去重更新时间并保留原置顶状态，以及上限淘汰策略（第五阶段 2.2 核心场景）
 */
QC_TEST(DeduplicationPreservesPinAndEvictsOldestUnpinned) {
    const auto dir = MakeUniqueTempDir("qc_storage_evict");
    const auto dbPath = dir / "quickclip.db";

    SqliteStorage storage;
    storage.Open(dbPath);

    // 将上限设为 3，置顶 A，连续复制 B / C / D / C；期望保留 A、C、D 且 C 更新时间
    const auto rA = storage.UpsertText("A", 100, 3, kDefaultMaxCacheBytes);
    QC_ASSERT_TRUE(storage.SetPinned(rA.clipId, true));
    const auto rB = storage.UpsertText("B", 200, 3, kDefaultMaxCacheBytes);
    const auto rC1 = storage.UpsertText("C", 300, 3, kDefaultMaxCacheBytes);
    const auto rD = storage.UpsertText("D", 400, 3, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(static_cast<std::uint64_t>(1), rD.evictedCount);

    // B 应作为最旧非置顶被淘汰，置顶 A 必须保留
    QC_ASSERT_FALSE(storage.GetById(rB.clipId).has_value());
    QC_ASSERT_TRUE(storage.GetById(rA.clipId).has_value());

    // 再次复制 C，命中去重并更新时间到 500，条数不变
    const auto rC2 = storage.UpsertText("C", 500, 3, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::UpdatedDuplicate, rC2.status);
    QC_ASSERT_EQ(rC1.clipId, rC2.clipId);

    // 再次复制已置顶的 A，命中去重且保留置顶状态
    const auto rA2 = storage.UpsertText("A", 600, 3, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::UpdatedDuplicate, rA2.status);
    const auto itemA = storage.GetById(rA.clipId);
    QC_ASSERT_TRUE(itemA.has_value());
    QC_ASSERT_TRUE(itemA->pinned);
    QC_ASSERT_EQ(static_cast<std::int64_t>(600), itemA->lastMs);

    // 期望排序：A（置顶） -> C（last_ms=500） -> D（last_ms=400）
    const auto list = storage.ListSummaries("", 10, 0);
    QC_ASSERT_EQ(static_cast<std::size_t>(3), list.size());
    QC_ASSERT_EQ(rA.clipId, list[0].id);
    QC_ASSERT_EQ(rC1.clipId, list[1].id);
    QC_ASSERT_EQ(rD.clipId, list[2].id);

    storage.Close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

/**
 * @brief 验证置顶占满上限时拒绝新增且绝不静默删置顶；同时验证清空保留/包含置顶
 */
QC_TEST(PinnedQuotaFullProtectionAndClearHistory) {
    const auto dir = MakeUniqueTempDir("qc_storage_pinfull");
    const auto dbPath = dir / "quickclip.db";

    SqliteStorage storage;
    storage.Open(dbPath);

    const auto r1 = storage.UpsertText("P1", 10, 2, kDefaultMaxCacheBytes);
    const auto r2 = storage.UpsertText("P2", 20, 2, kDefaultMaxCacheBytes);
    QC_ASSERT_TRUE(storage.SetPinned(r1.clipId, true));
    QC_ASSERT_TRUE(storage.SetPinned(r2.clipId, true));

    // 上限为 2 且已有 2 条置顶，新增第 3 条必须返回 RejectedPinnedFull 且两条置顶完好
    const auto r3 = storage.UpsertText("NEW", 30, 2, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::RejectedPinnedFull, r3.status);
    QC_ASSERT_EQ(static_cast<std::uint64_t>(2), storage.GetStats().totalCount);

    // 将上限调高到 3 插入一条非置顶，再测试预估与上限冲突校验
    const auto r3Ok = storage.UpsertText("U1", 40, 3, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::Inserted, r3Ok.status);

    const auto badEst = storage.EstimateEvictionForLimits(1, kDefaultMaxCacheBytes);
    QC_ASSERT_FALSE(badEst.applicable);

    std::uint64_t evicted = 0;
    QC_ASSERT_FALSE(storage.ApplyLimits(1, kDefaultMaxCacheBytes, evicted));

    const auto goodEst = storage.EstimateEvictionForLimits(2, kDefaultMaxCacheBytes);
    QC_ASSERT_TRUE(goodEst.applicable);
    QC_ASSERT_EQ(static_cast<std::uint64_t>(1), goodEst.willEvictCount);

    // 清空（默认保留置顶）只删 U1
    QC_ASSERT_EQ(static_cast<std::uint64_t>(1), storage.ClearHistory(false));
    QC_ASSERT_EQ(static_cast<std::uint64_t>(2), storage.GetStats().totalCount);

    // 清空（包含置顶）全清
    QC_ASSERT_EQ(static_cast<std::uint64_t>(2), storage.ClearHistory(true));
    QC_ASSERT_EQ(static_cast<std::uint64_t>(0), storage.GetStats().totalCount);

    storage.Close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

/**
 * @brief 验证搜索通配符转义（% 与 _ 字面量）与分页查询
 */
QC_TEST(SearchEscapingAndPagination) {
    const auto dir = MakeUniqueTempDir("qc_storage_search");
    const auto dbPath = dir / "quickclip.db";

    SqliteStorage storage;
    storage.Open(dbPath);

    storage.UpsertText("100% pass_rate", 100, 100, kDefaultMaxCacheBytes);
    storage.UpsertText("1000 passXrate", 200, 100, kDefaultMaxCacheBytes);
    storage.UpsertText("other text", 300, 100, kDefaultMaxCacheBytes);

    const auto percentHits = storage.ListSummaries("100%", 10, 0);
    QC_ASSERT_EQ(static_cast<std::size_t>(1), percentHits.size());

    const auto underscoreHits = storage.ListSummaries("pass_rate", 10, 0);
    QC_ASSERT_EQ(static_cast<std::size_t>(1), underscoreHits.size());

    const auto page1 = storage.ListSummaries("", 2, 0);
    const auto page2 = storage.ListSummaries("", 2, 2);
    QC_ASSERT_EQ(static_cast<std::size_t>(2), page1.size());
    QC_ASSERT_EQ(static_cast<std::size_t>(1), page2.size());

    // 验证分类标签过滤（全部 / 文本 / 图片 / 文件）
    QC_ASSERT_EQ(static_cast<std::size_t>(3), storage.ListSummaries("", 10, 0, std::nullopt).size());
    QC_ASSERT_EQ(static_cast<std::size_t>(3), storage.ListSummaries("", 10, 0, ClipKind::Text).size());
    QC_ASSERT_EQ(static_cast<std::size_t>(0), storage.ListSummaries("", 10, 0, ClipKind::Image).size());
    QC_ASSERT_EQ(static_cast<std::size_t>(0), storage.ListSummaries("", 10, 0, ClipKind::File).size());

    storage.Close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

/**
 * @brief 验证高版本数据库拒写保护、损坏文件不覆盖以及内存临时降级模式
 */
QC_TEST(HigherSchemaRejectedCorruptNotOverwrittenAndMemoryFallback) {
    const auto dir = MakeUniqueTempDir("qc_storage_guard");
    std::filesystem::create_directories(dir);

    // 1. 构造 user_version = 99 的未来版本数据库，应拒绝打开并抛 StorageException
    const auto futureDb = dir / "future.db";
    {
        sqlite3* raw = nullptr;
        QC_ASSERT_EQ(SQLITE_OK, sqlite3_open(futureDb.string().c_str(), &raw));
        QC_ASSERT_EQ(SQLITE_OK, sqlite3_exec(raw, "PRAGMA user_version=99;", nullptr, nullptr, nullptr));
        sqlite3_close(raw);
    }
    {
        SqliteStorage storage;
        QC_ASSERT_THROWS(storage.Open(futureDb), StorageException);
    }

    // 2. 构造损坏数据库文件，验证抛出 StorageException 且原始字节未被覆盖
    const auto corruptDb = dir / "corrupt.db";
    const std::string sentinel = "NOT_A_VALID_SQLITE_DATABASE_HEADER_CONTENT";
    {
        std::ofstream ofs(corruptDb, std::ios::binary | std::ios::trunc);
        ofs.write(sentinel.data(), static_cast<std::streamsize>(sentinel.size()));
    }
    {
        SqliteStorage storage;
        QC_ASSERT_THROWS(storage.Open(corruptDb), StorageException);

        // 核对损坏文件字节未被篡改
        std::ifstream ifs(corruptDb, std::ios::binary);
        const std::string after((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        QC_ASSERT_EQ(sentinel, after);

        // 启用内存临时降级后仍可正常存取与配额淘汰
        storage.EnableMemoryFallback();
        QC_ASSERT_TRUE(storage.IsMemoryFallbackMode());
        const auto res = storage.UpsertText("fallback_item", 1000, 10, kDefaultMaxCacheBytes);
        QC_ASSERT_EQ(UpsertStatus::Inserted, res.status);
        QC_ASSERT_EQ(static_cast<std::uint64_t>(1), storage.GetStats().totalCount);
    }

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

}  // namespace

int main() {
    return quickclip::test::RunAllTests();
}
