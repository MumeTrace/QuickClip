/**
 * @file image_codec.cpp
 * @brief 图片剪贴板格式校验、无损像素解码、缩略图缩放与兼容位图生成实现
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "modules/image/image_codec.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>
#endif

namespace quickclip::modules::image {

namespace {

/** PNG 8 字节文件头签名 */
constexpr std::uint8_t kPngSignature[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};

/** DIB 压缩方式常量 */
constexpr std::uint32_t kDibBiRgb = 0;
constexpr std::uint32_t kDibBiBitfields = 3;

/**
 * @brief 以大端序读取 32 位无符号整数
 */
std::uint32_t ReadBeU32(const std::uint8_t* ptr) noexcept {
    return (static_cast<std::uint32_t>(ptr[0]) << 24U) |
           (static_cast<std::uint32_t>(ptr[1]) << 16U) |
           (static_cast<std::uint32_t>(ptr[2]) << 8U) |
           static_cast<std::uint32_t>(ptr[3]);
}

/**
 * @brief 以小端序读取 16 位无符号整数
 */
std::uint16_t ReadLeU16(const std::uint8_t* ptr) noexcept {
    return static_cast<std::uint16_t>(ptr[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(ptr[1]) << 8U);
}

/**
 * @brief 以小端序读取 32 位无符号整数
 */
std::uint32_t ReadLeU32(const std::uint8_t* ptr) noexcept {
    return static_cast<std::uint32_t>(ptr[0]) |
           (static_cast<std::uint32_t>(ptr[1]) << 8U) |
           (static_cast<std::uint32_t>(ptr[2]) << 16U) |
           (static_cast<std::uint32_t>(ptr[3]) << 24U);
}

/**
 * @brief 以小端序读取 32 位有符号整数
 */
std::int32_t ReadLeI32(const std::uint8_t* ptr) noexcept {
    const std::uint32_t raw = ReadLeU32(ptr);
    std::int32_t value = 0;
    std::memcpy(&value, &raw, sizeof(value));
    return value;
}

/**
 * @brief 按掩码从像素整数中提取通道值并线性映射到 0..255
 */
std::uint8_t ExtractMaskedChannel(std::uint32_t pixel, std::uint32_t mask) noexcept {
    if (mask == 0) {
        return 0;
    }
    const int shift = std::countr_zero(mask);
    const std::uint32_t maxVal = mask >> shift;
    if (maxVal == 0) {
        return 0;
    }
    const std::uint32_t raw = (pixel & mask) >> shift;
    if (maxVal == 255U) {
        return static_cast<std::uint8_t>(raw);
    }
    return static_cast<std::uint8_t>((raw * 255U + maxVal / 2U) / maxVal);
}

/**
 * @brief 解析后的 DIB 布局信息，供头校验与像素解码复用
 */
struct DibLayout {
    ImageHeaderInfo header;
    std::uint32_t headerSize = 0;
    std::uint32_t compression = 0;
    std::size_t paletteOffset = 0;
    std::uint32_t paletteEntries = 0;
    std::size_t pixelOffset = 0;
    std::uint64_t rowStride = 0;
    std::uint64_t pixelBytes = 0;
    std::uint32_t redMask = 0;
    std::uint32_t greenMask = 0;
    std::uint32_t blueMask = 0;
    std::uint32_t alphaMask = 0;
};

/**
 * @brief 解析并校验 DIB / DIBV5 头、掩码、调色板偏移、stride 与缓冲区总长
 */
bool ParseAndValidateDibLayout(std::span<const std::uint8_t> rawBytes,
                               std::uint64_t maxBytes,
                               std::uint64_t maxPixels,
                               DibLayout& outLayout,
                               core::SkipReason& outSkipReason) noexcept {
    outLayout = DibLayout{};
    outSkipReason = core::SkipReason::None;

    if (rawBytes.empty()) {
        outSkipReason = core::SkipReason::EmptyPayload;
        return false;
    }
    if (static_cast<std::uint64_t>(rawBytes.size()) > maxBytes) {
        outSkipReason = core::SkipReason::SizeLimitExceeded;
        return false;
    }
    if (rawBytes.size() < 40U) {
        outSkipReason = core::SkipReason::InvalidEncoding;
        return false;
    }

    const std::uint8_t* p = rawBytes.data();
    const std::uint32_t biSize = ReadLeU32(p + 0);
    const std::int32_t biWidth = ReadLeI32(p + 4);
    const std::int32_t biHeight = ReadLeI32(p + 8);
    const std::uint16_t biPlanes = ReadLeU16(p + 12);
    const std::uint16_t biBitCount = ReadLeU16(p + 14);
    const std::uint32_t biCompression = ReadLeU32(p + 16);
    const std::uint32_t biClrUsed = ReadLeU32(p + 32);

    // 头大小至少为 BITMAPINFOHEADER（40 字节）且不能超过缓冲区总长度
    if (biSize < 40U || biSize > rawBytes.size() || biPlanes != 1U) {
        outSkipReason = core::SkipReason::InvalidEncoding;
        return false;
    }

    // 宽高不可为 0，且 biHeight == INT32_MIN 无法安全取绝对值
    if (biWidth <= 0 || biHeight == 0 || biHeight == std::numeric_limits<std::int32_t>::min()) {
        outSkipReason = core::SkipReason::InvalidEncoding;
        return false;
    }

    const std::uint32_t width = static_cast<std::uint32_t>(biWidth);
    const bool topDown = (biHeight < 0);
    const std::uint32_t height = static_cast<std::uint32_t>(topDown ? -biHeight : biHeight);

    // 像素总数上限检查（用除法避免 width * height 溢出）
    if (maxPixels == 0 || static_cast<std::uint64_t>(width) > maxPixels / static_cast<std::uint64_t>(height)) {
        outSkipReason = core::SkipReason::SizeLimitExceeded;
        return false;
    }

    const bool supportedBpp =
        (biBitCount == 1U || biBitCount == 4U || biBitCount == 8U ||
         biBitCount == 16U || biBitCount == 24U || biBitCount == 32U);
    if (!supportedBpp) {
        outSkipReason = core::SkipReason::InvalidEncoding;
        return false;
    }

    if (biCompression != kDibBiRgb && biCompression != kDibBiBitfields) {
        outSkipReason = core::SkipReason::UnsupportedFormat;
        return false;
    }
    if (biCompression == kDibBiBitfields && biBitCount != 16U && biBitCount != 32U) {
        outSkipReason = core::SkipReason::InvalidEncoding;
        return false;
    }

    // 计算掩码与调色板在缓冲区中的位置
    std::size_t cursor = biSize;
    std::uint32_t rMask = 0;
    std::uint32_t gMask = 0;
    std::uint32_t bMask = 0;
    std::uint32_t aMask = 0;

    if (biSize >= 56U) {
        // BITMAPV3/V4/V5 头内嵌 RGBA 通道掩码
        rMask = ReadLeU32(p + 40);
        gMask = ReadLeU32(p + 44);
        bMask = ReadLeU32(p + 48);
        aMask = ReadLeU32(p + 52);
    } else if (biCompression == kDibBiBitfields) {
        // 经典 40 字节 BITMAPINFOHEADER 在 BI_BITFIELDS 下紧跟 3 个 4 字节掩码
        if (cursor + 12U > rawBytes.size()) {
            outSkipReason = core::SkipReason::InvalidEncoding;
            return false;
        }
        rMask = ReadLeU32(p + cursor);
        gMask = ReadLeU32(p + cursor + 4);
        bMask = ReadLeU32(p + cursor + 8);
        cursor += 12U;
    }

    // 调色板条数校验（1/4/8bpp 需要调色板，高位深可携带可选颜色表）
    std::uint32_t paletteEntries = 0;
    if (biBitCount <= 8U) {
        const std::uint32_t maxPalette = 1U << biBitCount;
        paletteEntries = (biClrUsed == 0U) ? maxPalette : biClrUsed;
        if (paletteEntries > maxPalette) {
            outSkipReason = core::SkipReason::InvalidEncoding;
            return false;
        }
    } else if (biClrUsed > 0U) {
        // 防止恶意超大 biClrUsed 造成整数溢出
        if (biClrUsed > 256U) {
            outSkipReason = core::SkipReason::InvalidEncoding;
            return false;
        }
        paletteEntries = biClrUsed;
    }

    const std::size_t paletteOffset = cursor;
    const std::uint64_t paletteBytes = static_cast<std::uint64_t>(paletteEntries) * 4ULL;
    if (paletteBytes > rawBytes.size() - cursor) {
        outSkipReason = core::SkipReason::InvalidEncoding;
        return false;
    }
    cursor += static_cast<std::size_t>(paletteBytes);

    // 计算 4 字节对齐行步长与像素数据总大小，并核对缓冲区未截断
    const std::uint64_t bitsPerRow = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(biBitCount);
    const std::uint64_t rowStride = ((bitsPerRow + 31ULL) / 32ULL) * 4ULL;
    if (rowStride > (std::numeric_limits<std::uint64_t>::max)() / static_cast<std::uint64_t>(height)) {
        outSkipReason = core::SkipReason::SizeLimitExceeded;
        return false;
    }
    const std::uint64_t pixelBytes = rowStride * static_cast<std::uint64_t>(height);

    // Windows 合成 CF_DIBV5（BI_BITFIELDS）时会在 124 字节头后额外附带 12 字节重复 RGB 掩码，需跳过定位真实像素起点
    if (biSize >= 56U && biCompression == kDibBiBitfields && paletteEntries == 0U &&
        rawBytes.size() >= cursor + 12U &&
        static_cast<std::uint64_t>(rawBytes.size() - cursor - 12U) >= pixelBytes) {
        const std::uint32_t dupR = ReadLeU32(p + cursor);
        const std::uint32_t dupG = ReadLeU32(p + cursor + 4);
        const std::uint32_t dupB = ReadLeU32(p + cursor + 8);
        if (dupR == rMask && dupG == gMask && dupB == bMask) {
            cursor += 12U;
        }
    }

    if (pixelBytes > static_cast<std::uint64_t>(rawBytes.size() - cursor)) {
        outSkipReason = core::SkipReason::InvalidEncoding;
        return false;
    }

    // BI_BITFIELDS 模式下校验 RGB 掩码有效
    if (biCompression == kDibBiBitfields && (rMask == 0U || gMask == 0U || bMask == 0U)) {
        outSkipReason = core::SkipReason::InvalidEncoding;
        return false;
    }

    outLayout.header.width = width;
    outLayout.header.height = height;
    outLayout.header.bitCount = biBitCount;
    outLayout.header.topDown = topDown;
    outLayout.header.hasAlpha = (biBitCount == 32U) &&
                                ((biCompression == kDibBiBitfields) ? (aMask != 0U) : (aMask != 0U || biSize >= 108U));
    outLayout.headerSize = biSize;
    outLayout.compression = biCompression;
    outLayout.paletteOffset = paletteOffset;
    outLayout.paletteEntries = paletteEntries;
    outLayout.pixelOffset = cursor;
    outLayout.rowStride = rowStride;
    outLayout.pixelBytes = pixelBytes;
    outLayout.redMask = rMask;
    outLayout.greenMask = gMask;
    outLayout.blueMask = bMask;
    outLayout.alphaMask = aMask;
    return true;
}

/**
 * @brief 检查 PNG 签名与 IHDR 块尺寸，防止超大分辨率压缩图造成内存激增
 */
ImageInspectResult InspectPngHeaderInternal(std::span<const std::uint8_t> rawBytes,
                                            std::uint64_t maxBytes,
                                            std::uint64_t maxPixels) noexcept {
    ImageInspectResult result;
    if (rawBytes.empty()) {
        result.skipReason = core::SkipReason::EmptyPayload;
        return result;
    }
    if (static_cast<std::uint64_t>(rawBytes.size()) > maxBytes) {
        result.skipReason = core::SkipReason::SizeLimitExceeded;
        return result;
    }
    // 最小 PNG 头部：8B 签名 + 4B 块长 + 4B "IHDR" + 13B 数据 + 4B CRC = 33B
    if (rawBytes.size() < 33U) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }
    if (std::memcmp(rawBytes.data(), kPngSignature, sizeof(kPngSignature)) != 0) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    const std::uint32_t ihdrLen = ReadBeU32(rawBytes.data() + 8);
    if (ihdrLen != 13U || std::memcmp(rawBytes.data() + 12, "IHDR", 4) != 0) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    const std::uint32_t width = ReadBeU32(rawBytes.data() + 16);
    const std::uint32_t height = ReadBeU32(rawBytes.data() + 20);
    const std::uint8_t bitDepth = rawBytes[24];
    const std::uint8_t colorType = rawBytes[25];

    if (width == 0U || height == 0U) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }
    if (maxPixels == 0 || static_cast<std::uint64_t>(width) > maxPixels / static_cast<std::uint64_t>(height)) {
        result.skipReason = core::SkipReason::SizeLimitExceeded;
        return result;
    }

    result.valid = true;
    result.skipReason = core::SkipReason::None;
    result.header.width = width;
    result.header.height = height;
    result.header.bitCount = bitDepth;
    result.header.topDown = true;
    result.header.hasAlpha = (colorType == 4U || colorType == 6U);
    return result;
}

