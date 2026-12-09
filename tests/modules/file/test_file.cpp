/**
 * @file test_file.cpp
 * @brief 文件与压缩包快照、去重、延后回收、缓存失效及前三阶段回归单元测试
 * @author MumeTrace
 * @date 2026-12-09
 */

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "clipboard/clipboard_pipeline.h"
#include "clipboard/privacy_policy.h"
#include "core/exceptions.h"
#include "modules/file/file_snapshot.h"
#include "storage/sqlite_storage.h"
#include "test_framework.h"

namespace {

using namespace quickclip::clipboard;
using namespace quickclip::core;
using namespace quickclip::modules::file;
using namespace quickclip::modules::image;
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
 * @brief 写入测试用二进制文件
 */
void WriteBinaryFile(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    QC_ASSERT_TRUE(ofs.is_open());
    if (!content.empty()) {
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
    ofs.flush();
    QC_ASSERT_TRUE(ofs.good());
}

/**
 * @brief 读取文件全部字节为字符串
 */
std::string ReadBinaryFile(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    QC_ASSERT_TRUE(ifs.is_open());
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

/**
 * @brief 构造最小有效 2x2 32bpp DIBV5 用于混合回归测试
 */
std::vector<std::uint8_t> BuildMiniDibV5() {
    BITMAPV5HEADER hdr{};
    hdr.bV5Size = sizeof(BITMAPV5HEADER);
    hdr.bV5Width = 2;
    hdr.bV5Height = -2;
    hdr.bV5Planes = 1;
    hdr.bV5BitCount = 32;
    hdr.bV5Compression = BI_RGB;
    hdr.bV5SizeImage = 16;

    std::vector<std::uint8_t> bytes(sizeof(BITMAPV5HEADER) + 16U, 0xFF);
    std::memcpy(bytes.data(), &hdr, sizeof(BITMAPV5HEADER));
    return bytes;
}

/**
 * @brief 验证同名不同目录多选、顺序判等、零字节文件、中文长文件名与压缩包原样复制
 */
QC_TEST(SameNameDifferentDirsZeroByteUnicodeAndArchive) {
    const auto root = MakeUniqueTempDir("qc_file_multi");
    const auto dbPath = root / "app_data" / "quickclip.db";
    const auto srcDirA = root / "src" / "dirA";
    const auto srcDirB = root / "src" / "dirB";

    const auto fileA = srcDirA / L"same.txt";
    const auto fileB = srcDirB / L"same.txt";
    const auto zeroFile = srcDirA / L"empty_zero.bin";
    const auto chineseLongFile = srcDirB / L"年度财务汇总报表_第四阶段测试样本_2026_完整中文长文件名验证.txt";
    const auto archiveFile = srcDirA / L"backup_bundle.zip";

    WriteBinaryFile(fileA, "PAYLOAD_FROM_DIR_A");
    WriteBinaryFile(fileB, "PAYLOAD_FROM_DIR_B_DIFFERENT");
    WriteBinaryFile(zeroFile, "");
    WriteBinaryFile(chineseLongFile, "unicode_content_ok");
    // 伪造压缩包原始字节，验证仅原样复制不解包不执行
    const std::string rawZipPayload("PK\x03\x04RAW_ARCHIVE_BYTES_NOT_EXTRACTED", 35);
    WriteBinaryFile(archiveFile, rawZipPayload);

    SqliteStorage storage;
    storage.Open(dbPath);

    // 1. 同名不同目录多选 (A, B) 入库并置顶
    const std::vector<std::wstring> orderAB = {fileA.wstring(), fileB.wstring()};
    const auto stagedAB = FileSnapshot::StageGroup(orderAB, storage.CacheRoot(), false);
    QC_ASSERT_TRUE(stagedAB.success);
    QC_ASSERT_EQ(static_cast<std::size_t>(2), stagedAB.members.size());

    const auto resAB = storage.UpsertFileGroup(stagedAB, 1000, 20, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::Inserted, resAB.status);
    QC_ASSERT_TRUE(storage.SetPinned(resAB.clipId, true));

    // 验证两份同名文件在受管缓存中各自独立保留原内容与顺序
    std::vector<std::string> relsAB;
    const auto resolvedAB = storage.ResolveFileGroupPaths(resAB.clipId, relsAB);
    QC_ASSERT_EQ(static_cast<std::size_t>(2), resolvedAB.size());
    QC_ASSERT_EQ(std::string("PAYLOAD_FROM_DIR_A"), ReadBinaryFile(resolvedAB[0]));
    QC_ASSERT_EQ(std::string("PAYLOAD_FROM_DIR_B_DIFFERENT"), ReadBinaryFile(resolvedAB[1]));

    // 2. 同顺序 (A, B) 再次复制命中去重，更新时间戳且保留原置顶
    const auto stagedAB2 = FileSnapshot::StageGroup(orderAB, storage.CacheRoot(), false);
    QC_ASSERT_TRUE(stagedAB2.success);
    const auto resAB2 = storage.UpsertFileGroup(stagedAB2, 2000, 20, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::UpdatedDuplicate, resAB2.status);
    QC_ASSERT_EQ(resAB.clipId, resAB2.clipId);
    const auto reloadedAB = storage.GetById(resAB.clipId);
    QC_ASSERT_TRUE(reloadedAB.has_value() && reloadedAB->pinned);
    QC_ASSERT_EQ(static_cast<std::int64_t>(2000), reloadedAB->lastMs);

    // 3. 反序 (B, A) 顺序不同，应作为独立新记录入库（文件组顺序参与判等）
    const std::vector<std::wstring> orderBA = {fileB.wstring(), fileA.wstring()};
    const auto stagedBA = FileSnapshot::StageGroup(orderBA, storage.CacheRoot(), false);
    QC_ASSERT_TRUE(stagedBA.success);
    const auto resBA = storage.UpsertFileGroup(stagedBA, 3000, 20, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::Inserted, resBA.status);
    QC_ASSERT_NE(resAB.clipId, resBA.clipId);

    // 4. 零字节文件 + 中文长文件名 + 压缩包混合多选
    const std::vector<std::wstring> mixedFiles = {
        archiveFile.wstring(), zeroFile.wstring(), chineseLongFile.wstring()
    };
    const auto stagedMixed = FileSnapshot::StageGroup(mixedFiles, storage.CacheRoot(), false);
    QC_ASSERT_TRUE(stagedMixed.success);
    QC_ASSERT_EQ(std::string("archive"), stagedMixed.members[0].format);
    QC_ASSERT_EQ(static_cast<std::uint64_t>(0), stagedMixed.members[1].bytes);
    QC_ASSERT_EQ(std::string("file"), stagedMixed.members[2].format);

    const auto resMixed = storage.UpsertFileGroup(stagedMixed, 4000, 20, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::Inserted, resMixed.status);

    // 验证搜索可命中组内后面的中文文件名，且压缩包字节逐字节一致
    const auto searchHits = storage.ListSummaries("财务汇总", 10, 0, ClipKind::File);
    QC_ASSERT_EQ(static_cast<std::size_t>(1), searchHits.size());
    QC_ASSERT_EQ(resMixed.clipId, searchHits[0].id);

    std::vector<std::string> mixedRels;
    const auto mixedPaths = storage.ResolveFileGroupPaths(resMixed.clipId, mixedRels);
    QC_ASSERT_EQ(rawZipPayload, ReadBinaryFile(mixedPaths[0]));
    QC_ASSERT_EQ(std::string(""), ReadBinaryFile(mixedPaths[1]));
    QC_ASSERT_EQ(std::string("unicode_content_ok"), ReadBinaryFile(mixedPaths[2]));

    // 5. 清空历史后，用户源文件必须全部完好无损
    storage.ClearHistory(true);
    QC_ASSERT_TRUE(std::filesystem::exists(fileA));
    QC_ASSERT_TRUE(std::filesystem::exists(fileB));
    QC_ASSERT_TRUE(std::filesystem::exists(archiveFile));
    QC_ASSERT_TRUE(std::filesystem::exists(chineseLongFile));

    storage.Close();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

/**
 * @brief 验证目录、UNC 网络路径、独占被锁文件、超大小/超数量限制及半组失败无残留
 */
QC_TEST(UnsupportedPathsLockedFileLimitsAndNoPartialCache) {
    const auto root = MakeUniqueTempDir("qc_file_reject");
    const auto cacheRoot = root / "cache";
    const auto srcDir = root / "src";
    const auto goodFile = srcDir / L"good.txt";
    const auto lockedFile = srcDir / L"locked.txt";
    const auto subDir = srcDir / L"folder_item";

    WriteBinaryFile(goodFile, "valid_bytes");
    WriteBinaryFile(lockedFile, "locked_bytes");
    std::filesystem::create_directories(subDir);

    // 1. UNC 网络路径与相对路径直接拒绝
    QC_ASSERT_TRUE(FileSnapshot::IsNetworkOrUnsupportedPath(L"\\\\server\\share\\file.zip"));
    QC_ASSERT_TRUE(FileSnapshot::IsNetworkOrUnsupportedPath(L"relative\\path.txt"));

    // 2. 多选中混入目录时整组拒绝，不留半组临时文件
    const auto dirRes = FileSnapshot::StageGroup({goodFile.wstring(), subDir.wstring()}, cacheRoot, false);
    QC_ASSERT_FALSE(dirRes.success);
    QC_ASSERT_EQ(SkipReason::UnsupportedFormat, dirRes.skipReason);

    // 3. 模拟读取被独占占用（dwShareMode = 0），验证整组失败且不留半组临时目录
    HANDLE exclusiveLock = CreateFileW(
        lockedFile.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,  // 独占锁定，禁止其他句柄读取
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    QC_ASSERT_TRUE(exclusiveLock != INVALID_HANDLE_VALUE);

    const auto lockRes = FileSnapshot::StageGroup({goodFile.wstring(), lockedFile.wstring()}, cacheRoot, false);
    CloseHandle(exclusiveLock);
    QC_ASSERT_FALSE(lockRes.success);

    // 验证 cache/files 下没有任何半组或 .tmp_* 残留
    const auto filesCacheDir = cacheRoot / "files";
    if (std::filesystem::exists(filesCacheDir)) {
        QC_ASSERT_TRUE(std::filesystem::is_empty(filesCacheDir));
    }

    // 4. 超过总字节上限（设为 5 字节）整组拒绝
    const auto sizeRes = FileSnapshot::StageGroup({goodFile.wstring()}, cacheRoot, false, 32, 5);
    QC_ASSERT_FALSE(sizeRes.success);
    QC_ASSERT_EQ(SkipReason::SizeLimitExceeded, sizeRes.skipReason);

    // 5. 超过数量上限（设为 1 个但传入 2 个）整组拒绝
    const auto countRes = FileSnapshot::StageGroup({goodFile.wstring(), lockedFile.wstring()}, cacheRoot, false, 1, 1024);
    QC_ASSERT_FALSE(countRes.success);
    QC_ASSERT_EQ(SkipReason::SizeLimitExceeded, countRes.skipReason);

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

/**
 * @brief 验证原文件删除后缓存仍可回填、单成员缺失整组失效、延后回收保护与 DROPFILES 往返
 */
QC_TEST(MissingCacheDeferredRecoveryAndDropFilesRoundTrip) {
    const auto root = MakeUniqueTempDir("qc_file_lifecycle");
    const auto dbPath = root / "app_data" / "quickclip.db";
    const auto f1 = root / "src" / L"doc1.txt";
    const auto f2 = root / "src" / L"文档2.zip";
    WriteBinaryFile(f1, "FIRST_DOC");
    WriteBinaryFile(f2, "SECOND_ZIP");

    SqliteStorage storage;
    storage.Open(dbPath);

    const auto staged = FileSnapshot::StageGroup({f1.wstring(), f2.wstring()}, storage.CacheRoot(), false);
    QC_ASSERT_TRUE(staged.success);
    const auto ins = storage.UpsertFileGroup(staged, 1000, 10, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::Inserted, ins.status);

    // 1. 删除原始源文件后，受管缓存完整仍可正常回填与构造 DROPFILES
    std::filesystem::remove(f1);
    std::filesystem::remove(f2);

    std::vector<std::string> activeRels;
    const auto snapPaths = storage.ResolveFileGroupPaths(ins.clipId, activeRels);
    QC_ASSERT_EQ(static_cast<std::size_t>(2), snapPaths.size());
    QC_ASSERT_EQ(std::string("FIRST_DOC"), ReadBinaryFile(snapPaths[0]));
    QC_ASSERT_EQ(std::string("SECOND_ZIP"), ReadBinaryFile(snapPaths[1]));

    // 验证宽字符 DROPFILES 构造与解析往返（多路径 NUL 分隔 + 末尾双 NUL + 中文保留）
    const auto dropBufOpt = FileSnapshot::BuildWideDropFilesBuffer(snapPaths);
    QC_ASSERT_TRUE(dropBufOpt.has_value());
    const auto parsedPathsOpt = FileSnapshot::ParseWideDropFilesBuffer(*dropBufOpt);
    QC_ASSERT_TRUE(parsedPathsOpt.has_value());
    QC_ASSERT_EQ(snapPaths.size(), parsedPathsOpt->size());
    QC_ASSERT_EQ(snapPaths[0], (*parsedPathsOpt)[0]);
    QC_ASSERT_EQ(snapPaths[1], (*parsedPathsOpt)[1]);

    // 2. 延后回收保护：登记当前剪贴板引用后即便清空历史，快照仍可读；解除引用后立刻回收
    storage.SetActiveClipboardAssets(activeRels);
    storage.ClearHistory(true);
    QC_ASSERT_TRUE(std::filesystem::exists(snapPaths[0]));
    QC_ASSERT_TRUE(std::filesystem::exists(snapPaths[1]));

    storage.ReleaseActiveClipboardAssets();
    QC_ASSERT_FALSE(std::filesystem::exists(snapPaths[0]));
    QC_ASSERT_FALSE(std::filesystem::exists(snapPaths[1]));

    // 3. 重新入库后外部删除其中一个受管缓存成员：整组标失效且抛 CacheFileMissingException
    WriteBinaryFile(f1, "FIRST_DOC");
    WriteBinaryFile(f2, "SECOND_ZIP");
    const auto staged2 = FileSnapshot::StageGroup({f1.wstring(), f2.wstring()}, storage.CacheRoot(), false);
    const auto ins2 = storage.UpsertFileGroup(staged2, 2000, 10, kDefaultMaxCacheBytes);
    std::vector<std::string> rels2;
    const auto paths2 = storage.ResolveFileGroupPaths(ins2.clipId, rels2);

    std::filesystem::remove(paths2[1]);
    const auto list = storage.ListSummaries("", 10, 0, ClipKind::File);
    QC_ASSERT_EQ(static_cast<std::size_t>(1), list.size());
    QC_ASSERT_TRUE(list[0].assetMissing);
    QC_ASSERT_THROWS(storage.ResolveFileGroupPaths(ins2.clipId, rels2), CacheFileMissingException);

    // 4. 在 cache/files 下放入残留 .tmp_orphan 目录，验证 ReconcileCache 精准清理
    const auto orphanTmpDir = storage.CacheRoot() / "files" / ".tmp_crashed_group";
    WriteBinaryFile(orphanTmpDir / "0" / "half.bin", "half");
    QC_ASSERT_TRUE(storage.ReconcileCache() >= 1ULL);
    QC_ASSERT_FALSE(std::filesystem::exists(orphanTmpDir));

    storage.Close();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

/**
 * @brief 前三阶段回归验证：混合捕获文本、图片与文件组，检查列表顺序、分类筛选与自写不递归
 */
QC_TEST(Phase1To3RegressionMixedTextImageFileAndSelfWriteGuard) {
    const auto root = MakeUniqueTempDir("qc_file_regression");
    const auto dbPath = root / "app_data" / "quickclip.db";
    const auto sampleFile = root / "src" / L"demo.7z";
    WriteBinaryFile(sampleFile, "7z_payload");

    SqliteStorage storage;
    storage.Open(dbPath);
    PrivacyPolicy policy;
    ClipboardPipeline pipeline(storage, policy);
    pipeline.Start();

    // 依次投递：文本 -> 图片 -> 文件
    const std::vector<char16_t> tUnits = {u'H', u'i', u'\0'};
    TextCaptureTask textTask;
    textTask.rawBytes.resize(tUnits.size() * sizeof(char16_t));
    std::memcpy(textTask.rawBytes.data(), tUnits.data(), textTask.rawBytes.size());
    textTask.encoding = RawTextEncoding::Utf16;
    textTask.sequenceNumber = 100;
    textTask.policyEpoch = policy.CurrentEpoch();
    textTask.capturedMs = 1000;
    QC_ASSERT_TRUE(pipeline.Enqueue(std::move(textTask)));

    ImageCaptureTask imgTask;
    imgTask.rawBytes = BuildMiniDibV5();
    imgTask.format = ImagePayloadFormat::DibV5;
    imgTask.sequenceNumber = 101;
    imgTask.policyEpoch = policy.CurrentEpoch();
    imgTask.capturedMs = 2000;
    QC_ASSERT_TRUE(pipeline.EnqueueImage(std::move(imgTask)));

    FileCaptureTask fileTask;
    fileTask.sourcePaths = {sampleFile.wstring()};
    fileTask.sequenceNumber = 102;
    fileTask.policyEpoch = policy.CurrentEpoch();
    fileTask.capturedMs = 3000;
    QC_ASSERT_TRUE(pipeline.EnqueueFiles(std::move(fileTask)));

    pipeline.WaitUntilIdle();
    pipeline.Stop();

    // 校验混合倒序：文件(3000) -> 图片(2000) -> 文本(1000)
    const auto all = storage.ListSummaries("", 10, 0, std::nullopt);
    QC_ASSERT_EQ(static_cast<std::size_t>(3), all.size());
    QC_ASSERT_EQ(ClipKind::File, all[0].kind);
    QC_ASSERT_EQ(ClipKind::Image, all[1].kind);
    QC_ASSERT_EQ(ClipKind::Text, all[2].kind);

    QC_ASSERT_EQ(static_cast<std::size_t>(1), storage.ListSummaries("", 10, 0, ClipKind::Text).size());
    QC_ASSERT_EQ(static_cast<std::size_t>(1), storage.ListSummaries("", 10, 0, ClipKind::Image).size());
    QC_ASSERT_EQ(static_cast<std::size_t>(1), storage.ListSummaries("", 10, 0, ClipKind::File).size());

    // 校验回写自写抑制，避免写回文件触发递归二次缓存
    SelfWriteGuard guard;
    guard.ArmOneShot(200);
    QC_ASSERT_TRUE(guard.TryConsumeSuppression(guard.ProcessToken(), 200));
    QC_ASSERT_FALSE(guard.TryConsumeSuppression(guard.ProcessToken(), 200));

    storage.Close();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

}  // namespace

int main() {
    return quickclip::test::RunAllTests();
}
