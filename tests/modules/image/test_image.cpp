/**
 * @file test_image.cpp
 * @brief 图片编解码、无损缓存、去重、孤儿对账、缓存缺失及前两阶段回归单元测试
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
#include "modules/image/image_codec.h"
#include "storage/sqlite_storage.h"
#include "test_framework.h"

namespace {

using namespace quickclip::clipboard;
using namespace quickclip::core;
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
 * @brief 构造 2x2 32bpp BITMAPV5HEADER（支持正序/倒序与独立 Alpha 通道）
 */
std::vector<std::uint8_t> Build2x2DibV5(bool topDown) {
    // 期望解码后的顶行优先 RGBA 像素：
    // (0,0)=半透明红(255,0,0,128), (1,0)=全透明绿(0,255,0,0)
    // (0,1)=不透明蓝(0,0,255,255), (1,1)=半透明白(200,150,100,64)
    const std::uint8_t row0[8] = {0, 0, 255, 128, 0, 255, 0, 0};          // BGRA
    const std::uint8_t row1[8] = {255, 0, 0, 255, 100, 150, 200, 64};     // BGRA

    BITMAPV5HEADER hdr{};
    hdr.bV5Size = sizeof(BITMAPV5HEADER);
    hdr.bV5Width = 2;
    hdr.bV5Height = topDown ? -2 : 2;
    hdr.bV5Planes = 1;
    hdr.bV5BitCount = 32;
    hdr.bV5Compression = BI_BITFIELDS;
    hdr.bV5RedMask = 0x00FF0000U;
    hdr.bV5GreenMask = 0x0000FF00U;
    hdr.bV5BlueMask = 0x000000FFU;
    hdr.bV5AlphaMask = 0xFF000000U;
    hdr.bV5SizeImage = 16;

    std::vector<std::uint8_t> bytes(sizeof(BITMAPV5HEADER) + 16U, 0);
    std::memcpy(bytes.data(), &hdr, sizeof(BITMAPV5HEADER));

    std::uint8_t* px = bytes.data() + sizeof(BITMAPV5HEADER);
    if (topDown) {
        std::memcpy(px + 0, row0, 8);
        std::memcpy(px + 8, row1, 8);
    } else {
        // 底行优先：先写底行 row1，再写顶行 row0
        std::memcpy(px + 0, row1, 8);
        std::memcpy(px + 8, row0, 8);
    }
    return bytes;
}

/**
 * @brief 构造 3x2 24bpp BITMAPINFOHEADER（验证 4 字节 stride 补齐）
 */