/**
 * @brief 按校验后的 DIB 布局无损解码为顶行优先的 RGBA32 像素
 */
ImageDecodeResult DecodeDibInternal(std::span<const std::uint8_t> rawBytes,
                                    std::uint64_t maxBytes,
                                    std::uint64_t maxPixels) {
    ImageDecodeResult result;
    DibLayout layout;
    core::SkipReason skipReason = core::SkipReason::None;
    if (!ParseAndValidateDibLayout(rawBytes, maxBytes, maxPixels, layout, skipReason)) {
        result.skipReason = skipReason;
        return result;
    }

    const std::uint32_t width = layout.header.width;
    const std::uint32_t height = layout.header.height;
    const std::size_t pixelCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);

    DecodedRgbaImage img;
    img.width = width;
    img.height = height;
    img.rgba.resize(pixelCount * 4U);

    const std::uint8_t* palettePtr = rawBytes.data() + layout.paletteOffset;
    const std::uint8_t* pixelsBase = rawBytes.data() + layout.pixelOffset;

    bool anyNonZeroAlpha = false;
    const bool explicitAlphaMask = (layout.alphaMask != 0U);

    for (std::uint32_t dstY = 0; dstY < height; ++dstY) {
        const std::uint32_t srcY = layout.header.topDown ? dstY : (height - 1U - dstY);
        const std::uint8_t* srcRow = pixelsBase + static_cast<std::size_t>(srcY) * static_cast<std::size_t>(layout.rowStride);
        std::uint8_t* dstRow = img.rgba.data() + static_cast<std::size_t>(dstY) * static_cast<std::size_t>(width) * 4U;

        if (layout.header.bitCount == 32U) {
            for (std::uint32_t x = 0; x < width; ++x) {
                const std::uint32_t px = ReadLeU32(srcRow + x * 4U);
                std::uint8_t r = 0;
                std::uint8_t g = 0;
                std::uint8_t b = 0;
                std::uint8_t a = 255;

                if (layout.compression == kDibBiBitfields) {
                    r = ExtractMaskedChannel(px, layout.redMask);
                    g = ExtractMaskedChannel(px, layout.greenMask);
                    b = ExtractMaskedChannel(px, layout.blueMask);
                    a = explicitAlphaMask ? ExtractMaskedChannel(px, layout.alphaMask) : 255U;
                } else {
                    b = static_cast<std::uint8_t>(px & 0xFFU);
                    g = static_cast<std::uint8_t>((px >> 8U) & 0xFFU);
                    r = static_cast<std::uint8_t>((px >> 16U) & 0xFFU);
                    a = static_cast<std::uint8_t>((px >> 24U) & 0xFFU);
                }

                if (a != 0U) {
                    anyNonZeroAlpha = true;
                }
                dstRow[x * 4U + 0] = r;
                dstRow[x * 4U + 1] = g;
                dstRow[x * 4U + 2] = b;
                dstRow[x * 4U + 3] = a;
            }
        } else if (layout.header.bitCount == 24U) {
            for (std::uint32_t x = 0; x < width; ++x) {
                dstRow[x * 4U + 0] = srcRow[x * 3U + 2];
                dstRow[x * 4U + 1] = srcRow[x * 3U + 1];
                dstRow[x * 4U + 2] = srcRow[x * 3U + 0];
                dstRow[x * 4U + 3] = 255U;
            }
        } else if (layout.header.bitCount == 16U) {
            const std::uint32_t rMask = (layout.compression == kDibBiBitfields) ? layout.redMask : 0x7C00U;
            const std::uint32_t gMask = (layout.compression == kDibBiBitfields) ? layout.greenMask : 0x03E0U;
            const std::uint32_t bMask = (layout.compression == kDibBiBitfields) ? layout.blueMask : 0x001FU;
            for (std::uint32_t x = 0; x < width; ++x) {
                const std::uint32_t px = ReadLeU16(srcRow + x * 2U);
                dstRow[x * 4U + 0] = ExtractMaskedChannel(px, rMask);
                dstRow[x * 4U + 1] = ExtractMaskedChannel(px, gMask);
                dstRow[x * 4U + 2] = ExtractMaskedChannel(px, bMask);
                dstRow[x * 4U + 3] = 255U;
            }
        } else {
            // 1 / 4 / 8 bpp 索引色调色板解码
            for (std::uint32_t x = 0; x < width; ++x) {
                std::uint32_t colorIndex = 0;
                if (layout.header.bitCount == 8U) {
                    colorIndex = srcRow[x];
                } else if (layout.header.bitCount == 4U) {
                    const std::uint8_t byteVal = srcRow[x / 2U];
                    colorIndex = ((x & 1U) == 0U) ? ((byteVal >> 4U) & 0x0FU) : (byteVal & 0x0FU);
                } else {
                    const std::uint8_t byteVal = srcRow[x / 8U];
                    const std::uint32_t bitShift = 7U - (x & 7U);
                    colorIndex = (byteVal >> bitShift) & 0x01U;
                }

                if (colorIndex >= layout.paletteEntries) {
                    result.skipReason = core::SkipReason::InvalidEncoding;
                    return result;
                }
                const std::uint8_t* entry = palettePtr + colorIndex * 4U;
                dstRow[x * 4U + 0] = entry[2];
                dstRow[x * 4U + 1] = entry[1];
                dstRow[x * 4U + 2] = entry[0];
                dstRow[x * 4U + 3] = 255U;
            }
        }
    }

    // 经典 32bpp BI_RGB（无显式 Alpha 掩码）中若所有像素 Alpha 均为 0，说明是 BGRX 不透明位图
    if (layout.header.bitCount == 32U && layout.compression == kDibBiRgb && !explicitAlphaMask) {
        if (!anyNonZeroAlpha) {
            for (std::size_t i = 0; i < pixelCount; ++i) {
                img.rgba[i * 4U + 3] = 255U;
            }
            layout.header.hasAlpha = false;
        } else {
            layout.header.hasAlpha = true;
        }
    }

    result.success = true;
    result.skipReason = core::SkipReason::None;
    result.header = layout.header;
    result.image = std::move(img);
    return result;
}

