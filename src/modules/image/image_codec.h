/**
 * @file image_codec.h
 * @brief 图片剪贴板格式校验、无损像素解码、缩略图缩放与兼容位图生成模块
 * @details 负责：
 *          1. 先读头校验 PNG / DIBV5 / DIB 的体积、尺寸、像素总数、stride 与偏移边界；
 *          2. 原始载荷逐字节保留，不做有损压缩或降采样；
 *          3. 基于 WIC（PNG）与内置解析器（DIB/DIBV5）解码 RGBA32 像素供预览与校验；
 *          4. 提供等比缩略图生成与 PNG 回填时的兼容 CF_DIB 构造。
 * @author MumeTrace
 * @date 2026-12-09
 */

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/models.h"

namespace quickclip::modules::image {

/**
 * @brief 图片原始载荷存储格式
 */
enum class ImagePayloadFormat {
    /** 原生 PNG 编码字节流 */
    Png = 0,
    /** Win32 CF_DIBV5 原始位图载荷 */
    DibV5 = 1,
    /** Win32 CF_DIB 原始位图载荷 */
    Dib = 2
};

/**
 * @brief 将图片格式枚举转换为数据库存储字符串
 *
 * @param format 图片载荷格式
 * @return "png" / "dibv5" / "dib"
 */
const char* ImageFormatToString(ImagePayloadFormat format) noexcept;

/**
 * @brief 将数据库格式字符串解析为图片格式枚举
 *
 * @param formatStr 格式文本
 * @return 匹配时返回枚举值，否则返回空
 */
std::optional<ImagePayloadFormat> ImageFormatFromString(std::string_view formatStr) noexcept;

/**
 * @brief 图片头校验得到的元数据摘要
 */
struct ImageHeaderInfo {
    /** 图片宽度（像素） */
    std::uint32_t width = 0;
    /** 图片高度（像素） */
    std::uint32_t height = 0;
    /** 每像素位数（如 8 / 24 / 32） */
    std::uint16_t bitCount = 0;
    /** DIB 是否为顶行优先（biHeight < 0） */
    bool topDown = false;
    /** 是否携带 Alpha 透明通道 */
    bool hasAlpha = false;
};

/**
 * @brief 解码后的 RGBA32 像素图像（顶行优先，每像素 4 字节 R/G/B/A）
 */
struct DecodedRgbaImage {
    /** 图像宽度（像素） */
    std::uint32_t width = 0;
    /** 图像高度（像素） */
    std::uint32_t height = 0;
    /** 按行连续排列的 RGBA8888 像素数据（长度 = width * height * 4） */
    std::vector<std::uint8_t> rgba;
};

/**
 * @brief 图片头检查结果
 */
struct ImageInspectResult {
    /** 是否通过全部头与边界检查 */
    bool valid = false;
    /** 失败时的跳过原因码 */
    core::SkipReason skipReason = core::SkipReason::None;
    /** 解析出的头元数据 */
    ImageHeaderInfo header;
};

/**
 * @brief 图片完整校验与解码结果
 */
struct ImageDecodeResult {
    /** 是否校验并解码成功 */
    bool success = false;
    /** 失败时的跳过原因码 */
    core::SkipReason skipReason = core::SkipReason::None;
    /** 头元数据 */
    ImageHeaderInfo header;
    /** 解码后的 RGBA32 像素数据 */
    DecodedRgbaImage image;
};

/**
 * @brief 无损图片校验、解码与缩略图工具类
 */
class ImageCodec {
public:
    /**
     * @brief 仅读取图片头并校验体积、分辨率、像素总数上限与结构边界（不分配像素缓冲）
     *
     * @param rawBytes 原始图片或位图字节切片
     * @param format 载荷格式（PNG / DIBV5 / DIB）
     * @param maxBytes 允许的最大编码/位图字节数
     * @param maxPixels 允许的最大像素总数（width * height）
     * @return ImageInspectResult 头校验结果
     */
    static ImageInspectResult InspectHeader(std::span<const std::uint8_t> rawBytes,
                                            ImagePayloadFormat format,
                                            std::uint64_t maxBytes = core::kDefaultMaxImageBytes,
                                            std::uint64_t maxPixels = core::kDefaultMaxImagePixels);

    /**
     * @brief 完整校验图片并解码为顶行优先的 RGBA32 像素数据
     *
     * @param rawBytes 原始载荷字节切片
     * @param format 载荷格式
     * @param maxBytes 最大允许字节数
     * @param maxPixels 最大允许像素总数
     * @return ImageDecodeResult 校验与解码结果
     */
    static ImageDecodeResult ValidateAndDecode(std::span<const std::uint8_t> rawBytes,
                                               ImagePayloadFormat format,
                                               std::uint64_t maxBytes = core::kDefaultMaxImageBytes,
                                               std::uint64_t maxPixels = core::kDefaultMaxImagePixels);

    /**
     * @brief 从磁盘或内存原始载荷直接解码并按比例生成列表预览缩略图
     *
     * @param rawBytes 原始图片字节切片
     * @param format 载荷格式
     * @param maxThumbWidth 缩略图最大宽度（像素）
     * @param maxThumbHeight 缩略图最大高度（像素）
     * @param maxBytes 原图最大允许字节数
     * @param maxPixels 原图最大允许像素总数
     * @return std::optional<DecodedRgbaImage> 成功时返回缩略图 RGBA 数据
     */
    static std::optional<DecodedRgbaImage> DecodeThumbnail(
        std::span<const std::uint8_t> rawBytes,
        ImagePayloadFormat format,
        std::uint32_t maxThumbWidth,
        std::uint32_t maxThumbHeight,
        std::uint64_t maxBytes = core::kDefaultMaxImageBytes,
        std::uint64_t maxPixels = core::kDefaultMaxImagePixels);

    /**
     * @brief 将 RGBA32 图像等比缩放为不超过目标框的缩略图（不改变原图）
     *
     * @param source 原图 RGBA32 像素
     * @param maxWidth 目标最大宽度
     * @param maxHeight 目标最大高度
     * @return DecodedRgbaImage 缩放后的缩略图
     */
    static DecodedRgbaImage ResizeThumbnail(const DecodedRgbaImage& source,
                                            std::uint32_t maxWidth,
                                            std::uint32_t maxHeight);

    /**
     * @brief 从 RGBA32 图像构造兼容 Win32 CF_DIB 的 32bpp BITMAPINFOHEADER 位图载荷
     *
     * @param source 源 RGBA32 像素图像
     * @return std::optional<std::vector<std::uint8_t>> 成功时返回可直接写入 CF_DIB 的字节流
     */
    static std::optional<std::vector<std::uint8_t>> BuildCompatibleDib(const DecodedRgbaImage& source);

    /**
     * @brief 将 RGBA32 像素无损编码为标准 PNG 字节流（基于 WIC）
     *
     * @param source 源 RGBA32 像素图像
     * @return std::optional<std::vector<std::uint8_t>> 成功时返回 PNG 字节流
     */
    static std::optional<std::vector<std::uint8_t>> EncodeRgbaToPng(const DecodedRgbaImage& source);

    /**
     * @brief 生成界面展示用的图片标题（如 "图片 · 1920×1080 PNG"）
     *
     * @param header 图片头元数据
     * @param format 载荷格式
     * @return std::string 展示标题
     */
    static std::string BuildDisplayName(const ImageHeaderInfo& header, ImagePayloadFormat format);
};

}  // namespace quickclip::modules::image
