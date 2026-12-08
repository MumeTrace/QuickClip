/**
 * @file sha256.h
 * @brief RFC 6234 标准 SHA-256 哈希算法接口
 * @details 纯 C++20 零外部依赖实现，用于计算完整载荷的 32 字节摘要（clip.digest），
 *          支持流式分块更新与一次性缓冲区摘要计算。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "core/models.h"

namespace quickclip::core {

/**
 * @brief 标准 SHA-256 流式摘要计算器
 */
class Sha256 {
public:
    /**
     * @brief 构造并初始化标准 SHA-256 初始哈希向量
     */
    Sha256() noexcept;

    /**
     * @brief 重置内部状态以便复用
     */
    void Reset() noexcept;

    /**
     * @brief 向当前哈希上下文追加任意长度字节块
     *
     * @param data 输入字节视图
     */
    void Update(std::span<const std::uint8_t> data) noexcept;

    /**
     * @brief 向当前哈希上下文追加字符串视图（按原始字节处理）
     *
     * @param text UTF-8 或原始字节视图
     */
    void Update(std::string_view text) noexcept;

    /**
     * @brief 完成填充并输出 32 字节二进制摘要
     *
     * @return Digest256 32 字节 SHA-256 摘要
     */
    Digest256 Finalize() noexcept;

    /**
     * @brief 便捷方法：一次性计算字节切片的 SHA-256 摘要
     *
     * @param data 输入字节切片
     * @return Digest256 32 字节摘要
     */
    static Digest256 Compute(std::span<const std::uint8_t> data) noexcept;

    /**
     * @brief 便捷方法：一次性计算字符串视图的 SHA-256 摘要
     *
     * @param text 输入字节序列
     * @return Digest256 32 字节摘要
     */
    static Digest256 Compute(std::string_view text) noexcept;

    /**
     * @brief 将 32 字节摘要格式化为 64 位小写十六进制字符串（仅用于测试断言，禁止写入生产日志）
     *
     * @param digest 32 字节摘要
     * @return 64 字符小写十六进制文本
     */
    static std::string ToHex(const Digest256& digest);

private:
    /**
     * @brief 处理单个 64 字节（512 位）消息块
     *
     * @param block 指向 64 字节块的指针
     */
    void ProcessBlock(const std::uint8_t block[64]) noexcept;

    /** 8 个 32 位中间哈希状态寄存器 */
    std::uint32_t state_[8]{};
    /** 已处理总比特数 */
    std::uint64_t totalBits_ = 0;
    /** 未满 64 字节的剩余消息缓冲区 */
    std::uint8_t buffer_[64]{};
    /** 当前缓冲区有效字节数 */
    std::size_t bufferLength_ = 0;
};

}  // namespace quickclip::core