#ifdef _WIN32
/**
 * @brief 线程局部 COM 初始化守卫（兼容已初始化 STA/MTA 的线程）
 */
class ScopedComInit {
public:
    ScopedComInit() noexcept {
        hr_ = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hr_ == RPC_E_CHANGED_MODE) {
            // 调用线程已按 STA 初始化，可直接使用现有 COM 单元
            initialized_ = false;
        } else if (SUCCEEDED(hr_)) {
            initialized_ = true;
        }
    }

    ~ScopedComInit() {
        if (initialized_) {
            CoUninitialize();
        }
    }

    ScopedComInit(const ScopedComInit&) = delete;
    ScopedComInit& operator=(const ScopedComInit&) = delete;

private:
    HRESULT hr_ = E_FAIL;
    bool initialized_ = false;
};

/**
 * @brief 使用 WIC 解码 PNG 字节流并输出顶行优先的 RGBA32 像素
 */
ImageDecodeResult DecodePngWithWic(std::span<const std::uint8_t> rawBytes,
                                   std::uint64_t maxBytes,
                                   std::uint64_t maxPixels) {
    ImageDecodeResult result;
    const ImageInspectResult inspect = InspectPngHeaderInternal(rawBytes, maxBytes, maxPixels);
    if (!inspect.valid) {
        result.skipReason = inspect.skipReason;
        return result;
    }

    ScopedComInit comGuard;

    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    Microsoft::WRL::ComPtr<IWICStream> stream;
    hr = factory->CreateStream(&stream);
    if (FAILED(hr) || !stream) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    // InitializeFromMemory 只读取缓冲区内容，转换 const 指针满足 WIC 接口签名
    hr = stream->InitializeFromMemory(
        const_cast<BYTE*>(reinterpret_cast<const BYTE*>(rawBytes.data())),
        static_cast<DWORD>(rawBytes.size()));
    if (FAILED(hr)) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromStream(
        stream.Get(),
        nullptr,
        WICDecodeMetadataCacheOnDemand,
        &decoder);
    if (FAILED(hr) || !decoder) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr) || !frame) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    UINT width = 0;
    UINT height = 0;
    hr = frame->GetSize(&width, &height);
    if (FAILED(hr) || width == 0U || height == 0U) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }
    if (static_cast<std::uint64_t>(width) > maxPixels / static_cast<std::uint64_t>(height)) {
        result.skipReason = core::SkipReason::SizeLimitExceeded;
        return result;
    }

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr) || !converter) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    hr = converter->Initialize(
        frame.Get(),
        GUID_WICPixelFormat32bppRGBA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0,
        WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    const std::uint64_t stride64 = static_cast<std::uint64_t>(width) * 4ULL;
    const std::uint64_t totalBytes64 = stride64 * static_cast<std::uint64_t>(height);
    if (stride64 > (std::numeric_limits<UINT>::max)() ||
        totalBytes64 > (std::numeric_limits<UINT>::max)()) {
        result.skipReason = core::SkipReason::SizeLimitExceeded;
        return result;
    }

    DecodedRgbaImage img;
    img.width = width;
    img.height = height;
    img.rgba.resize(static_cast<std::size_t>(totalBytes64));

    hr = converter->CopyPixels(
        nullptr,
        static_cast<UINT>(stride64),
        static_cast<UINT>(totalBytes64),
        img.rgba.data());
    if (FAILED(hr)) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    result.success = true;
    result.skipReason = core::SkipReason::None;
    result.header = inspect.header;
    result.header.width = width;
    result.header.height = height;
    result.image = std::move(img);
    return result;
}
#endif

}  // namespace

