/**
 * @file models.h
 * @brief QuickClip 核心领域数据模型与配置结构定义
 * @details 定义剪贴板记录类型、32 字节 SHA-256 摘要、完整条目、列表摘要、
 *          过滤跳过原因码及应用运行时配置，供存储、剪贴板监听与界面模块共享。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace quickclip::core {

/** 32 字节 SHA-256 二进制摘要类型 */
using Digest256 = std::array<std::uint8_t, 32>;

/** 默认历史条数上限 */
inline constexpr std::uint32_t kDefaultMaxHistoryCount = 500;

/** 默认总缓存上限：256 MiB */
inline constexpr std::uint64_t kDefaultMaxCacheBytes = 256ULL * 1024ULL * 1024ULL;

/** 默认单条文本字节上限：1 MiB */
inline constexpr std::uint64_t kDefaultMaxTextBytes = 1ULL * 1024ULL * 1024ULL;

/** 初始默认单张图片字节上限：32 MiB */
inline constexpr std::uint64_t kDefaultMaxImageBytes = 32ULL * 1024ULL * 1024ULL;

/** 初始默认文件组总字节上限：64 MiB */
inline constexpr std::uint64_t kDefaultMaxFileGroupBytes = 64ULL * 1024ULL * 1024ULL;

/** 默认文件组最多允许包含的文件个数 */
inline constexpr std::uint32_t kDefaultMaxFileGroupCount = 32;

/** 默认单张图片最大允许像素数：3200 万像素 */
inline constexpr std::uint64_t kDefaultMaxImagePixels = 32'000'000ULL;

/** 后台捕获队列默认最大在途字节上限：48 MiB */
inline constexpr std::uint64_t kDefaultMaxQueueBytes = 48ULL * 1024ULL * 1024ULL;

/**
 * @brief 剪贴板记录内容分类，对应数据库 clip.kind 字段
 */
enum class ClipKind {
    /** 纯文本记录 */
    Text = 0,
    /** 图片记录 */
    Image = 1,
    /** 文件与压缩包列表记录 */
    File = 2
};

/**
 * @brief 将记录类型枚举转换为数据库存储字符串
 *
 * @param kind 记录内容分类
 * @return "text" / "image" / "file"
 */
inline const char* ClipKindToDbString(ClipKind kind) noexcept {
    switch (kind) {
        case ClipKind::Text:
            return "text";
        case ClipKind::Image:
            return "image";
        case ClipKind::File:
            return "file";
        default:
            return "text";
    }
}

/**
 * @brief 剪贴板捕获跳过原因码，仅用于脱敏日志与统计计数
 */
enum class SkipReason {
    /** 未跳过，正常处理 */
    None = 0,
    /** 用户手动暂停记录 */
    Paused,
    /** 系统隐私标记 ExcludeClipboardContentFromMonitorProcessing */
    SystemExcludeMonitor,
    /** 系统隐私标记 CanIncludeInClipboardHistory == 0 */
    SystemExcludeHistory,
    /** 系统隐私标记数据结构损坏，按保守原则跳过 */
    CorruptedPrivacyMarker,
    /** 来源进程位于用户排除应用列表 */
    ExcludedApplication,
    /** 严格模式下无法确定来源进程 */
    StrictModeUnknownSource,
    /** 自身回写剪贴板触发的内部更新 */
    SelfWriteSuppressed,
    /** 空文本或空载荷 */
    EmptyPayload,
    /** 超过字节配额上限 */
    SizeLimitExceeded,
    /** 数据编码损坏（如无终止符、孤立代理项、非法字节序列） */
    InvalidEncoding,
    /** 当前阶段暂不支持或无可用格式 */
    UnsupportedFormat,
    /** 策略代次变更（暂停/清空）导致在途任务取消 */
    PolicyEpochChanged,
    /** 读前后剪贴板序列号变化导致旧任务丢弃 */
    SequenceSuperseded,
    /** 后台队列字节达到限流上限 */
    QueueLimitExceeded,
    /** 置顶条目占满上限，无法在不删置顶前提下新增 */
    PinnedQuotaFull
};

/**
 * @brief 将跳过原因码转换为脱敏字符串常量
 *
 * @param reason 跳过原因枚举
 * @return 英文原因码字符串
 */
