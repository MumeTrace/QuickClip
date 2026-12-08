/**
 * @file text_codec.h
 * @brief 文本剪贴板严格解码、编码回填与摘要可视化模块
 * @details 严格遵循第二阶段设计文档 4.2 与 4.4 规范：
 *          1. CF_UNICODETEXT 在 GlobalSize 范围内查找首个 NUL，严格校验代理对，
 *             拒绝缺失终止符、孤立代理项与越界数据；
 *          2. 原样保留首尾空白、制表符、CRLF 换行、组合音标与 ZWJ emoji，不做 NFC 或修剪；
 *          3. 旧式 CF_TEXT 按指定代码页严格转换，非法字节序列直接跳过，不猜测 UTF-8；
 *          4. 摘要生成时对 Unicode 双向控制符进行可见化转义，防范视觉欺骗。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/models.h"

namespace quickclip::modules::text {

/**
 * @brief 文本解码结果封装结构
 */
struct TextDecodeResult {
    /** 是否解码成功且满足入库条件 */
    bool success = false;
    /** 失败或跳过时的原因码（成功时为 SkipReason::None） */
    core::SkipReason skipReason = core::SkipReason::None;
    /** 严格转换后的 UTF-8 原文（未修剪、未改换行、未做 NFC） */
    std::string utf8Text;
};

/**
 * @brief 文本编码与摘要工具类（无窗口依赖，可供 CTest 独立验证）
 */
class TextCodec {
public:
    /**
     * @brief 严格解码 CF_UNICODETEXT 原始字节缓冲区为 UTF-8
     *
     * @param rawBytes GlobalLock 获取的原始字节切片（长度来自 GlobalSize）
     * @param maxUtf8Bytes 允许的最大 UTF-8 字节上限（如 1 MiB）
     * @return TextDecodeResult 解码结果与跳过原因
     */
    static TextDecodeResult DecodeUtf16Buffer(std::span<const std::uint8_t> rawBytes,
                                              std::uint64_t maxUtf8Bytes = core::kDefaultMaxTextBytes);

    /**
     * @brief 严格解码 UTF-16 码元切片（寻找首个 NUL 终止符前的数据）
     *
     * @param codeUnits UTF-16 码元视图
     * @param maxUtf8Bytes 允许的最大 UTF-8 字节上限
     * @return TextDecodeResult 解码结果与跳过原因
     */
    static TextDecodeResult DecodeUtf16Units(std::span<const char16_t> codeUnits,
                                             std::uint64_t maxUtf8Bytes = core::kDefaultMaxTextBytes);

    /**
     * @brief 严格解码旧式 CF_TEXT（单字节/多字节 ANSI 文本）为 UTF-8
     *
     * @param rawBytes GlobalLock 获取的原始字节切片
     * @param codePage 来自 CF_LOCALE 或系统默认 ANSI 代码页（如 936 / 1252）
     * @param maxUtf8Bytes 允许的最大 UTF-8 字节上限
     * @return TextDecodeResult 解码结果与跳过原因
     */
    static TextDecodeResult DecodeAnsiBuffer(std::span<const std::uint8_t> rawBytes,
                                             std::uint32_t codePage,
                                             std::uint64_t maxUtf8Bytes = core::kDefaultMaxTextBytes);

    /**
     * @brief 将 UTF-8 原文严格编码为带 NUL 终止符的 UTF-16 码元序列（用于写回 CF_UNICODETEXT）
     *
     * @param utf8Text 待写回的 UTF-8 原文
     * @return std::optional<std::vector<char16_t>> 成功时返回末尾包含 0x0000 的 UTF-16 序列；非法 UTF-8 返回空
     */
    static std::optional<std::vector<char16_t>> EncodeUtf8ToUtf16NullTerminated(std::string_view utf8Text);

    /**
     * @brief 校验输入是否为合法且完整的 UTF-8 字节序列（不含代理项码点、过长编码或截断）
     *
     * @param utf8Text 待校验文本
     * @return true 合法 UTF-8；false 非法 UTF-8
     */
    static bool IsValidUtf8(std::string_view utf8Text) noexcept;

    /**
     * @brief 生成主列表展示用的单行/多行安全摘要
     * @details 仅用于列表预览展示，绝不写回原文；
     *          会将 Unicode 双向控制符可见化为 [U+XXXX] 标记以防范视觉欺骗，
     *          并将换行与制表符折叠为可见提示符号后按码点安全截断（不劈裂多字节 UTF-8）。
     *
     * @param utf8Text 原始 UTF-8 正文
     * @param maxCodePoints 摘要最多保留的 Unicode 码点数量（默认 160）
     * @return std::string 可安全用于 ImGui 列表绘制的摘要字符串
     */
    static std::string BuildPreviewSummary(std::string_view utf8Text, std::size_t maxCodePoints = 160);
};

}  // namespace quickclip::modules::text