const char* ImageFormatToString(ImagePayloadFormat format) noexcept {
    switch (format) {
        case ImagePayloadFormat::Png:
            return "png";
        case ImagePayloadFormat::DibV5:
            return "dibv5";
        case ImagePayloadFormat::Dib:
            return "dib";
        default:
            return "dib";
    }
}

std::optional<ImagePayloadFormat> ImageFormatFromString(std::string_view formatStr) noexcept {
    if (formatStr == "png") {
        return ImagePayloadFormat::Png;
    }
    if (formatStr == "dibv5") {
        return ImagePayloadFormat::DibV5;
    }
    if (formatStr == "dib") {
        return ImagePayloadFormat::Dib;
    }
    return std::nullopt;
}

ImageInspectResult ImageCodec::InspectHeader(std::span<const std::uint8_t> rawBytes,
                                             ImagePayloadFormat format,
                                             std::uint64_t maxBytes,
                                             std::uint64_t maxPixels) {
    if (format == ImagePayloadFormat::Png) {
        return InspectPngHeaderInternal(rawBytes, maxBytes, maxPixels);
    }

    ImageInspectResult result;
    DibLayout layout;
    core::SkipReason skipReason = core::SkipReason::None;
    if (!ParseAndValidateDibLayout(rawBytes, maxBytes, maxPixels, layout, skipReason)) {
        result.skipReason = skipReason;
        return result;
    }

    result.valid = true;
    result.skipReason = core::SkipReason::None;
    result.header = layout.header;
    return result;
}

