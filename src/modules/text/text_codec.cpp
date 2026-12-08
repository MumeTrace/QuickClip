/**
 * @file text_codec.cpp
 * @brief 文本剪贴板严格解码、编码回填与摘要可视化实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "modules/text/text_codec.h"

#include <cstdio>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#endif

namespace quickclip::modules::text {

namespace {

/**
 * @brief 判断 Unicode 码点是否为双向控制字符（Bidi Control）
 *
 * @param cp Unicode 标量值
 * @return true 属于需要可见化的双向控制字符
 */
bool IsBidiControlCodePoint(std::uint32_t cp) noexcept {
    return cp == 0x061CU ||
           cp == 0x200EU || cp == 0x200FU ||
           (cp >= 0x202AU && cp <= 0x202EU) ||
           (cp >= 0x2066U && cp <= 0x2069U);
}

/**
 * @brief 将单个合法 Unicode 标量值追加编码为 UTF-8 字节序列
 *
 * @param cp 合法 Unicode 标量值（0x0000..0x10FFFF 且排除代理项区）
 * @param out 目标 UTF-8 字符串缓冲区
 */
void AppendUtf8CodePoint(std::uint32_t cp, std::string& out) {
    if (cp <= 0x7FU) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFU) {
        out.push_back(static_cast<char>(0xC0U | ((cp >> 6U) & 0x1FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp <= 0xFFFFU) {
        out.push_back(static_cast<char>(0xE0U | ((cp >> 12U) & 0x0FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else {
        out.push_back(static_cast<char>(0xF0U | ((cp >> 18U) & 0x07U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

/**
 * @brief 从 UTF-8 字节流当前位置严格解码一个 Unicode 标量值
 *
 * @param text 输入 UTF-8 视图
 * @param index 当前读取下标，成功时前移至下一码点起始处
 * @param outCodePoint 输出解码得到的标量值
 * @return true 解码合法；false 遇到截断、过长编码或代理项非法字节
 */
bool DecodeNextUtf8CodePoint(std::string_view text, std::size_t& index, std::uint32_t& outCodePoint) noexcept {
    if (index >= text.size()) {
        return false;
    }

    const std::uint8_t b0 = static_cast<std::uint8_t>(text[index]);
    if (b0 <= 0x7FU) {
        outCodePoint = b0;
        index += 1;
        return true;
    }

    if ((b0 & 0xE0U) == 0xC0U) {
        if (index + 1 >= text.size()) {
            return false;
        }
        const std::uint8_t b1 = static_cast<std::uint8_t>(text[index + 1]);
        if ((b1 & 0xC0U) != 0x80U) {
            return false;
        }
        const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x1FU) << 6U) |
                                 static_cast<std::uint32_t>(b1 & 0x3FU);
        // 禁止过长编码（小于 0x80 必须由 1 字节表示）
        if (cp < 0x80U) {
            return false;
        }
        outCodePoint = cp;
        index += 2;
        return true;
    }

    if ((b0 & 0xF0U) == 0xE0U) {
        if (index + 2 >= text.size()) {
            return false;
        }
        const std::uint8_t b1 = static_cast<std::uint8_t>(text[index + 1]);
        const std::uint8_t b2 = static_cast<std::uint8_t>(text[index + 2]);
        if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U) {
            return false;
        }
        const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x0FU) << 12U) |
                                 (static_cast<std::uint32_t>(b1 & 0x3FU) << 6U) |
                                 static_cast<std::uint32_t>(b2 & 0x3FU);
        // 禁止过长编码以及 UTF-16 代理项区（0xD800..0xDFFF）
        if (cp < 0x800U || (cp >= 0xD800U && cp <= 0xDFFFU)) {
            return false;
        }
        outCodePoint = cp;
        index += 3;
        return true;
    }

    if ((b0 & 0xF8U) == 0xF0U) {
        if (index + 3 >= text.size()) {
            return false;
        }
        const std::uint8_t b1 = static_cast<std::uint8_t>(text[index + 1]);
        const std::uint8_t b2 = static_cast<std::uint8_t>(text[index + 2]);
        const std::uint8_t b3 = static_cast<std::uint8_t>(text[index + 3]);
        if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U || (b3 & 0xC0U) != 0x80U) {
            return false;
        }
        const std::uint32_t cp = (static_cast<std::uint32_t>(b0 & 0x07U) << 18U) |
                                 (static_cast<std::uint32_t>(b1 & 0x3FU) << 12U) |
                                 (static_cast<std::uint32_t>(b2 & 0x3FU) << 6U) |
                                 static_cast<std::uint32_t>(b3 & 0x3FU);
        if (cp < 0x10000U || cp > 0x10FFFFU) {
            return false;
        }
        outCodePoint = cp;
        index += 4;
        return true;
    }

    return false;
}

}  // namespace

TextDecodeResult TextCodec::DecodeUtf16Buffer(std::span<const std::uint8_t> rawBytes,
                                              std::uint64_t maxUtf8Bytes) {
    TextDecodeResult result;

    // 缓冲区小于 2 字节时连一个 NUL 终止符都无法容纳
    if (rawBytes.size() < sizeof(char16_t)) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    const std::size_t unitCount = rawBytes.size() / sizeof(char16_t);
    std::vector<char16_t> alignedUnits(unitCount);
    std::memcpy(alignedUnits.data(), rawBytes.data(), unitCount * sizeof(char16_t));
    return DecodeUtf16Units(alignedUnits, maxUtf8Bytes);
}

TextDecodeResult TextCodec::DecodeUtf16Units(std::span<const char16_t> codeUnits,
                                             std::uint64_t maxUtf8Bytes) {
    TextDecodeResult result;

    if (codeUnits.empty()) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    // 在缓冲区有效边界内定位首个 NUL 终止符；缺失终止符属于畸形输入，严格跳过
    std::size_t nulIndex = codeUnits.size();
    for (std::size_t i = 0; i < codeUnits.size(); ++i) {
        if (codeUnits[i] == u'\0') {
            nulIndex = i;
            break;
        }
    }
    if (nulIndex == codeUnits.size()) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    // 空串不入库（但仅包含空格/制表符/换行的非空串允许原样保留）
    if (nulIndex == 0) {
        result.skipReason = core::SkipReason::EmptyPayload;
        return result;
    }

    // 预分配前限制上界，避免超大畸形缓冲区造成无界分配
    const std::size_t reserveBytes = static_cast<std::size_t>(
        std::min<std::uint64_t>(static_cast<std::uint64_t>(nulIndex) * 3ULL, maxUtf8Bytes));
    std::string utf8;
    utf8.reserve(reserveBytes);

    for (std::size_t i = 0; i < nulIndex; ++i) {
        const std::uint16_t unit = static_cast<std::uint16_t>(codeUnits[i]);
        std::uint32_t cp = 0;

        if (unit >= 0xD800U && unit <= 0xDBFFU) {
            // 高代理项后必须紧跟有效低代理项，否则判定为孤立代理项跳过
            if (i + 1 >= nulIndex) {
                result.skipReason = core::SkipReason::InvalidEncoding;
                return result;
            }
            const std::uint16_t low = static_cast<std::uint16_t>(codeUnits[i + 1]);
            if (low < 0xDC00U || low > 0xDFFFU) {
                result.skipReason = core::SkipReason::InvalidEncoding;
                return result;
            }
            cp = 0x10000U + ((static_cast<std::uint32_t>(unit - 0xD800U) << 10U) |
                             static_cast<std::uint32_t>(low - 0xDC00U));
            ++i;
        } else if (unit >= 0xDC00U && unit <= 0xDFFFU) {
            // 落单低代理项，严格跳过
            result.skipReason = core::SkipReason::InvalidEncoding;
            return result;
        } else {
            cp = unit;
        }

        // 实时检查 UTF-8 字节上限，超限立即终止，不靠事后截断伪装完整内容
        const std::uint64_t neededBytes = (cp <= 0x7FU) ? 1ULL : (cp <= 0x7FFU) ? 2ULL : (cp <= 0xFFFFU) ? 3ULL : 4ULL;
        if (static_cast<std::uint64_t>(utf8.size()) + neededBytes > maxUtf8Bytes) {
            result.skipReason = core::SkipReason::SizeLimitExceeded;
            return result;
        }

        AppendUtf8CodePoint(cp, utf8);
    }

    result.success = true;
    result.skipReason = core::SkipReason::None;
    result.utf8Text = std::move(utf8);
    return result;
}

TextDecodeResult TextCodec::DecodeAnsiBuffer(std::span<const std::uint8_t> rawBytes,
                                             std::uint32_t codePage,
                                             std::uint64_t maxUtf8Bytes) {
    TextDecodeResult result;

    if (rawBytes.empty()) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    // 定位首个 NUL 终止符；无终止符视为畸形缓冲区跳过
    std::size_t nulIndex = rawBytes.size();
    for (std::size_t i = 0; i < rawBytes.size(); ++i) {
        if (rawBytes[i] == 0) {
            nulIndex = i;
            break;
        }
    }
    if (nulIndex == rawBytes.size()) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }
    if (nulIndex == 0) {
        result.skipReason = core::SkipReason::EmptyPayload;
        return result;
    }

    // 先做粗略输入上界防御，防止极端大块在转换阶段消耗过量内存
    if (static_cast<std::uint64_t>(nulIndex) > maxUtf8Bytes * 4ULL) {
        result.skipReason = core::SkipReason::SizeLimitExceeded;
        return result;
    }

#ifdef _WIN32
    const char* srcPtr = reinterpret_cast<const char*>(rawBytes.data());
    const int srcLen = static_cast<int>(nulIndex);

    // 启用 MB_ERR_INVALID_CHARS 严格校验旧式代码页字节序列，不猜 UTF-8
    const int wideLen = MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, srcPtr, srcLen, nullptr, 0);
    if (wideLen <= 0) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    std::vector<char16_t> wideUnits(static_cast<std::size_t>(wideLen) + 1U, u'\0');
    const int converted = MultiByteToWideChar(
        codePage,
        MB_ERR_INVALID_CHARS,
        srcPtr,
        srcLen,
        reinterpret_cast<LPWSTR>(wideUnits.data()),
        wideLen);
    if (converted != wideLen) {
        result.skipReason = core::SkipReason::InvalidEncoding;
        return result;
    }

    return DecodeUtf16Units(wideUnits, maxUtf8Bytes);
#else
    (void)codePage;
    result.skipReason = core::SkipReason::UnsupportedFormat;
    return result;
#endif
}

std::optional<std::vector<char16_t>> TextCodec::EncodeUtf8ToUtf16NullTerminated(std::string_view utf8Text) {
    std::vector<char16_t> units;
    units.reserve(utf8Text.size() + 1U);

    std::size_t index = 0;
    while (index < utf8Text.size()) {
        std::uint32_t cp = 0;
        if (!DecodeNextUtf8CodePoint(utf8Text, index, cp)) {
            return std::nullopt;
        }
        if (cp <= 0xFFFFU) {
            units.push_back(static_cast<char16_t>(cp));
        } else {
            const std::uint32_t adjusted = cp - 0x10000U;
            units.push_back(static_cast<char16_t>(0xD800U + (adjusted >> 10U)));
            units.push_back(static_cast<char16_t>(0xDC00U + (adjusted & 0x3FFU)));
        }
    }

    units.push_back(u'\0');
    return units;
}

bool TextCodec::IsValidUtf8(std::string_view utf8Text) noexcept {
    std::size_t index = 0;
    while (index < utf8Text.size()) {
        std::uint32_t cp = 0;
        if (!DecodeNextUtf8CodePoint(utf8Text, index, cp)) {
            return false;
        }
    }
    return true;
}

std::string TextCodec::BuildPreviewSummary(std::string_view utf8Text, std::size_t maxCodePoints) {
    std::string summary;
    summary.reserve(std::min<std::size_t>(utf8Text.size() + 16U, maxCodePoints * 4U));

    std::size_t index = 0;
    std::size_t emittedCodePoints = 0;
    bool truncated = false;

    while (index < utf8Text.size()) {
        if (emittedCodePoints >= maxCodePoints) {
            truncated = true;
            break;
        }

        const std::size_t prevIndex = index;
        std::uint32_t cp = 0;
        if (!DecodeNextUtf8CodePoint(utf8Text, index, cp)) {
            // 遇到异常字节时替换为 Unicode 替代字符，保证列表渲染稳定
            summary.append("\xEF\xBF\xBD");
            index = prevIndex + 1;
            ++emittedCodePoints;
            continue;
        }

        if (IsBidiControlCodePoint(cp)) {
            // 双向控制符显式可视化，防止类似 RLO 造成文件名或内容方向欺骗
            char tag[16]{};
            std::snprintf(tag, sizeof(tag), "[U+%04X]", cp);
            summary.append(tag);
            ++emittedCodePoints;
        } else if (cp == '\r') {
            // 合并 CRLF 为单个可见换行符号，保持列表项紧凑可读
            if (index < utf8Text.size() && utf8Text[index] == '\n') {
                ++index;
            }
            summary.append(" \xE2\x86\xB5 ");
            ++emittedCodePoints;
        } else if (cp == '\n') {
            summary.append(" \xE2\x86\xB5 ");
            ++emittedCodePoints;
        } else if (cp == '\t') {
            summary.append("    ");
            ++emittedCodePoints;
        } else if (cp < 0x20U || cp == 0x7FU) {
            // 其他不可见 ASCII 控制符以转义标签展示
            char tag[16]{};
            std::snprintf(tag, sizeof(tag), "[U+%04X]", cp);
            summary.append(tag);
            ++emittedCodePoints;
        } else {
            summary.append(utf8Text.substr(prevIndex, index - prevIndex));
            ++emittedCodePoints;
        }
    }

    if (truncated) {
        summary.append("...");
    }
    return summary;
}

}  // namespace quickclip::modules::text
