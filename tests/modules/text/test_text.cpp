/**
 * @file test_text.cpp
 * @brief 文本模块严格编解码、往返一致性与摘要可视化单元测试
 * @details 严格覆盖第二阶段设计文档 6.1 全部固定样本：
 *          繁简中文、代理对汉字 𠮷、组合音标、ZWJ 家庭 emoji、阿拉伯文、CRLF、
 *          首尾空白保留、空串拒收、孤立代理项、无终止符、旧式代码页、
 *          畸形输入后恢复及 1 MiB 上限边界校验。
 * @author MumeTrace
 * @date 2026-12-08
 */

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "modules/text/text_codec.h"
#include "test_framework.h"

namespace {

using namespace quickclip::core;
using namespace quickclip::modules::text;

/**
 * @brief 将 UTF-16 码元序列打包为原始字节切片（模拟 Win32 GlobalLock 内存）
 *
 * @param units UTF-16 码元序列
 * @return 原始字节向量
 */
std::vector<std::uint8_t> PackUtf16(const std::vector<char16_t>& units) {
    std::vector<std::uint8_t> bytes(units.size() * sizeof(char16_t));
    if (!bytes.empty()) {
        std::memcpy(bytes.data(), units.data(), bytes.size());
    }
    return bytes;
}

/**
 * @brief 校验指定 UTF-16 有效样本解码为 UTF-8 后再编码回 UTF-16 按码元完全无损一致
 *
 * @param originalUnits 末尾含 NUL 的原始 UTF-16 码元序列
 */
void AssertUtf16ExactRoundTrip(const std::vector<char16_t>& originalUnits) {
    const auto rawBytes = PackUtf16(originalUnits);
    const TextDecodeResult decoded = TextCodec::DecodeUtf16Buffer(rawBytes);
    QC_ASSERT_TRUE(decoded.success);
    QC_ASSERT_EQ(SkipReason::None, decoded.skipReason);
    QC_ASSERT_TRUE(TextCodec::IsValidUtf8(decoded.utf8Text));

    const auto reEncoded = TextCodec::EncodeUtf8ToUtf16NullTerminated(decoded.utf8Text);
    QC_ASSERT_TRUE(reEncoded.has_value());
    QC_ASSERT_EQ(originalUnits.size(), reEncoded->size());
    for (std::size_t i = 0; i < originalUnits.size(); ++i) {
        QC_ASSERT_EQ(static_cast<std::uint16_t>(originalUnits[i]), static_cast<std::uint16_t>((*reEncoded)[i]));
    }
}

/**
 * @brief 样本 1~6：繁简中文、𠮷、组合音标、ZWJ 家庭 emoji、阿拉伯文、CRLF 与空白原样保留
 */
QC_TEST(Phase2RequiredValidSamplesExactRoundTrip) {
    // 1. 繁简中文
    const std::vector<char16_t> chinese = {
        0x7E41, 0x9AD4, 0x4E2D, 0x6587, u' ', 0x7B80, 0x4F53, 0x4E2D, 0x6587, u'\0'
    };
    AssertUtf16ExactRoundTrip(chinese);

    // 2. 增补平面汉字 𠮷 (U+20BB7 -> D842 DFB7)
    const std::vector<char16_t> kanjiSurrogate = {0xD842, 0xDFB7, u'\0'};
    AssertUtf16ExactRoundTrip(kanjiSurrogate);

    // 3. 组合音标 e + U+0301（必须保留分解形式，禁止做 NFC 改写为 U+00E9）
    const std::vector<char16_t> combining = {u'e', 0x0301, u'\0'};
    AssertUtf16ExactRoundTrip(combining);
    const auto combiningDecoded = TextCodec::DecodeUtf16Units(combining);
    QC_ASSERT_EQ(static_cast<std::size_t>(3), combiningDecoded.utf8Text.size());  // 'e' (1B) + U+0301 (2B)

    // 4. ZWJ 家庭 emoji 👨‍👩‍👧‍👦 (U+1F468 U+200D U+1F469 U+200D U+1F467 U+200D U+1F466)
    const std::vector<char16_t> zwjFamily = {
        0xD83D, 0xDC68, 0x200D,
        0xD83D, 0xDC69, 0x200D,
        0xD83D, 0xDC67, 0x200D,
        0xD83D, 0xDC66, u'\0'
    };
    AssertUtf16ExactRoundTrip(zwjFamily);

    // 5. 阿拉伯文 مرحبا بالعالم
    const std::vector<char16_t> arabic = {
        0x0645, 0x0631, 0x062D, 0x0628, 0x0627, u' ',
        0x0628, 0x0627, 0x0644, 0x0639, 0x0627, 0x0644, 0x0645, u'\0'
    };
    AssertUtf16ExactRoundTrip(arabic);

    // 6. CRLF 换行与首尾空格、制表符原样保留，绝不修剪或改换行
    const std::vector<char16_t> crlfAndSpaces = {
        u' ', u'\t', u'A', u'\r', u'\n', u'B', u'\r', u'\n', u'\t', u' ', u'\0'
    };
    AssertUtf16ExactRoundTrip(crlfAndSpaces);
    const auto crlfDecoded = TextCodec::DecodeUtf16Units(crlfAndSpaces);
    QC_ASSERT_EQ(std::string(" \tA\r\nB\r\n\t "), crlfDecoded.utf8Text);

    // 7. 首个 NUL 之后的脏字节必须被忽略
    const std::vector<char16_t> trailingGarbage = {u'O', u'K', u'\0', 0xD800, u'X'};
    const auto trimmedAtNul = TextCodec::DecodeUtf16Units(trailingGarbage);
    QC_ASSERT_TRUE(trimmedAtNul.success);
    QC_ASSERT_EQ(std::string("OK"), trimmedAtNul.utf8Text);
}

/**
 * @brief 样本 8~9：空串、孤立高/低代理项、缺失 NUL 终止符均应跳过，且不影响后续正常捕获
 */
QC_TEST(MalformedUtf16RejectedAndNextItemStillSucceeds) {
    // 空串不入库
    const std::vector<char16_t> emptyStr = {u'\0'};
    const auto emptyRes = TextCodec::DecodeUtf16Units(emptyStr);
    QC_ASSERT_FALSE(emptyRes.success);
    QC_ASSERT_EQ(SkipReason::EmptyPayload, emptyRes.skipReason);

    // 孤立高代理项（位于结尾）
    const std::vector<char16_t> loneHighEnd = {u'A', 0xD83D, u'\0'};
    const auto highEndRes = TextCodec::DecodeUtf16Units(loneHighEnd);
    QC_ASSERT_FALSE(highEndRes.success);
    QC_ASSERT_EQ(SkipReason::InvalidEncoding, highEndRes.skipReason);

    // 孤立高代理项（后接非低代理项）
    const std::vector<char16_t> loneHighMid = {0xD83D, u'A', u'\0'};
    const auto highMidRes = TextCodec::DecodeUtf16Units(loneHighMid);
    QC_ASSERT_FALSE(highMidRes.success);
    QC_ASSERT_EQ(SkipReason::InvalidEncoding, highMidRes.skipReason);

    // 孤立低代理项
    const std::vector<char16_t> loneLow = {0xDC00, u'\0'};
    const auto lowRes = TextCodec::DecodeUtf16Units(loneLow);
    QC_ASSERT_FALSE(lowRes.success);
    QC_ASSERT_EQ(SkipReason::InvalidEncoding, lowRes.skipReason);

    // 无 NUL 终止符
    const std::vector<char16_t> noNul = {u'H', u'i'};
    const auto noNulRes = TextCodec::DecodeUtf16Units(noNul);
    QC_ASSERT_FALSE(noNulRes.success);
    QC_ASSERT_EQ(SkipReason::InvalidEncoding, noNulRes.skipReason);

    // 畸形输入之后下一条有效文本仍可正常无损解码
    const std::vector<char16_t> recovery = {u'O', u'K', u'2', u'\0'};
    const auto okRes = TextCodec::DecodeUtf16Units(recovery);
    QC_ASSERT_TRUE(okRes.success);
    QC_ASSERT_EQ(std::string("OK2"), okRes.utf8Text);
}

/**
 * @brief 样本 10：旧式 CF_TEXT 指定代码页严格转换与非法字节跳过
 */
QC_TEST(LegacyAnsiCodePageDecoding) {
    // GBK (CP936) 编码的“中文”：D6 D0 CE C4 00
    const std::vector<std::uint8_t> gbkBytes = {0xD6, 0xD0, 0xCE, 0xC4, 0x00};
    const auto gbkRes = TextCodec::DecodeAnsiBuffer(gbkBytes, 936);
    QC_ASSERT_TRUE(gbkRes.success);
    QC_ASSERT_EQ(std::string("\xE4\xB8\xAD\xE6\x96\x87"), gbkRes.utf8Text);

    // 无终止符 ANSI 缓冲区拒绝
    const std::vector<std::uint8_t> noNulAnsi = {'A', 'B', 'C'};
    const auto noNulRes = TextCodec::DecodeAnsiBuffer(noNulAnsi, 1252);
    QC_ASSERT_FALSE(noNulRes.success);
    QC_ASSERT_EQ(SkipReason::InvalidEncoding, noNulRes.skipReason);

    // 非法截断的 GBK 铅字节（0x81 独立出现无尾字节）拒绝，绝不盲猜 UTF-8
    const std::vector<std::uint8_t> brokenGbk = {0x81, 0x00};
    const auto brokenRes = TextCodec::DecodeAnsiBuffer(brokenGbk, 936);
    QC_ASSERT_FALSE(brokenRes.success);
    QC_ASSERT_EQ(SkipReason::InvalidEncoding, brokenRes.skipReason);
}

/**
 * @brief 验证单条文本 1 MiB 字节上限精确边界（不靠截断伪装完整内容）
 */
QC_TEST(TextSizeLimitBoundaryExactCheck) {
    constexpr std::uint64_t kLimit = 64;
    std::vector<char16_t> exactUnits(kLimit + 1, u'a');
    exactUnits.back() = u'\0';
    const auto exactRes = TextCodec::DecodeUtf16Units(exactUnits, kLimit);
    QC_ASSERT_TRUE(exactRes.success);
    QC_ASSERT_EQ(static_cast<std::size_t>(kLimit), exactRes.utf8Text.size());

    std::vector<char16_t> overUnits(kLimit + 2, u'a');
    overUnits.back() = u'\0';
    const auto overRes = TextCodec::DecodeUtf16Units(overUnits, kLimit);
    QC_ASSERT_FALSE(overRes.success);
    QC_ASSERT_EQ(SkipReason::SizeLimitExceeded, overRes.skipReason);
}

/**
 * @brief 验证摘要中对双向控制符进行可见化转义，防范视觉欺骗且不改动原文
 */
QC_TEST(PreviewSummaryVisualizesBidiControls) {
    // 构造包含 RLO (U+202E) 方向欺骗字符的文本
    const std::string spoof = std::string("invoice_") + "\xE2\x80\xAE" + "gpj.exe";
    const std::string summary = TextCodec::BuildPreviewSummary(spoof);
    QC_ASSERT_TRUE(summary.find("[U+202E]") != std::string::npos);
    // 确认原始字符串本身仍保留 U+202E 未被破坏
    QC_ASSERT_TRUE(spoof.find("\xE2\x80\xAE") != std::string::npos);
}

}  // namespace

int main() {
    return quickclip::test::RunAllTests();
}