ImageDecodeResult ImageCodec::ValidateAndDecode(std::span<const std::uint8_t> rawBytes,
                                                ImagePayloadFormat format,
                                                std::uint64_t maxBytes,
                                                std::uint64_t maxPixels) {
    if (format == ImagePayloadFormat::Png) {
#ifdef _WIN32
        return DecodePngWithWic(rawBytes, maxBytes, maxPixels);
#else
        ImageDecodeResult res;
        res.skipReason = core::SkipReason::UnsupportedFormat;
        return res;
#endif
    }
    return DecodeDibInternal(rawBytes, maxBytes, maxPixels);
}

std::optional<DecodedRgbaImage> ImageCodec::DecodeThumbnail(std::span<const std::uint8_t> rawBytes,
                                                            ImagePayloadFormat format,
                                                            std::uint32_t maxThumbWidth,
                                                            std::uint32_t maxThumbHeight,
                                                            std::uint64_t maxBytes,
                                                            std::uint64_t maxPixels) {
    const ImageDecodeResult decoded = ValidateAndDecode(rawBytes, format, maxBytes, maxPixels);
    if (!decoded.success) {
        return std::nullopt;
    }
    return ResizeThumbnail(decoded.image, maxThumbWidth, maxThumbHeight);
}

DecodedRgbaImage ImageCodec::ResizeThumbnail(const DecodedRgbaImage& source,
                                             std::uint32_t maxWidth,
                                             std::uint32_t maxHeight) {
    if (source.width == 0U || source.height == 0U || maxWidth == 0U || maxHeight == 0U) {
        return {};
    }
    if (source.width <= maxWidth && source.height <= maxHeight) {
        return source;
    }

    const double scaleX = static_cast<double>(maxWidth) / static_cast<double>(source.width);
    const double scaleY = static_cast<double>(maxHeight) / static_cast<double>(source.height);
    const double scale = std::min(scaleX, scaleY);

    const std::uint32_t dstW = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(std::lround(source.width * scale)));
    const std::uint32_t dstH = std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(std::lround(source.height * scale)));

    DecodedRgbaImage out;
    out.width = dstW;
    out.height = dstH;
    out.rgba.resize(static_cast<std::size_t>(dstW) * static_cast<std::size_t>(dstH) * 4U);

    // 采用双线性插值生成平滑缩略图，仅用于列表预览展示
    const double stepX = static_cast<double>(source.width) / static_cast<double>(dstW);
    const double stepY = static_cast<double>(source.height) / static_cast<double>(dstH);

    for (std::uint32_t y = 0; y < dstH; ++y) {
        const double srcYf = std::clamp((static_cast<double>(y) + 0.5) * stepY - 0.5, 0.0, static_cast<double>(source.height - 1U));
        const std::uint32_t y0 = static_cast<std::uint32_t>(srcYf);
        const std::uint32_t y1 = std::min(y0 + 1U, source.height - 1U);
        const double fy = srcYf - static_cast<double>(y0);

        for (std::uint32_t x = 0; x < dstW; ++x) {
            const double srcXf = std::clamp((static_cast<double>(x) + 0.5) * stepX - 0.5, 0.0, static_cast<double>(source.width - 1U));
            const std::uint32_t x0 = static_cast<std::uint32_t>(srcXf);
            const std::uint32_t x1 = std::min(x0 + 1U, source.width - 1U);
            const double fx = srcXf - static_cast<double>(x0);

            const std::uint8_t* p00 = source.rgba.data() + (static_cast<std::size_t>(y0) * source.width + x0) * 4U;
            const std::uint8_t* p10 = source.rgba.data() + (static_cast<std::size_t>(y0) * source.width + x1) * 4U;
            const std::uint8_t* p01 = source.rgba.data() + (static_cast<std::size_t>(y1) * source.width + x0) * 4U;
            const std::uint8_t* p11 = source.rgba.data() + (static_cast<std::size_t>(y1) * source.width + x1) * 4U;

            std::uint8_t* dst = out.rgba.data() + (static_cast<std::size_t>(y) * dstW + x) * 4U;
            for (int c = 0; c < 4; ++c) {
                const double top = p00[c] * (1.0 - fx) + p10[c] * fx;
                const double bot = p01[c] * (1.0 - fx) + p11[c] * fx;
                const double val = top * (1.0 - fy) + bot * fy;
                dst[c] = static_cast<std::uint8_t>(std::clamp(std::lround(val), 0L, 255L));
            }
        }
    }

    return out;
}

