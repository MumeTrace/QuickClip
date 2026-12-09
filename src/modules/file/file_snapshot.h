/**
 * @file file_snapshot.h
 * @brief 文件与压缩包校验、受管快照流式复制、组摘要计算及 DROPFILES 构造模块
 * @details 负责：
 *          1. 校验本地普通文件路径（跳过目录、网络路径、虚拟路径与重解析点）；
 *          2. 在文件数量与总字节双限额内流式复制到受管缓存，复制前后核对文件身份、大小与修改时间；
 *          3. 任一成员失败立即清理整组临时文件，不产生半组记录，不修改源文件；
 *          4. 按组内顺序计算文件组 SHA-256 摘要，并构造宽字符 DROPFILES 写回缓冲。
 * @author MumeTrace
 * @date 2026-12-09
 */

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/models.h"

namespace quickclip::modules::file {

/**
 * @brief 单个已暂存到受管缓存的文件成员信息
 */
struct StagedFileMember {
    /** 组内顺序索引（从 0 开始） */
    std::uint32_t ordinal = 0;
    /** 受管缓存根目录内相对路径（files/<group>/<ordinal>/<filename>） */
    std::string relpath;
    /** 原始文件名（UTF-8，用于界面展示） */
    std::string displayName;
    /** 分类标识："archive"（压缩包）或 "file"（普通文件） */
    std::string format;
    /** 文件字节大小（支持 0 字节文件） */
    std::uint64_t bytes = 0;
    /** 单文件内容的 SHA-256 摘要 */
    core::Digest256 contentDigest{};
    /** 仅在内存降级模式下使用的原始字节缓冲 */
    std::vector<std::uint8_t> memoryBytes;
};

/**
 * @brief 整组文件暂存完成后的完整结果
 */
struct StagedFileGroup {
    /** 是否整组成功暂存 */
    bool success = false;
    /** 失败或跳过原因码 */
    core::SkipReason skipReason = core::SkipReason::None;
    /** 是否遇到磁盘空间不足 */
    bool diskFull = false;
    /** 整组受管目录相对路径（files/<groupId>，用于失败回滚清理） */
    std::string groupRelDir;
    /** 整组组合摘要（包含成员顺序、原文件名、大小与单文件内容摘要） */
    core::Digest256 groupDigest{};
    /** 整组总字节数 */
    std::uint64_t totalBytes = 0;
    /** 组内全部成员列表（按 ordinal 升序） */
    std::vector<StagedFileMember> members;
};

/**
 * @brief 文件与压缩包快照及剪贴板格式工具类
 */
class FileSnapshot {
public:
    /**
     * @brief 判断路径是否为网络路径（UNC）或虚拟/设备路径
     *
     * @param path 宽字符路径
     * @return true 属于网络路径、虚拟路径或非本地绝对路径
     */
    static bool IsNetworkOrUnsupportedPath(std::wstring_view path) noexcept;

    /**
     * @brief 根据文件扩展名判断是否为常见压缩包（仅用于分类展示，不解包）
     *
     * @param fileNameUtf8 文件名（UTF-8）
     * @return true 压缩包类型
     */
    static bool IsArchiveFileName(std::string_view fileNameUtf8) noexcept;

    /**
     * @brief 将一组源文件路径校验并流式复制到受管缓存目录（或内存降级缓冲）
     * @details 任一成员非法、被占用、复制期间大小或修改时间变更、或超限额时，
     *          立即清理整组已创建的临时文件并返回失败，不修改源文件。
     *
     * @param sourcePaths 从 CF_HDROP 提取的源文件路径列表（保留原顺序）
     * @param cacheRoot 受管缓存根目录（%AppData%\QuickClip\cache），内存模式下可为空
     * @param memoryFallbackMode true 存入内存缓冲；false 写入受管磁盘缓存
     * @param maxFileCount 允许的最大文件个数（默认 32）
     * @param maxGroupBytes 允许的文件组最大总字节数（默认 64 MiB）
     * @return StagedFileGroup 暂存结果
     */
    static StagedFileGroup StageGroup(const std::vector<std::wstring>& sourcePaths,
                                      const std::filesystem::path& cacheRoot,
                                      bool memoryFallbackMode,
                                      std::uint32_t maxFileCount = core::kDefaultMaxFileGroupCount,
                                      std::uint64_t maxGroupBytes = core::kDefaultMaxFileGroupBytes);

    /**
     * @brief 构造宽字符 Win32 DROPFILES 内存块（路径以 NUL 分隔、末尾双 NUL）
     *
     * @param paths 待写入剪贴板的受管快照完整路径列表
     * @return std::optional<std::vector<std::uint8_t>> 成功返回可直接拷贝进 HGLOBAL 的字节块
     */
    static std::optional<std::vector<std::uint8_t>> BuildWideDropFilesBuffer(
        const std::vector<std::wstring>& paths);

    /**
     * @brief 解析宽字符 DROPFILES 内存块为路径列表（供校验与单元测试使用）
     *
     * @param rawBytes DROPFILES 原始字节视图
     * @return std::optional<std::vector<std::wstring>> 合法时返回路径列表，畸形数据返回空
     */
    static std::optional<std::vector<std::wstring>> ParseWideDropFilesBuffer(
        std::span<const std::uint8_t> rawBytes);

    /**
     * @brief 构造文件组列表摘要标题（如 "archive.zip" 或 "report.pdf 等 3 个文件"）
     *
     * @param firstDisplayName 首个文件展示名
     * @param fileCount 组内总文件数
     * @return std::string 展示标题
     */
    static std::string BuildGroupSummaryTitle(std::string_view firstDisplayName, std::uint32_t fileCount);

    /**
     * @brief 将宽字符路径或文件名转换为 UTF-8 字符串
     *
     * @param wide 宽字符文本
     * @return std::string UTF-8 文本
     */
    static std::string WideToUtf8(std::wstring_view wide);

    /**
     * @brief 将 UTF-8 字符串转换为宽字符字符串
     *
     * @param utf8 UTF-8 文本
     * @return std::wstring 宽字符文本
     */
    static std::wstring Utf8ToWide(std::string_view utf8);
};

}  // namespace quickclip::modules::file