std::vector<std::uint8_t> Build3x2Dib24WithStridePadding() {
    // 宽度 3 * 3B = 9B，4 字节对齐 stride = 12B，2 行共 24B
    BITMAPINFOHEADER hdr{};
    hdr.biSize = sizeof(BITMAPINFOHEADER);
    hdr.biWidth = 3;
    hdr.biHeight = -2;  // 顶行优先
    hdr.biPlanes = 1;
    hdr.biBitCount = 24;
    hdr.biCompression = BI_RGB;
    hdr.biSizeImage = 24;

    std::vector<std::uint8_t> bytes(sizeof(BITMAPINFOHEADER) + 24U, 0);
    std::memcpy(bytes.data(), &hdr, sizeof(BITMAPINFOHEADER));

    std::uint8_t* row0 = bytes.data() + sizeof(BITMAPINFOHEADER);
    // 第 0 行 3 个像素 BGR：(10,20,30), (40,50,60), (70,80,90) + 3 字节对齐填充
    const std::uint8_t r0[9] = {30, 20, 10, 60, 50, 40, 90, 80, 70};
    std::memcpy(row0, r0, 9);

    std::uint8_t* row1 = row0 + 12;
    const std::uint8_t r1[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    std::memcpy(row1, r1, 9);
    return bytes;
}

/**
 * @brief 构造伪造超大分辨率（10000x10000）的 33 字节小压缩 PNG 头
 */
std::vector<std::uint8_t> BuildOversizedResolutionPngHeader(std::uint32_t width, std::uint32_t height) {
    std::vector<std::uint8_t> png = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,  // PNG 签名
        0x00, 0x00, 0x00, 0x0D,                          // IHDR 长度 = 13
        'I',  'H',  'D',  'R',                           // IHDR 类型
        static_cast<std::uint8_t>((width >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((width >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((width >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(width & 0xFFU),
        static_cast<std::uint8_t>((height >> 24U) & 0xFFU),
        static_cast<std::uint8_t>((height >> 16U) & 0xFFU),
        static_cast<std::uint8_t>((height >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(height & 0xFFU),
        8,  // bit depth
        6,  // RGBA
        0, 0, 0,
        0, 0, 0, 0  // 占位 CRC
    };
    return png;
}

/**
 * @brief 验证透明 32bpp DIBV5 的正序/倒序解码像素与 Alpha 通道完全一致
 */
QC_TEST(DibV5TransparencyAndTopDownBottomUpPixels) {
    const auto topDownBytes = Build2x2DibV5(true);
    const auto bottomUpBytes = Build2x2DibV5(false);

    const auto decTop = ImageCodec::ValidateAndDecode(topDownBytes, ImagePayloadFormat::DibV5);
    const auto decBot = ImageCodec::ValidateAndDecode(bottomUpBytes, ImagePayloadFormat::DibV5);

    QC_ASSERT_TRUE(decTop.success);
    QC_ASSERT_TRUE(decBot.success);
    QC_ASSERT_TRUE(decTop.header.topDown);
    QC_ASSERT_FALSE(decBot.header.topDown);
    QC_ASSERT_TRUE(decTop.header.hasAlpha);
    QC_ASSERT_EQ(2U, decTop.image.width);
    QC_ASSERT_EQ(2U, decTop.image.height);

    // 两种存储行序解码后应得到完全相同的顶行优先 RGBA 像素与 Alpha 值
    QC_ASSERT_EQ(decTop.image.rgba, decBot.image.rgba);

    // 核对 4 个像素的 RGBA 与透明度
    const auto& px = decTop.image.rgba;
    // (0,0) = (255, 0, 0, 128)
    QC_ASSERT_EQ(255U, static_cast<unsigned>(px[0]));
    QC_ASSERT_EQ(0U, static_cast<unsigned>(px[1]));
    QC_ASSERT_EQ(0U, static_cast<unsigned>(px[2]));
    QC_ASSERT_EQ(128U, static_cast<unsigned>(px[3]));
    // (1,0) = (0, 255, 0, 0) 全透明
    QC_ASSERT_EQ(0U, static_cast<unsigned>(px[4]));
    QC_ASSERT_EQ(255U, static_cast<unsigned>(px[5]));
    QC_ASSERT_EQ(0U, static_cast<unsigned>(px[6]));
    QC_ASSERT_EQ(0U, static_cast<unsigned>(px[7]));
    // (0,1) = (0, 0, 255, 255)
    QC_ASSERT_EQ(0U, static_cast<unsigned>(px[8]));
    QC_ASSERT_EQ(0U, static_cast<unsigned>(px[9]));
    QC_ASSERT_EQ(255U, static_cast<unsigned>(px[10]));
    QC_ASSERT_EQ(255U, static_cast<unsigned>(px[11]));
    // (1,1) = (200, 150, 100, 64)
    QC_ASSERT_EQ(200U, static_cast<unsigned>(px[12]));
    QC_ASSERT_EQ(150U, static_cast<unsigned>(px[13]));
    QC_ASSERT_EQ(100U, static_cast<unsigned>(px[14]));
    QC_ASSERT_EQ(64U, static_cast<unsigned>(px[15]));
}

/**
 * @brief 回归验证 Windows 合成 CF_DIBV5（124B 头 + BI_BITFIELDS + aMask=0 + 额外 12B 重复 RGB 掩码）
 *        解码像素不发生 3 像素偏移、Alpha 正确置 255，且回写用 PNG 与 24bpp CF_DIB 往返像素无损
 */
QC_TEST(WindowsSynthesizedDibV5WithExtra12ByteMasksAndPngWriteback) {
    BITMAPV5HEADER hdr{};
    hdr.bV5Size = sizeof(BITMAPV5HEADER);  // 124
    hdr.bV5Width = 2;
    hdr.bV5Height = 2;  // 底行优先
    hdr.bV5Planes = 1;
    hdr.bV5BitCount = 32;
    hdr.bV5Compression = BI_BITFIELDS;
    hdr.bV5RedMask = 0x00FF0000U;
    hdr.bV5GreenMask = 0x0000FF00U;
    hdr.bV5BlueMask = 0x000000FFU;
    hdr.bV5AlphaMask = 0x00000000U;  // Windows 合成截图常见情况：Alpha 掩码为 0
    hdr.bV5SizeImage = 16;

    // 布局：124B BITMAPV5HEADER + 12B 重复 RGB 掩码 + 16B 像素（2x2 BGRA，底行优先）
    std::vector<std::uint8_t> raw(sizeof(BITMAPV5HEADER) + 12U + 16U, 0);
    std::memcpy(raw.data(), &hdr, sizeof(BITMAPV5HEADER));

    const std::uint32_t dupMasks[3] = {0x00FF0000U, 0x0000FF00U, 0x000000FFU};
    std::memcpy(raw.data() + sizeof(BITMAPV5HEADER), dupMasks, sizeof(dupMasks));

    // 底行 (y=1): (11,22,33), (44,55,66)；顶行 (y=0): (101,102,103), (201,202,203)，故意将源 Alpha 字节设为 0
    const std::uint8_t bottomRowBgra[8] = {33, 22, 11, 0, 66, 55, 44, 0};
    const std::uint8_t topRowBgra[8] = {103, 102, 101, 0, 203, 202, 201, 0};
    std::uint8_t* px = raw.data() + sizeof(BITMAPV5HEADER) + 12U;
    std::memcpy(px + 0, bottomRowBgra, 8);
    std::memcpy(px + 8, topRowBgra, 8);

    // 1. 读头检查
    const auto inspect = ImageCodec::InspectHeader(raw, ImagePayloadFormat::DibV5);
    QC_ASSERT_TRUE(inspect.valid);
    QC_ASSERT_EQ(2U, inspect.header.width);
    QC_ASSERT_EQ(2U, inspect.header.height);
    QC_ASSERT_FALSE(inspect.header.hasAlpha);

    // 2. 解码必须准确跳过 12B 掩码，从偏移 136 读取像素，且不透明像素 Alpha 为 255
    const auto decoded = ImageCodec::ValidateAndDecode(raw, ImagePayloadFormat::DibV5);
    QC_ASSERT_TRUE(decoded.success);
    QC_ASSERT_EQ(static_cast<std::size_t>(16), decoded.image.rgba.size());

    // 顶行 (0,0) = (101,102,103,255), (1,0) = (201,202,203,255)
    QC_ASSERT_EQ(101U, static_cast<unsigned>(decoded.image.rgba[0]));
    QC_ASSERT_EQ(102U, static_cast<unsigned>(decoded.image.rgba[1]));
    QC_ASSERT_EQ(103U, static_cast<unsigned>(decoded.image.rgba[2]));
    QC_ASSERT_EQ(255U, static_cast<unsigned>(decoded.image.rgba[3]));
    QC_ASSERT_EQ(201U, static_cast<unsigned>(decoded.image.rgba[4]));
    QC_ASSERT_EQ(202U, static_cast<unsigned>(decoded.image.rgba[5]));
    QC_ASSERT_EQ(203U, static_cast<unsigned>(decoded.image.rgba[6]));
    QC_ASSERT_EQ(255U, static_cast<unsigned>(decoded.image.rgba[7]));
    // 底行 (0,1) = (11,22,33,255), (1,1) = (44,55,66,255)
    QC_ASSERT_EQ(11U, static_cast<unsigned>(decoded.image.rgba[8]));
    QC_ASSERT_EQ(22U, static_cast<unsigned>(decoded.image.rgba[9]));
    QC_ASSERT_EQ(33U, static_cast<unsigned>(decoded.image.rgba[10]));
    QC_ASSERT_EQ(255U, static_cast<unsigned>(decoded.image.rgba[11]));
    QC_ASSERT_EQ(44U, static_cast<unsigned>(decoded.image.rgba[12]));
    QC_ASSERT_EQ(55U, static_cast<unsigned>(decoded.image.rgba[13]));
    QC_ASSERT_EQ(66U, static_cast<unsigned>(decoded.image.rgba[14]));
    QC_ASSERT_EQ(255U, static_cast<unsigned>(decoded.image.rgba[15]));

    // 3. 回写链路：转 PNG 与兼容 24bpp CF_DIB 后再解码，像素与不透明度均保持无损一致
    const auto pngOpt = ImageCodec::EncodeRgbaToPng(decoded.image);
    QC_ASSERT_TRUE(pngOpt.has_value());
    const auto decPng = ImageCodec::ValidateAndDecode(*pngOpt, ImagePayloadFormat::Png);
    QC_ASSERT_TRUE(decPng.success);
    QC_ASSERT_EQ(decoded.image.rgba, decPng.image.rgba);

    const auto compatDibOpt = ImageCodec::BuildCompatibleDib(decoded.image);
    QC_ASSERT_TRUE(compatDibOpt.has_value());
    const auto compatInspect = ImageCodec::InspectHeader(*compatDibOpt, ImagePayloadFormat::Dib);
    QC_ASSERT_TRUE(compatInspect.valid);
    QC_ASSERT_EQ(24U, compatInspect.header.bitCount);
    const auto decCompat = ImageCodec::ValidateAndDecode(*compatDibOpt, ImagePayloadFormat::Dib);
    QC_ASSERT_TRUE(decCompat.success);
    QC_ASSERT_EQ(decoded.image.rgba, decCompat.image.rgba);
}

/**
 * @brief 验证 24bpp stride 对齐解码、无损 PNG 编解码往返、兼容 DIB 构造与等比缩略图
 */
QC_TEST(StridePaddingPngRoundTripCompatDibAndThumbnail) {
    // 1. 24bpp 4 字节 stride 补齐校验
    const auto dib24 = Build3x2Dib24WithStridePadding();
    const auto dec24 = ImageCodec::ValidateAndDecode(dib24, ImagePayloadFormat::Dib);
    QC_ASSERT_TRUE(dec24.success);
    QC_ASSERT_EQ(3U, dec24.image.width);
    QC_ASSERT_EQ(2U, dec24.image.height);
    // 第 0 行第 0 个像素应为 RGB(10, 20, 30, 255)
    QC_ASSERT_EQ(10U, static_cast<unsigned>(dec24.image.rgba[0]));
    QC_ASSERT_EQ(20U, static_cast<unsigned>(dec24.image.rgba[1]));
    QC_ASSERT_EQ(30U, static_cast<unsigned>(dec24.image.rgba[2]));
    QC_ASSERT_EQ(255U, static_cast<unsigned>(dec24.image.rgba[3]));
    // 第 1 行第 2 个像素应为 RGB(9, 8, 7, 255)
    const std::size_t idx = (1U * 3U + 2U) * 4U;
    QC_ASSERT_EQ(9U, static_cast<unsigned>(dec24.image.rgba[idx + 0]));
    QC_ASSERT_EQ(8U, static_cast<unsigned>(dec24.image.rgba[idx + 1]));
    QC_ASSERT_EQ(7U, static_cast<unsigned>(dec24.image.rgba[idx + 2]));

    // 2. 透明 PNG 编码 -> 解码无损比对像素与 Alpha
    DecodedRgbaImage src;
    src.width = 16;
    src.height = 8;
    src.rgba.resize(16U * 8U * 4U);
    for (std::uint32_t y = 0; y < src.height; ++y) {
        for (std::uint32_t x = 0; x < src.width; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * src.width + x) * 4U;
            src.rgba[off + 0] = static_cast<std::uint8_t>(x * 15U);
            src.rgba[off + 1] = static_cast<std::uint8_t>(y * 30U);
            src.rgba[off + 2] = 180U;
            src.rgba[off + 3] = (x % 2U == 0U) ? 255U : 120U;
        }
    }

    const auto pngOpt = ImageCodec::EncodeRgbaToPng(src);
    QC_ASSERT_TRUE(pngOpt.has_value());

    const auto decPng = ImageCodec::ValidateAndDecode(*pngOpt, ImagePayloadFormat::Png);
    QC_ASSERT_TRUE(decPng.success);
    QC_ASSERT_EQ(src.width, decPng.image.width);
    QC_ASSERT_EQ(src.height, decPng.image.height);
    QC_ASSERT_EQ(src.rgba, decPng.image.rgba);

    // 3. 兼容 CF_DIB 构造再解码后像素一致
    const auto compatDibOpt = ImageCodec::BuildCompatibleDib(decPng.image);
    QC_ASSERT_TRUE(compatDibOpt.has_value());
    const auto decCompat = ImageCodec::ValidateAndDecode(*compatDibOpt, ImagePayloadFormat::Dib);
    QC_ASSERT_TRUE(decCompat.success);
    QC_ASSERT_EQ(src.rgba, decCompat.image.rgba);

    // 4. 缩略图等比缩放不越界
    const auto thumb = ImageCodec::ResizeThumbnail(decPng.image, 8, 8);
    QC_ASSERT_EQ(8U, thumb.width);
    QC_ASSERT_EQ(4U, thumb.height);
}

/**
 * @brief 验证截断位图、超大尺寸小压缩 PNG（超过 3200 万像素）在读头阶段即被拦截
 */
QC_TEST(TruncatedDibAndOversizedPixelBombRejectedBeforeAllocation) {
    // 1. 截断的 DIBV5（缺少像素尾部字节）
    auto truncated = Build2x2DibV5(true);
    truncated.resize(truncated.size() - 5U);
    const auto truncRes = ImageCodec::ValidateAndDecode(truncated, ImagePayloadFormat::DibV5);
    QC_ASSERT_FALSE(truncRes.success);
    QC_ASSERT_EQ(SkipReason::InvalidEncoding, truncRes.skipReason);

    // 2. 只有 20 字节的畸形位图头
    const std::vector<std::uint8_t> shortHeader(20, 0);
    const auto shortRes = ImageCodec::InspectHeader(shortHeader, ImagePayloadFormat::Dib);
    QC_ASSERT_FALSE(shortRes.valid);
    QC_ASSERT_EQ(SkipReason::InvalidEncoding, shortRes.skipReason);

    // 3. 33 字节小压缩图声明 10000x10000（1 亿像素 > 3200 万像素上限）
    const auto bombPng = BuildOversizedResolutionPngHeader(10000U, 10000U);
    const auto bombInspect = ImageCodec::InspectHeader(bombPng, ImagePayloadFormat::Png);
    QC_ASSERT_FALSE(bombInspect.valid);
    QC_ASSERT_EQ(SkipReason::SizeLimitExceeded, bombInspect.skipReason);

    // ValidateAndDecode 也应立即在读头拦截，不进入 WIC 解码分配内存
    const auto bombDecode = ImageCodec::ValidateAndDecode(bombPng, ImagePayloadFormat::Png);
    QC_ASSERT_FALSE(bombDecode.success);
    QC_ASSERT_EQ(SkipReason::SizeLimitExceeded, bombDecode.skipReason);

    // 4. 乘法溢出极端尺寸（100000 x 100000）
    const auto overflowPng = BuildOversizedResolutionPngHeader(100000U, 100000U);
    const auto ovRes = ImageCodec::InspectHeader(overflowPng, ImagePayloadFormat::Png);
    QC_ASSERT_FALSE(ovRes.valid);
    QC_ASSERT_EQ(SkipReason::SizeLimitExceeded, ovRes.skipReason);
}

/**
 * @brief 验证图片原子落盘、重启持久化、哈希去重保置顶、孤儿对账与缓存缺失容错
 */
QC_TEST(ImageStorageDedupPersistenceReconcileAndMissingCacheHandling) {
    const auto dir = MakeUniqueTempDir("qc_img_storage");
    const auto dbPath = dir / "quickclip.db";

    DecodedRgbaImage img1{4, 4, std::vector<std::uint8_t>(4 * 4 * 4, 0xAB)};
    const auto png1Opt = ImageCodec::EncodeRgbaToPng(img1);
    QC_ASSERT_TRUE(png1Opt.has_value());

    const auto dib2 = Build2x2DibV5(true);

    std::int64_t pngClipId = 0;
    std::string pngRelpath;
    std::string dibRelpath;

    {
        SqliteStorage storage;
        storage.Open(dbPath);

        // 1. 插入原图 PNG 并置顶，再次插入相同原图命中去重且保留置顶、不增文件
        const auto r1 = storage.UpsertImage(*png1Opt, "png", "图片 · 4×4 PNG", 1000, 10, kDefaultMaxCacheBytes);
        QC_ASSERT_EQ(UpsertStatus::Inserted, r1.status);
        pngClipId = r1.clipId;
        QC_ASSERT_TRUE(storage.SetPinned(pngClipId, true));

        const auto r1Dup = storage.UpsertImage(*png1Opt, "png", "图片 · 4×4 PNG", 2000, 10, kDefaultMaxCacheBytes);
        QC_ASSERT_EQ(UpsertStatus::UpdatedDuplicate, r1Dup.status);
        QC_ASSERT_EQ(pngClipId, r1Dup.clipId);

        const auto loadedPng = storage.GetById(pngClipId);
        QC_ASSERT_TRUE(loadedPng.has_value());
        QC_ASSERT_TRUE(loadedPng->pinned);
        QC_ASSERT_EQ(static_cast<std::int64_t>(2000), loadedPng->lastMs);
        QC_ASSERT_EQ(static_cast<std::size_t>(1), loadedPng->assets.size());
        pngRelpath = loadedPng->assets[0].relpath;

        // 逐字节比对落盘后的原编码字节
        const auto diskPng = storage.ReadAssetBytes(pngRelpath);
        QC_ASSERT_EQ(*png1Opt, diskPng);

        // 2. 插入 DIBV5
        const auto r2 = storage.UpsertImage(dib2, "dibv5", "图片 · 2×2 DIBV5", 3000, 10, kDefaultMaxCacheBytes);
        QC_ASSERT_EQ(UpsertStatus::Inserted, r2.status);
        const auto loadedDib = storage.GetById(r2.clipId);
        QC_ASSERT_TRUE(loadedDib.has_value());
        dibRelpath = loadedDib->assets[0].relpath;

        // 3. 人为在受管 images 目录放入孤儿文件与 .tmp 文件，验证启动对账只清孤儿
        const auto orphanFile = storage.CacheRoot() / "images" / "orphan_unreferenced.png";
        const auto orphanTmp = storage.CacheRoot() / "images" / "stale_write.tmp";
        {
            std::ofstream ofs1(orphanFile, std::ios::binary);
            ofs1 << "orphan";
            std::ofstream ofs2(orphanTmp, std::ios::binary);
            ofs2 << "tmp";
        }

        const std::uint64_t cleaned = storage.ReconcileCache();
        QC_ASSERT_EQ(static_cast<std::uint64_t>(2), cleaned);
        QC_ASSERT_FALSE(std::filesystem::exists(orphanFile));
        QC_ASSERT_FALSE(std::filesystem::exists(orphanTmp));
        QC_ASSERT_TRUE(storage.AssetExists(pngRelpath));
        QC_ASSERT_TRUE(storage.AssetExists(dibRelpath));
    }

    // 4. 模拟重启后验证原图依然完整可读，并测试外部删缓存后的容错与清理
    {
        SqliteStorage reopened;
        reopened.Open(dbPath);

        const auto diskPngAfterRestart = reopened.ReadAssetBytes(pngRelpath);
        QC_ASSERT_EQ(*png1Opt, diskPngAfterRestart);

        // 外部删除 DIB 缓存文件，列表不阻断且标出 assetMissing，读取抛 CacheFileMissingException
        const auto dibFullPath = reopened.CacheRoot() / dibRelpath;
        std::filesystem::remove(dibFullPath);

        QC_ASSERT_THROWS(reopened.ReadAssetBytes(dibRelpath), CacheFileMissingException);

        const auto list = reopened.ListSummaries("", 10, 0, ClipKind::Image);
        QC_ASSERT_EQ(static_cast<std::size_t>(2), list.size());
        // 置顶 PNG 排第 0 位且完好，DIB 排第 1 位且标记 assetMissing
        QC_ASSERT_FALSE(list[0].assetMissing);
        QC_ASSERT_TRUE(list[1].assetMissing);

        // 删除失效记录后仍可继续正常使用
        QC_ASSERT_TRUE(reopened.DeleteById(list[1].id));
        QC_ASSERT_EQ(static_cast<std::uint64_t>(1), reopened.GetStats().totalCount);

        // 删除置顶 PNG 记录后，对应磁盘缓存文件应被同步回收
        const auto pngFullPath = reopened.CacheRoot() / pngRelpath;
        QC_ASSERT_TRUE(reopened.DeleteById(pngClipId));
        QC_ASSERT_FALSE(std::filesystem::exists(pngFullPath));
    }

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

/**
 * @brief 第一、二阶段回归验证：文本与图片交替捕获、分类筛选及隐私标记统一拦截
 */
QC_TEST(Phase1And2RegressionMixedTextImageAndPrivacyBlocking) {
    SqliteStorage storage;
    storage.EnableMemoryFallback();
    PrivacyPolicy policy;
    ClipboardPipeline pipeline(storage, policy);
    pipeline.Start();

    // 1. 隐私标记同时屏蔽 PNG、位图和文本载荷
    CapturePolicyContext excludedCtx;
    excludedCtx.markers.hasIncludeHistoryFlag = true;
    excludedCtx.markers.includeHistoryValue = 0;
    excludedCtx.ownerProcessName = "SnippingTool.exe";
    QC_ASSERT_EQ(SkipReason::SystemExcludeHistory, policy.Evaluate(excludedCtx));

    // 2. 交替投递文本 -> 图片 -> 文本，检查排序与分类筛选
    const std::vector<char16_t> t1Units = {u'T', u'1', u'\0'};
    TextCaptureTask textTask1;
    textTask1.rawBytes.resize(t1Units.size() * sizeof(char16_t));
    std::memcpy(textTask1.rawBytes.data(), t1Units.data(), textTask1.rawBytes.size());
    textTask1.encoding = RawTextEncoding::Utf16;
    textTask1.sequenceNumber = 10;
    textTask1.policyEpoch = policy.CurrentEpoch();
    textTask1.capturedMs = 1000;
    QC_ASSERT_TRUE(pipeline.Enqueue(std::move(textTask1)));

    ImageCaptureTask imgTask;
    imgTask.rawBytes = Build2x2DibV5(true);
    imgTask.format = ImagePayloadFormat::DibV5;
    imgTask.sequenceNumber = 11;
    imgTask.policyEpoch = policy.CurrentEpoch();
    imgTask.capturedMs = 2000;
    QC_ASSERT_TRUE(pipeline.EnqueueImage(std::move(imgTask)));

    const std::vector<char16_t> t2Units = {u'T', u'2', u'\0'};
    TextCaptureTask textTask2;
    textTask2.rawBytes.resize(t2Units.size() * sizeof(char16_t));
    std::memcpy(textTask2.rawBytes.data(), t2Units.data(), textTask2.rawBytes.size());
    textTask2.encoding = RawTextEncoding::Utf16;
    textTask2.sequenceNumber = 12;
    textTask2.policyEpoch = policy.CurrentEpoch();
    textTask2.capturedMs = 3000;
    QC_ASSERT_TRUE(pipeline.Enqueue(std::move(textTask2)));

    pipeline.WaitUntilIdle();
    pipeline.Stop();

    const auto allItems = storage.ListSummaries("", 10, 0, std::nullopt);
    QC_ASSERT_EQ(static_cast<std::size_t>(3), allItems.size());
    QC_ASSERT_EQ(ClipKind::Text, allItems[0].kind);
    QC_ASSERT_EQ(ClipKind::Image, allItems[1].kind);
    QC_ASSERT_EQ(ClipKind::Text, allItems[2].kind);

    QC_ASSERT_EQ(static_cast<std::size_t>(2), storage.ListSummaries("", 10, 0, ClipKind::Text).size());
    QC_ASSERT_EQ(static_cast<std::size_t>(1), storage.ListSummaries("", 10, 0, ClipKind::Image).size());
}

}  // namespace

int main() {
    return quickclip::test::RunAllTests();
}
