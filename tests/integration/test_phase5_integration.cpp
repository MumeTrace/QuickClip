/**
 * @file test_phase5_integration.cpp
 * @brief 第五阶段全链路功能集成、异常注入与权限边界测试套件
 * @details 覆盖文本/图片/文件全链路捕获-重启-回填核验、上限淘汰与搜索选区稳定、
 *          畸形格式容错、快捷键冲突降级、SQLite 写锁超时与崩溃孤儿恢复、多实例冲突检测。
 * @author MumeTrace
 * @date 2026-12-09
 */

#include <sqlite3.h>
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/single_instance.h"
#include "clipboard/clipboard_pipeline.h"
#include "clipboard/privacy_policy.h"
#include "core/exceptions.h"
#include "core/sha256.h"
#include "hotkey/hotkey_manager.h"
#include "modules/file/file_snapshot.h"
#include "modules/image/image_codec.h"
#include "modules/text/text_codec.h"
#include "storage/sqlite_storage.h"
#include "test_framework.h"

namespace {

using namespace quickclip::app;
using namespace quickclip::clipboard;
using namespace quickclip::core;
using namespace quickclip::hotkey;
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
 * @brief 写入二进制测试文件
 */
void WriteFile(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    QC_ASSERT_TRUE(ofs.is_open());
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    ofs.flush();
    QC_ASSERT_TRUE(ofs.good());
}

/**
 * @brief 读取文件完整内容
 */
std::string ReadFile(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    QC_ASSERT_TRUE(ifs.is_open());
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

/**
 * @brief 将 UTF-16 码元打包为原始字节
 */
std::vector<std::uint8_t> PackUtf16(const std::vector<char16_t>& units) {
    std::vector<std::uint8_t> bytes(units.size() * sizeof(char16_t));
    std::memcpy(bytes.data(), units.data(), bytes.size());
    return bytes;
}

/**
 * @brief 构造 2x2 透明 DIBV5 位图载荷
 */
std::vector<std::uint8_t> BuildTransparentDibV5() {
    BITMAPV5HEADER hdr{};
    hdr.bV5Size = sizeof(BITMAPV5HEADER);
    hdr.bV5Width = 2;
    hdr.bV5Height = -2;
    hdr.bV5Planes = 1;
    hdr.bV5BitCount = 32;
    hdr.bV5Compression = BI_BITFIELDS;
    hdr.bV5RedMask = 0x00FF0000U;
    hdr.bV5GreenMask = 0x0000FF00U;
    hdr.bV5BlueMask = 0x000000FFU;
    hdr.bV5AlphaMask = 0xFF000000U;
    hdr.bV5SizeImage = 16;

    const std::uint8_t bgra[16] = {
        10, 20, 30, 128, 40, 50, 60, 0,
        70, 80, 90, 255, 11, 22, 33, 64
    };
    std::vector<std::uint8_t> out(sizeof(BITMAPV5HEADER) + 16U);
    std::memcpy(out.data(), &hdr, sizeof(BITMAPV5HEADER));
    std::memcpy(out.data() + sizeof(BITMAPV5HEADER), bgra, 16U);
    return out;
}

/**
 * @brief 2.1 全链路集成：文本（按码元）、PNG（按原字节）、DIBV5（按像素）、多文件（按顺序与哈希），捕获 -> 重启 -> 回填
 */
QC_TEST(FullChainTextPngDibFileCaptureRestartAndReadback) {
    const auto root = MakeUniqueTempDir("qc_p5_fullchain");
    const auto dbPath = root / "data" / "quickclip.db";
    const auto f1 = root / "src" / L"alpha.txt";
    const auto f2 = root / "src" / L"中文归档.zip";
    WriteFile(f1, "ALPHA_CONTENT_123");
    WriteFile(f2, "PK\x03\x04ZIP_BINARY_DATA");

    // 复杂 Unicode 文本样本：中文 + 代理对 𠮷 + ZWJ emoji + CRLF
    const std::vector<char16_t> origTextUnits = {
        0x4E2D, 0x6587, 0xD842, 0xDFB7, u'\r', u'\n', 0xD83D, 0xDC68, 0x200D, 0xD83D, 0xDC69, u'\0'
    };

    // 透明 PNG 原图
    DecodedRgbaImage rgba{8, 4, std::vector<std::uint8_t>(8 * 4 * 4, 0x55)};
    rgba.rgba[3] = 100;
    const auto origPngOpt = ImageCodec::EncodeRgbaToPng(rgba);
    QC_ASSERT_TRUE(origPngOpt.has_value());

    const auto origDib = BuildTransparentDibV5();
    const auto origDibDecoded = ImageCodec::ValidateAndDecode(origDib, ImagePayloadFormat::DibV5);
    QC_ASSERT_TRUE(origDibDecoded.success);

    std::int64_t textId = 0;
    std::int64_t pngId = 0;
    std::int64_t dibId = 0;
    std::int64_t fileId = 0;

    // 第一阶段：经由 ClipboardPipeline 异步捕获并持久化
    {
        SqliteStorage storage;
        storage.Open(dbPath);
        PrivacyPolicy policy;
        ClipboardPipeline pipeline(storage, policy);
        pipeline.Start();

        TextCaptureTask tTask{PackUtf16(origTextUnits), RawTextEncoding::Utf16, 0, 1, policy.CurrentEpoch(), 1000};
        ImageCaptureTask pTask{*origPngOpt, ImagePayloadFormat::Png, 2, policy.CurrentEpoch(), 2000};
        ImageCaptureTask dTask{origDib, ImagePayloadFormat::DibV5, 3, policy.CurrentEpoch(), 3000};
        FileCaptureTask fTask{{f1.wstring(), f2.wstring()}, 4, policy.CurrentEpoch(), 4000};

        QC_ASSERT_TRUE(pipeline.Enqueue(std::move(tTask)));
        QC_ASSERT_TRUE(pipeline.EnqueueImage(std::move(pTask)));
        QC_ASSERT_TRUE(pipeline.EnqueueImage(std::move(dTask)));
        QC_ASSERT_TRUE(pipeline.EnqueueFiles(std::move(fTask)));

        pipeline.WaitUntilIdle();
        pipeline.Stop();

        const auto all = storage.ListSummaries("", 10, 0);
        QC_ASSERT_EQ(static_cast<std::size_t>(4), all.size());
        fileId = all[0].id;
        dibId = all[1].id;
        pngId = all[2].id;
        textId = all[3].id;
        storage.Close();
    }

    // 删除源文件模拟“原文件消失但受管缓存完好”
    std::filesystem::remove(f1);
    std::filesystem::remove(f2);

    // 第二阶段：重启重开数据库并执行全类型回填校验
    {
        SqliteStorage reopened;
        reopened.Open(dbPath);
        QC_ASSERT_EQ(static_cast<std::uint64_t>(0), reopened.ReconcileCache());

        // 1. 文本按 UTF-16 码元逐一比对
        const auto textItem = reopened.GetById(textId);
        QC_ASSERT_TRUE(textItem.has_value());
        const auto reEncoded = TextCodec::EncodeUtf8ToUtf16NullTerminated(textItem->body);
        QC_ASSERT_TRUE(reEncoded.has_value());
        QC_ASSERT_EQ(origTextUnits.size(), reEncoded->size());
        for (std::size_t i = 0; i < origTextUnits.size(); ++i) {
            QC_ASSERT_EQ(static_cast<std::uint16_t>(origTextUnits[i]), static_cast<std::uint16_t>((*reEncoded)[i]));
        }

        // 2. PNG 按原始编码逐字节比对
        const auto pngItem = reopened.GetById(pngId);
        QC_ASSERT_TRUE(pngItem.has_value() && pngItem->assets.size() == 1U);
        const auto pngBytes = reopened.ReadAssetBytes(pngItem->assets[0].relpath);
        QC_ASSERT_EQ(*origPngOpt, pngBytes);

        // 3. DIBV5 按尺寸与像素逐字节比对
        const auto dibItem = reopened.GetById(dibId);
        QC_ASSERT_TRUE(dibItem.has_value() && dibItem->assets.size() == 1U);
        const auto dibBytes = reopened.ReadAssetBytes(dibItem->assets[0].relpath);
        const auto dibReloaded = ImageCodec::ValidateAndDecode(dibBytes, ImagePayloadFormat::DibV5);
        QC_ASSERT_TRUE(dibReloaded.success);
        QC_ASSERT_EQ(origDibDecoded.image.width, dibReloaded.image.width);
        QC_ASSERT_EQ(origDibDecoded.image.height, dibReloaded.image.height);
        QC_ASSERT_EQ(origDibDecoded.image.rgba, dibReloaded.image.rgba);

        // 4. 文件组按成员顺序、名称与 SHA-256 比对并构造 DROPFILES 校验
        std::vector<std::string> rels;
        const auto filePaths = reopened.ResolveFileGroupPaths(fileId, rels);
        QC_ASSERT_EQ(static_cast<std::size_t>(2), filePaths.size());
        QC_ASSERT_EQ(Sha256::ToHex(Sha256::Compute("ALPHA_CONTENT_123")),
                     Sha256::ToHex(Sha256::Compute(ReadFile(filePaths[0]))));
        QC_ASSERT_EQ(Sha256::ToHex(Sha256::Compute("PK\x03\x04ZIP_BINARY_DATA")),
                     Sha256::ToHex(Sha256::Compute(ReadFile(filePaths[1]))));
        const auto dropOpt = FileSnapshot::BuildWideDropFilesBuffer(filePaths);
        QC_ASSERT_TRUE(dropOpt.has_value());
        const auto parsedDrop = FileSnapshot::ParseWideDropFilesBuffer(*dropOpt);
        QC_ASSERT_TRUE(parsedDrop.has_value() && parsedDrop->size() == 2U);

        reopened.Close();
    }

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

/**
 * @brief 2.2 上限为 3 时置顶 A 并连复制 B/C/D/C，同时验证搜索时新记录不改动选区稳定 ID
 */
QC_TEST(LimitEvictionSequenceAndStableSelectionDuringSearch) {
    SqliteStorage storage;
    storage.EnableMemoryFallback();

    const auto a = storage.UpsertText("alpha_A", 100, 3, kDefaultMaxCacheBytes);
    QC_ASSERT_TRUE(storage.SetPinned(a.clipId, true));
    const auto b = storage.UpsertText("beta_B", 200, 3, kDefaultMaxCacheBytes);
    const auto c1 = storage.UpsertText("match_C", 300, 3, kDefaultMaxCacheBytes);
    const auto d = storage.UpsertText("match_D", 400, 3, kDefaultMaxCacheBytes);
    const auto c2 = storage.UpsertText("match_C", 500, 3, kDefaultMaxCacheBytes);

    QC_ASSERT_FALSE(storage.GetById(b.clipId).has_value());
    QC_ASSERT_EQ(c1.clipId, c2.clipId);

    const auto list = storage.ListSummaries("", 10, 0);
    QC_ASSERT_EQ(static_cast<std::size_t>(3), list.size());
    QC_ASSERT_EQ(a.clipId, list[0].id);
    QC_ASSERT_EQ(c1.clipId, list[1].id);
    QC_ASSERT_EQ(d.clipId, list[2].id);

    // 模拟搜索 "match_" 并选中 D，随后外部新增不相关或匹配记录后按 ID 查找 D 仍能保持选中身份
    const auto beforeSearch = storage.ListSummaries("match_", 10, 0);
    QC_ASSERT_EQ(static_cast<std::size_t>(2), beforeSearch.size());
    const std::int64_t selectedId = d.clipId;

    storage.UpsertText("match_E", 600, 5, kDefaultMaxCacheBytes);
    const auto afterSearch = storage.ListSummaries("match_", 10, 0);
    bool stillPresent = false;
    for (const auto& item : afterSearch) {
        if (item.id == selectedId) {
            stillPresent = true;
            break;
        }
    }
    QC_ASSERT_TRUE(stillPresent);
}

/**
 * @brief 3.2 连续注入畸形文本、越界位图头、像素炸弹、目录后下一条正常捕获
 */
QC_TEST(MalformedDataFaultToleranceAndRecovery) {
    SqliteStorage storage;
    storage.EnableMemoryFallback();
    PrivacyPolicy policy;
    ClipboardPipeline pipeline(storage, policy);
    pipeline.Start();

    // 1. 无终止符 UTF-16
    pipeline.Enqueue(TextCaptureTask{{'A', 0, 'B', 0}, RawTextEncoding::Utf16, 0, 1, policy.CurrentEpoch(), 100});
    // 2. 孤立高代理项
    pipeline.Enqueue(TextCaptureTask{PackUtf16({0xD83D, u'\0'}), RawTextEncoding::Utf16, 0, 2, policy.CurrentEpoch(), 200});
    // 3. 截断越界位图头
    pipeline.EnqueueImage(ImageCaptureTask{std::vector<std::uint8_t>(24, 0xFF), ImagePayloadFormat::Dib, 3, policy.CurrentEpoch(), 300});
    // 4. 3200 万像素超限小 PNG 头
    std::vector<std::uint8_t> bombPng = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
        0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R',
        0x00, 0x00, 0x27, 0x10, 0x00, 0x00, 0x27, 0x10,
        8, 6, 0, 0, 0, 0, 0, 0, 0
    };
    pipeline.EnqueueImage(ImageCaptureTask{std::move(bombPng), ImagePayloadFormat::Png, 4, policy.CurrentEpoch(), 400});
    // 5. 紧跟一条合法文本，验证管线未受污染且可正常入库
    pipeline.Enqueue(TextCaptureTask{PackUtf16({u'R', u'E', u'C', u'O', u'V', u'E', u'R', u'\0'}), RawTextEncoding::Utf16, 0, 5, policy.CurrentEpoch(), 500});

    pipeline.WaitUntilIdle();
    pipeline.Stop();

    QC_ASSERT_EQ(static_cast<std::uint64_t>(1), storage.GetStats().totalCount);
    const auto list = storage.ListSummaries("", 10, 0);
    QC_ASSERT_EQ(std::string("RECOVER"), list[0].previewText);
}

/**
 * @brief 3.3 快捷键冲突检测与自动回退验证（使用独立测试热键避免干扰系统组合键）
 */
QC_TEST(HotkeyConflictDetectionAndFallback) {
    HWND blockerWnd = CreateWindowExW(0, L"STATIC", L"qc_hk_blocker", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND targetWnd = CreateWindowExW(0, L"STATIC", L"qc_hk_target", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    QC_ASSERT_TRUE(blockerWnd != nullptr && targetWnd != nullptr);

    // 先由 blockerWnd 抢占 Ctrl+Alt+Shift+Q，再令 HotkeyManager 注册它并回退到 Ctrl+Alt+Shift+K
    const bool blocked = (RegisterHotKey(blockerWnd, 9001, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'Q') != FALSE);
    if (blocked) {
        HotkeyManager mgr;
        const auto res = mgr.RegisterWithFallback(targetWnd, "Ctrl+Alt+Shift+Q", "Ctrl+Alt+Shift+K");
        QC_ASSERT_TRUE(res.registered);
        QC_ASSERT_TRUE(res.fellBackToSecondary);
        QC_ASSERT_EQ(std::string("Ctrl+Alt+Shift+K"), res.activeHotkey);
        mgr.Unregister();

        UnregisterHotKey(blockerWnd, 9001);

        // 释放冲突后再次注册首选热键应直接成功
        const auto resAfter = mgr.RegisterWithFallback(targetWnd, "Ctrl+Alt+Shift+Q", "Ctrl+Alt+Shift+K");
        QC_ASSERT_TRUE(resAfter.registered);
        QC_ASSERT_FALSE(resAfter.fellBackToSecondary);
        QC_ASSERT_EQ(std::string("Ctrl+Alt+Shift+Q"), resAfter.activeHotkey);
        mgr.Unregister();
    }

    DestroyWindow(targetWnd);
    DestroyWindow(blockerWnd);
}

/**
 * @brief 3.5 SQLite 跨连接写锁超时恢复、缓存改名后提交前崩溃孤儿清理
 */
QC_TEST(SqliteWriteLockTimeoutRecoveryAndCrashOrphanCleanup) {
    const auto root = MakeUniqueTempDir("qc_p5_lock_crash");
    const auto dbPath = root / "data" / "quickclip.db";

    SqliteStorage storage;
    storage.SetBusyTimeoutMs(120);
    storage.Open(dbPath);
    storage.UpsertText("initial_ok", 1000, 100, kDefaultMaxCacheBytes);

    // 1. 开启第二个原生 SQLite 连接持有 EXCLUSIVE 写锁，模拟数据库被外部锁死
    sqlite3* lockerDb = nullptr;
    QC_ASSERT_EQ(SQLITE_OK, sqlite3_open(dbPath.string().c_str(), &lockerDb));
    QC_ASSERT_EQ(SQLITE_OK, sqlite3_exec(lockerDb, "BEGIN EXCLUSIVE;", nullptr, nullptr, nullptr));

    // 在写锁期间通过 ClipboardPipeline 投递任务：记录错误但不崩溃，且不误销毁磁盘持久化连接
    PrivacyPolicy policy;
    ClipboardPipeline pipeline(storage, policy);
    pipeline.Start();
    pipeline.Enqueue(TextCaptureTask{PackUtf16({u'L', u'O', u'C', u'K', u'E', u'D', u'\0'}), RawTextEncoding::Utf16, 0, 1, policy.CurrentEpoch(), 2000});
    pipeline.WaitUntilIdle();

    QC_ASSERT_FALSE(storage.IsMemoryFallbackMode());
    QC_ASSERT_EQ(static_cast<std::uint64_t>(1), storage.GetStats().totalCount);

    // 释放外部写锁后，后续新任务自动恢复正常落盘
    QC_ASSERT_EQ(SQLITE_OK, sqlite3_exec(lockerDb, "ROLLBACK;", nullptr, nullptr, nullptr));
    sqlite3_close(lockerDb);

    pipeline.Enqueue(TextCaptureTask{PackUtf16({u'A', u'F', u'T', u'E', u'R', u'\0'}), RawTextEncoding::Utf16, 0, 2, policy.CurrentEpoch(), 3000});
    pipeline.WaitUntilIdle();
    pipeline.Stop();

    QC_ASSERT_EQ(static_cast<std::uint64_t>(2), storage.GetStats().totalCount);

    // 2. 模拟进程在缓存改名后、数据库 COMMIT 前崩溃：磁盘已有受管文件但库无记录
    const auto crashedImg = storage.CacheRoot() / "images" / "crashed_before_commit.png";
    const auto crashedFile = storage.CacheRoot() / "files" / "crashed_group_hex" / "0" / "half.bin";
    WriteFile(crashedImg, "ORPHAN_PNG_BYTES");
    WriteFile(crashedFile, "ORPHAN_FILE_BYTES");
    storage.Close();

    // 重启后不显示半条记录，且启动对账清理全部孤儿文件
    SqliteStorage restarted;
    restarted.Open(dbPath);
    QC_ASSERT_EQ(static_cast<std::uint64_t>(2), restarted.GetStats().totalCount);
    const std::uint64_t cleaned = restarted.ReconcileCache();
    QC_ASSERT_EQ(static_cast<std::uint64_t>(2), cleaned);
    QC_ASSERT_FALSE(std::filesystem::exists(crashedImg));
    QC_ASSERT_FALSE(std::filesystem::exists(crashedFile));
    restarted.Close();

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

/**
 * @brief 3.6 多实例启动冲突测试：仅允许一个实例持有互斥量，退出后可正常重启
 */
QC_TEST(SingleInstanceConflictAndCleanRestart) {
    const std::wstring testMutex = L"Local\\QuickClip_Phase5_TestMutex_" +
                                   std::to_wstring(GetCurrentProcessId());
    {
        SingleInstanceGuard firstInstance(testMutex.c_str());
        QC_ASSERT_THROWS(SingleInstanceGuard(testMutex.c_str()), AlreadyRunningException);
    }

    // 第一实例退出释放互斥量后，新实例应可正常启动
    SingleInstanceGuard restartedInstance(testMutex.c_str());
}

}  // namespace

int main() {
    return quickclip::test::RunAllTests();
}