std::optional<std::vector<std::uint8_t>> ImageCodec::BuildCompatibleDib(const DecodedRgbaImage& source) {
    if (source.width == 0U || source.height == 0U ||
        source.rgba.size() != static_cast<std::size_t>(source.width) * static_cast<std::size_t>(source.height) * 4U) {
        return std::nullopt;
    }

    // 检查是否存在真实透明像素：不透明图生成 24bpp CF_DIB，避免部分软件把 32bpp 通道误判成全透明空白图
    bool hasTransparency = false;
    for (std::size_t i = 3; i < source.rgba.size(); i += 4U) {
        if (source.rgba[i] != 255U) {
            hasTransparency = true;
            break;
        }
    }

    const std::uint16_t bitCount = hasTransparency ? 32U : 24U;
    const std::uint64_t rowStride = ((static_cast<std::uint64_t>(source.width) * bitCount + 31ULL) / 32ULL) * 4ULL;
    const std::uint64_t pixelBytes = rowStride * static_cast<std::uint64_t>(source.height);
    if (pixelBytes > (std::numeric_limits<std::uint32_t>::max)() - sizeof(BITMAPINFOHEADER)) {
        return std::nullopt;
    }

    std::vector<std::uint8_t> dib(sizeof(BITMAPINFOHEADER) + static_cast<std::size_t>(pixelBytes), 0);

    BITMAPINFOHEADER hdr{};
    hdr.biSize = sizeof(BITMAPINFOHEADER);
    hdr.biWidth = static_cast<LONG>(source.width);
    hdr.biHeight = static_cast<LONG>(source.height);
    hdr.biPlanes = 1;
    hdr.biBitCount = bitCount;
    hdr.biCompression = BI_RGB;
    hdr.biSizeImage = static_cast<DWORD>(pixelBytes);
    std::memcpy(dib.data(), &hdr, sizeof(BITMAPINFOHEADER));

    std::uint8_t* dstBase = dib.data() + sizeof(BITMAPINFOHEADER);
    for (std::uint32_t y = 0; y < source.height; ++y) {
        const std::uint32_t srcY = source.height - 1U - y;
        const std::uint8_t* srcRow = source.rgba.data() + static_cast<std::size_t>(srcY) * source.width * 4U;
        std::uint8_t* dstRow = dstBase + static_cast<std::size_t>(y) * static_cast<std::size_t>(rowStride);

        if (hasTransparency) {
            for (std::uint32_t x = 0; x < source.width; ++x) {
                dstRow[x * 4U + 0] = srcRow[x * 4U + 2];  // B
                dstRow[x * 4U + 1] = srcRow[x * 4U + 1];  // G
                dstRow[x * 4U + 2] = srcRow[x * 4U + 0];  // R
                dstRow[x * 4U + 3] = srcRow[x * 4U + 3];  // A
            }
        } else {
            for (std::uint32_t x = 0; x < source.width; ++x) {
                dstRow[x * 3U + 0] = srcRow[x * 4U + 2];  // B
                dstRow[x * 3U + 1] = srcRow[x * 4U + 1];  // G
                dstRow[x * 3U + 2] = srcRow[x * 4U + 0];  // R
            }
        }
    }

    return dib;
}