inline const char* SkipReasonToString(SkipReason reason) noexcept {
    switch (reason) {
        case SkipReason::None:
            return "NONE";
        case SkipReason::Paused:
            return "PAUSED";
        case SkipReason::SystemExcludeMonitor:
            return "SYSTEM_EXCLUDE_MONITOR";
        case SkipReason::SystemExcludeHistory:
            return "SYSTEM_EXCLUDE_HISTORY";
        case SkipReason::CorruptedPrivacyMarker:
            return "CORRUPTED_PRIVACY_MARKER";
        case SkipReason::ExcludedApplication:
            return "EXCLUDED_APPLICATION";
        case SkipReason::StrictModeUnknownSource:
            return "STRICT_MODE_UNKNOWN_SOURCE";
        case SkipReason::SelfWriteSuppressed:
            return "SELF_WRITE_SUPPRESSED";
        case SkipReason::EmptyPayload:
            return "EMPTY_PAYLOAD";
        case SkipReason::SizeLimitExceeded:
            return "SIZE_LIMIT_EXCEEDED";
        case SkipReason::InvalidEncoding:
            return "INVALID_ENCODING";
        case SkipReason::UnsupportedFormat:
            return "UNSUPPORTED_FORMAT";
        case SkipReason::PolicyEpochChanged:
            return "POLICY_EPOCH_CHANGED";
        case SkipReason::SequenceSuperseded:
            return "SEQUENCE_SUPERSEDED";
        case SkipReason::QueueLimitExceeded:
            return "QUEUE_LIMIT_EXCEEDED";
        case SkipReason::PinnedQuotaFull:
            return "PINNED_QUOTA_FULL";
        default:
            return "UNKNOWN";
    }
}

/**
 * @brief 图片或文件关联的受管缓存资源条目，对应数据库 asset 表
 */
struct ClipAsset {
    /** 关联的主记录 ID */
    std::int64_t clipId = 0;
    /** 组内序号（从 0 开始，保留多选顺序） */
    std::uint32_t ordinal = 0;
    /** 受管缓存根目录内的相对路径（如 images/xxxx.png） */
    std::string relpath;
    /** 界面展示名（不可直接作为文件系统路径） */
    std::string displayName;
    /** 载荷格式标识（如 "png" / "dibv5" / "dib"） */
    std::string format;
    /** 载荷字节大小 */
    std::uint64_t bytes = 0;
};

/**
 * @brief 完整的剪贴板记录领域实体
 */
struct ClipItem {
    /** 主键 ID（稳定标识，UI 选区必须绑定此 ID 而非行号） */
    std::int64_t id = 0;
    /** 记录类型 */
    ClipKind kind = ClipKind::Text;
    /** 完整载荷的 32 字节 SHA-256 摘要 */
    Digest256 digest{};
    /** 载荷字节数（文本为 UTF-8 字节数，图片为原编码/位图字节数） */
    std::uint64_t bytes = 0;
    /** 最近一次复制或命中的 UTC 毫秒时间戳 */
    std::int64_t lastMs = 0;
    /** 是否置顶 */
    bool pinned = false;
    /** 纯文本 UTF-8 正文（仅 kind == ClipKind::Text 时有效） */
    std::string body;
    /** 图片或文件关联的受管资源列表（kind != Text 时使用） */
    std::vector<ClipAsset> assets;
    /** 本次捕获对应的系统剪贴板序列号（仅运行时追踪，不入库） */
    std::uint32_t captureSequence = 0;
};

/**
 * @brief 列表分页渲染专用的轻量摘要实体，避免主列表一次性加载全部大文本正文
 */
struct ClipSummary {
    /** 主键 ID */
    std::int64_t id = 0;
    /** 记录类型 */
    ClipKind kind = ClipKind::Text;
    /** 载荷字节数 */
    std::uint64_t bytes = 0;
    /** 最近复制 UTC 毫秒时间戳 */
    std::int64_t lastMs = 0;
    /** 是否置顶 */
    bool pinned = false;
    /** 截断且双向控制符可视化后的列表摘要文本（图片/文件为展示名） */
    std::string previewText;
    /** 首个关联资源的相对缓存路径（图片用于按需加载缩略图） */
    std::string primaryAssetRelpath;
    /** 首个关联资源的格式标识（如 "png" / "dibv5" / "dib" / "archive" / "file"） */
    std::string primaryAssetFormat;
    /** 关联资源总数（文件组用于显示“等 N 个文件”） */
    std::uint32_t assetCount = 0;
    /** 关联缓存文件是否已缺失失效（文件组任意成员缺失即标为 true） */
    bool assetMissing = false;
};

/**
 * @brief 历史存储用量统计信息
 */
