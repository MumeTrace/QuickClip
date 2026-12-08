/**
 * @file sha256.cpp
 * @brief RFC 6234 标准 SHA-256 算法实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "core/sha256.h"

#include <cstring>

namespace quickclip::core {

namespace {

/** SHA-256 64 轮常量表（前 64 个素数立方根的小数部分前 32 位） */
constexpr std::uint32_t kRoundConstants[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

/**
 * @brief 32 位循环右移辅助函数
 *
 * @param value 待移位的 32 位无符号整数
 * @param bits 移位位数（范围 1..31）
 * @return 循环右移后的结果
 */
constexpr std::uint32_t RotateRight(std::uint32_t value, std::uint32_t bits) noexcept {
    return (value >> bits) | (value << (32U - bits));
}

}  // namespace

Sha256::Sha256() noexcept {
    Reset();
}

void Sha256::Reset() noexcept {
    // 标准 SHA-256 初始向量（前 8 个素数平方根的小数部分前 32 位）
    state_[0] = 0x6a09e667U;
    state_[1] = 0xbb67ae85U;
    state_[2] = 0x3c6ef372U;
    state_[3] = 0xa54ff53aU;
    state_[4] = 0x510e527fU;
    state_[5] = 0x9b05688cU;
    state_[6] = 0x1f83d9abU;
    state_[7] = 0x5be0cd19U;
    totalBits_ = 0;
    bufferLength_ = 0;
}

void Sha256::Update(std::span<const std::uint8_t> data) noexcept {
    const std::uint8_t* ptr = data.data();
    std::size_t remaining = data.size();

    while (remaining > 0) {
        // 先补齐未满 64 字节的残留缓冲区
        if (bufferLength_ > 0 || remaining < 64) {
            const std::size_t toCopy = (64 - bufferLength_ < remaining) ? (64 - bufferLength_) : remaining;
            std::memcpy(buffer_ + bufferLength_, ptr, toCopy);
            bufferLength_ += toCopy;
            ptr += toCopy;
            remaining -= toCopy;

            if (bufferLength_ == 64) {
                ProcessBlock(buffer_);
                totalBits_ += 512ULL;
                bufferLength_ = 0;
            }
        } else {
            // 整块 64 字节直接压缩，避免多余拷贝
            ProcessBlock(ptr);
            totalBits_ += 512ULL;
            ptr += 64;
            remaining -= 64;
        }
    }
}

void Sha256::Update(std::string_view text) noexcept {
    Update(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

Digest256 Sha256::Finalize() noexcept {
    totalBits_ += static_cast<std::uint64_t>(bufferLength_) * 8ULL;

    // 写入标准填充字节 0x80
    buffer_[bufferLength_++] = 0x80U;

    // 若剩余空间不足以放下 8 字节大端长度，则先补零并压缩当前块
    if (bufferLength_ > 56) {
        std::memset(buffer_ + bufferLength_, 0, 64 - bufferLength_);
        ProcessBlock(buffer_);
        bufferLength_ = 0;
    }

    std::memset(buffer_ + bufferLength_, 0, 56 - bufferLength_);

    // 以大端序写入消息总比特长度
    for (int i = 0; i < 8; ++i) {
        buffer_[63 - i] = static_cast<std::uint8_t>((totalBits_ >> (i * 8)) & 0xFFU);
    }
    ProcessBlock(buffer_);

    // 将 8 个 32 位状态寄存器按大端序输出为 32 字节摘要
    Digest256 digest{};
    for (std::size_t i = 0; i < 8; ++i) {
        digest[i * 4 + 0] = static_cast<std::uint8_t>((state_[i] >> 24U) & 0xFFU);
        digest[i * 4 + 1] = static_cast<std::uint8_t>((state_[i] >> 16U) & 0xFFU);
        digest[i * 4 + 2] = static_cast<std::uint8_t>((state_[i] >> 8U) & 0xFFU);
        digest[i * 4 + 3] = static_cast<std::uint8_t>(state_[i] & 0xFFU);
    }
    return digest;
}

Digest256 Sha256::Compute(std::span<const std::uint8_t> data) noexcept {
    Sha256 hasher;
    hasher.Update(data);
    return hasher.Finalize();
}

Digest256 Sha256::Compute(std::string_view text) noexcept {
    Sha256 hasher;
    hasher.Update(text);
    return hasher.Finalize();
}

std::string Sha256::ToHex(const Digest256& digest) {
    static constexpr char kHexDigits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (std::uint8_t byte : digest) {
        hex.push_back(kHexDigits[(byte >> 4U) & 0x0FU]);
        hex.push_back(kHexDigits[byte & 0x0FU]);
    }
    return hex;
}

void Sha256::ProcessBlock(const std::uint8_t block[64]) noexcept {
    std::uint32_t w[64]{};

    // 将前 16 个 32 位大端字装入消息调度数组
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<std::uint32_t>(block[i * 4 + 0]) << 24U) |
               (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16U) |
               (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8U) |
               static_cast<std::uint32_t>(block[i * 4 + 3]);
    }

    // 扩展生成剩余 48 个消息调度字
    for (int i = 16; i < 64; ++i) {
        const std::uint32_t s0 = RotateRight(w[i - 15], 7) ^ RotateRight(w[i - 15], 18) ^ (w[i - 15] >> 3U);
        const std::uint32_t s1 = RotateRight(w[i - 2], 17) ^ RotateRight(w[i - 2], 19) ^ (w[i - 2] >> 10U);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    // 执行 64 轮主压缩循环
    for (int i = 0; i < 64; ++i) {
        const std::uint32_t S1 = RotateRight(e, 6) ^ RotateRight(e, 11) ^ RotateRight(e, 25);
        const std::uint32_t ch = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + S1 + ch + kRoundConstants[i] + w[i];
        const std::uint32_t S0 = RotateRight(a, 2) ^ RotateRight(a, 13) ^ RotateRight(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = S0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

}  // namespace quickclip::core