std::optional<std::vector<std::uint8_t>> ImageCodec::EncodeRgbaToPng(const DecodedRgbaImage& source) {
#ifdef _WIN32
    if (source.width == 0U || source.height == 0U ||
        source.rgba.size() != static_cast<std::size_t>(source.width) * static_cast<std::size_t>(source.height) * 4U) {
        return std::nullopt;
    }

    ScopedComInit comGuard;

    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        !factory) {
        return std::nullopt;
    }

    Microsoft::WRL::ComPtr<IStream> memStream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &memStream)) || !memStream) {
        return std::nullopt;
    }

    Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) || !encoder) {
        return std::nullopt;
    }
    if (FAILED(encoder->Initialize(memStream.Get(), WICBitmapEncoderNoCache))) {
        return std::nullopt;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
    Microsoft::WRL::ComPtr<IPropertyBag2> props;
    if (FAILED(encoder->CreateNewFrame(&frame, &props)) || !frame) {
        return std::nullopt;
    }
    if (FAILED(frame->Initialize(props.Get()))) {
        return std::nullopt;
    }
    if (FAILED(frame->SetSize(source.width, source.height))) {
        return std::nullopt;
    }

    // WIC PNG 编码器普遍原生支持 32bpp BGRA
    WICPixelFormatGUID targetFormat = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&targetFormat))) {
        return std::nullopt;
    }

    const std::size_t stride = static_cast<std::size_t>(source.width) * 4U;
    std::vector<std::uint8_t> bgra(source.rgba.size());
    for (std::size_t i = 0; i < source.rgba.size(); i += 4U) {
        bgra[i + 0] = source.rgba[i + 2];
        bgra[i + 1] = source.rgba[i + 1];
        bgra[i + 2] = source.rgba[i + 0];
        bgra[i + 3] = source.rgba[i + 3];
    }

    if (FAILED(frame->WritePixels(source.height, static_cast<UINT>(stride), static_cast<UINT>(bgra.size()), bgra.data()))) {
        return std::nullopt;
    }
    if (FAILED(frame->Commit()) || FAILED(encoder->Commit())) {
        return std::nullopt;
    }

    STATSTG stat{};
    if (FAILED(memStream->Stat(&stat, STATFLAG_NONAME))) {
        return std::nullopt;
    }
    const std::uint64_t totalSize = stat.cbSize.QuadPart;
    if (totalSize == 0ULL) {
        return std::nullopt;
    }

    LARGE_INTEGER seekPos{};
    if (FAILED(memStream->Seek(seekPos, STREAM_SEEK_SET, nullptr))) {
        return std::nullopt;
    }

    std::vector<std::uint8_t> pngBytes(static_cast<std::size_t>(totalSize));
    ULONG bytesRead = 0;
    if (FAILED(memStream->Read(pngBytes.data(), static_cast<ULONG>(totalSize), &bytesRead)) ||
        bytesRead != totalSize) {
        return std::nullopt;
    }

    return pngBytes;
#else
    (void)source;
    return std::nullopt;
#endif
}

std::string ImageCodec::BuildDisplayName(const ImageHeaderInfo& header, ImagePayloadFormat format) {
    const char* fmtUpper = "DIB";
    if (format == ImagePayloadFormat::Png) {
        fmtUpper = "PNG";
    } else if (format == ImagePayloadFormat::DibV5) {
        fmtUpper = "DIBV5";
    }

    char buf[96]{};
    std::snprintf(buf, sizeof(buf), "图片 · %u×%u %s", header.width, header.height, fmtUpper);
    return std::string(buf);
}

}  // namespace quickclip::modules::image