struct StorageStats {
    /** 当前总记录条数 */
    std::uint64_t totalCount = 0;
    /** 当前置顶记录条数 */
    std::uint64_t pinnedCount = 0;
    /** 当前已占用载荷字节总数 */
    std::uint64_t totalBytes = 0;
    /** 是否正处于极端异常后的内存临时降级模式 */
    bool memoryFallbackMode = false;
};

/**
 * @brief 界面主题模式
 */
enum class ThemeMode {
    /** 跟随 Windows 系统浅/深色设置 */
    System = 0,
    /** 浅色主题 */
    Light = 1,
    /** 深色主题 */
    Dark = 2
};

/**
 * @brief 主窗口唤出定位策略
 */
enum class WindowPositionMode {
    /** 跟随光标所在位置弹出（靠近边缘先翻转再夹紧） */
    NearCursor = 0,
    /** 在当前显示器工作区内居中弹出 */
    ScreenCenter = 1
};

/**
 * @brief 单个窗口的独立壁纸配置（仅保存受管外观目录内的相对文件名及归一化裁剪参数）
 */
struct WallpaperConfig {
    /** 外观资源目录（appearance/）内的相对文件名，为空表示使用默认纯色背景 */
    std::string fileName;
    /** 归一化水平裁剪中心（[0.0, 1.0]，默认 0.5 居中） */
    float centerX = 0.5f;
    /** 归一化垂直裁剪中心（[0.0, 1.0]，默认 0.5 居中） */
    float centerY = 0.5f;
    /** 缩放倍率（[1.0, 4.0]，默认 1.0 等比覆盖） */
    float zoom = 1.0f;
    /** 增强文字对比度的底色遮罩不透明度（[0.0, 0.85]，默认 0.42） */
    float scrimOpacity = 0.42f;

    bool operator==(const WallpaperConfig& other) const noexcept = default;
};

/**
 * @brief 应用全局运行时配置模型
 */
struct AppConfig {
    /** 历史记录条数上限 */
    std::uint32_t maxHistoryCount = kDefaultMaxHistoryCount;
    /** 缓存与历史总字节配额 */
    std::uint64_t maxCacheBytes = kDefaultMaxCacheBytes;
    /** 单条文本最大允许 UTF-8 字节数 */
    std::uint64_t maxTextBytes = kDefaultMaxTextBytes;
    /** 单张图片最大允许载荷字节数 */
    std::uint64_t maxImageBytes = kDefaultMaxImageBytes;
    /** 单张图片最大允许解码像素总数 */
    std::uint64_t maxImagePixels = kDefaultMaxImagePixels;
    /** 单个文件组最大允许总字节数 */
    std::uint64_t maxFileGroupBytes = kDefaultMaxFileGroupBytes;
    /** 单个文件组最多允许包含的文件数量 */
    std::uint32_t maxFileGroupCount = kDefaultMaxFileGroupCount;
    /** 是否暂停剪贴板监听记录 */
    bool paused = false;
    /** 是否开启严格模式（来源进程不明时跳过捕获） */
    bool strictMode = false;
    /** 是否开启随 Windows 登录自动启动 */
    bool launchAtStartup = false;
    /** 用户排除的来源进程名列表（小写归一化存储，如 "keepass.exe"） */
    std::vector<std::string> excludedApps;
    /** 首选全局唤出热键 */
    std::string primaryHotkey = "Win+V";
    /** 冲突时回退的备用全局热键 */
    std::string fallbackHotkey = "Ctrl+Alt+V";
    /** 界面主题模式（默认跟随系统） */
    ThemeMode themeMode = ThemeMode::System;
    /** 窗口唤出位置策略（默认跟随光标） */
    WindowPositionMode windowPositionMode = WindowPositionMode::NearCursor;
    /** 窗口整体不透明度（0.65 ~ 1.0，1.0 表示关闭透明） */
    float windowOpacity = 1.0f;
    /** 是否启用窗口圆角与阴影 */
    bool enableWindowShadow = true;
    /** 是否启用无边框样式（保留可拖拽顶栏与关闭按钮） */
    bool borderlessWindow = true;
    /** 剪贴板主窗口独立壁纸配置 */
    WallpaperConfig clipboardWallpaper;
    /** 设置中心窗口独立壁纸配置 */
    WallpaperConfig settingsWallpaper;
    /** 受管数据根目录，默认 %AppData%\QuickClip\ */
    std::filesystem::path dataDir;
};

}  // namespace quickclip::core
