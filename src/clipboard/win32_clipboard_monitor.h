/**
 * @file win32_clipboard_monitor.h
 * @brief Win32 剪贴板隐藏消息窗口监听、文本写回与 UIPI 安全自动粘贴模块
 * @details 剪贴板监听与回填模块：
 *          1. 使用 HWND_MESSAGE 隐藏窗口注册 AddClipboardFormatListener，退出时注销；
 *          2. OpenClipboard 失败以 15ms 定时器退避重试至多 5 次，新序列号到达即取消旧重试；
 *          3. 剪贴板锁内仅检查隐私标记、识别格式并拷贝独立快照，RAII 关闭后再交由后台线程解码；
 *          4. 回写文本时先分配可移动内存，附加进程内随机自写标记并核对序列号；
 *          5. 目标窗口消失、切换或受 UIPI 权限隔离时降级为仅写回剪贴板，提示手动粘贴。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <windows.h>

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "clipboard/clipboard_pipeline.h"
#include "clipboard/privacy_policy.h"
#include "modules/file/file_snapshot.h"
#include "modules/image/image_codec.h"

namespace quickclip::clipboard {

/**
 * @brief 写回剪贴板并尝试自动粘贴的最终结果分类
 */
enum class PasteOutcome {
    /** 写回剪贴板失败（保留窗口与选区，不发送粘贴键） */
    WriteFailed = 0,
    /** 已成功写回剪贴板（用户选择了仅复制） */
    CopiedOnly = 1,
    /** 已写回剪贴板并向确认后的目标窗口发送了 Ctrl+V */
    CopiedAndPasteSent = 2,
    /** 已成功写回剪贴板，但因目标窗口失效、切换或 UIPI 权限隔离未发送粘贴键 */
    CopiedManualPasteRequired = 3
};

/**
 * @brief Win32 剪贴板监听与回填管理器
 */
class Win32ClipboardMonitor {
public:
    /**
     * @brief 构造 Win32 剪贴板监听器
     *
     * @param pipeline 后台异步解码与入库管线引用
     * @param policy 隐私策略管理器引用
     */
    Win32ClipboardMonitor(ClipboardPipeline& pipeline, PrivacyPolicy& policy);

    /**
     * @brief 析构并确保注销监听与销毁隐藏窗口
     */
    ~Win32ClipboardMonitor();

    Win32ClipboardMonitor(const Win32ClipboardMonitor&) = delete;
    Win32ClipboardMonitor& operator=(const Win32ClipboardMonitor&) = delete;

    /**
     * @brief 创建隐藏消息窗口并注册系统剪贴板监听
     *
     * @param instance 当前应用 HINSTANCE
     * @param maxTextBytes 单条文本最大允许字节数（用于锁内粗略长度保护）
     * @param maxImageBytes 单张图片最大允许载荷字节数
     * @param maxFileGroupCount 单个文件组允许的最大文件个数
     * @return true 初始化成功；false 注册失败
     */
    bool Start(HINSTANCE instance,
               std::uint64_t maxTextBytes,
               std::uint64_t maxImageBytes = core::kDefaultMaxImageBytes,
               std::uint32_t maxFileGroupCount = core::kDefaultMaxFileGroupCount);

    /**
     * @brief 注册外部剪贴板变更通知回调（用于释放之前写回的活跃受管快照延后回收保护）
     *
     * @param callback 回调函数
     */
    void SetExternalClipboardChangeCallback(std::function<void()> callback);

    /**
     * @brief 停止监听并取消所有在途重试定时器，然后销毁隐藏消息窗口
     */
    void Stop();

    /**
     * @brief 更新单条文本、图片与文件组限额（用于锁内快速越界防护）
     *
     * @param maxTextBytes 单条文本最大 UTF-8 字节数
     * @param maxImageBytes 单张图片最大载荷字节数
     * @param maxFileGroupCount 单个文件组最大文件数量
     */
    void SetLimits(std::uint64_t maxTextBytes,
                   std::uint64_t maxImageBytes,
                   std::uint32_t maxFileGroupCount = core::kDefaultMaxFileGroupCount) noexcept;

    /**
     * @brief 将 UTF-8 纯文本写回系统剪贴板，并按需在安全前提下向目标窗口发送 Ctrl+V
     *
     * @param utf8Text 待写回的完整 UTF-8 原文
     * @param targetWindow 唤出前记录的前台目标窗口句柄（可为 nullptr）
     * @param autoPaste true 尝试自动粘贴；false 仅复制写回
     * @return PasteOutcome 写回与粘贴结果（区分已发送粘贴与需手动粘贴）
     */
    PasteOutcome WriteTextAndOptionallyPaste(std::string_view utf8Text,
                                             HWND targetWindow,
                                             bool autoPaste);

    /**
     * @brief 将受管原图载荷无损写回系统剪贴板，并按需在安全前提下向目标窗口发送 Ctrl+V
     * @details 原生 PNG 写回时同时保留原 PNG 字节流并生成兼容 CF_DIB；若兼容转换失败则不伪造成功。
     *
     * @param rawBytes 原始 PNG 或 DIBV5 / DIB 字节流
     * @param format 原始图片载荷格式
     * @param targetWindow 唤出前记录的前台目标窗口句柄（可为 nullptr）
     * @param autoPaste true 尝试自动粘贴；false 仅复制写回
     * @return PasteOutcome 写回与粘贴结果
     */
    PasteOutcome WriteImageAndOptionallyPaste(std::span<const std::uint8_t> rawBytes,
                                              modules::image::ImagePayloadFormat format,
                                              HWND targetWindow,
                                              bool autoPaste);

    /**
     * @brief 将受管文件快照路径列表以 CF_HDROP 写回系统剪贴板，仅声明复制语义并按需自动粘贴
     *
     * @param snapshotPaths 受管缓存快照完整宽字符路径列表（按组内顺序排列）
     * @param targetWindow 唤出前记录的前台目标窗口句柄（可为 nullptr）
     * @param autoPaste true 尝试自动粘贴；false 仅复制写回
     * @return PasteOutcome 写回与粘贴结果
     */
    PasteOutcome WriteFilesAndOptionallyPaste(const std::vector<std::wstring>& snapshotPaths,
                                              HWND targetWindow,
                                              bool autoPaste);

    /**
     * @brief 判断指定窗口所属进程是否具有比当前进程更高的完整性级别（UIPI 检测）
     *
     * @param targetWindow 目标窗口句柄
     * @return true 目标窗口受 UIPI 隔离（例如管理员权限窗口）
     */
    static bool IsWindowElevatedComparedToSelf(HWND targetWindow) noexcept;

private:
    /** OpenClipboard 重试定时器 ID */
    static constexpr UINT_PTR kRetryTimerId = 1001;
    /** 每次重试退避间隔（毫秒） */
    static constexpr UINT kRetryIntervalMs = 15;
    /** 单次序列号最大重试次数 */
    static constexpr int kMaxRetryCount = 5;

    /**
     * @brief 隐藏消息窗口过程入口
     */
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    /**
     * @brief 实例级消息分发处理函数
     */
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    /**
     * @brief 响应 WM_CLIPBOARDUPDATE 通知并调度即时捕获或定时器重试
     */
    void OnClipboardUpdate();

    /**
     * @brief 响应重试定时器回调，超过重试上限后记录警告并放弃
     */
    void OnRetryTimer();

    /**
     * @brief 尝试在剪贴板锁内读取隐私标记与独立文本快照并投递后台管线
     *
     * @param expectedSeq 期望捕获的序列号
     * @return true 已完成捕获或明确跳过；false OpenClipboard 占用失败需要退避重试
     */
    bool TryCaptureSnapshot(DWORD expectedSeq);

    /**
     * @brief 读取当前剪贴板拥有者窗口所属进程文件名（不使用前台窗口猜测）
     *
     * @return std::string 进程名（UTF-8）；无法确定时返回空字符串
     */
    static std::string QueryClipboardOwnerProcessName();

    /**
     * @brief 在已持有剪贴板锁前提下读取所有系统隐私标记
     *
     * @return PrivacyMarkerSnapshot 系统标记快照
     */
    PrivacyMarkerSnapshot ReadPrivacyMarkersLocked() const;

    /**
     * @brief 在已持有剪贴板锁前提下读取本进程自定义自写标记
     *
     * @return std::optional<std::uint64_t> 存在且长度合法时返回 64 位 token
     */
    std::optional<std::uint64_t> ReadSelfWriteMarkerLocked() const;

    /**
     * @brief 解析 CF_LOCALE 句柄对应的 ANSI 代码页
     *
     * @return std::uint32_t Windows 代码页编号（无法获取时回退系统默认 ACP）
     */
    static std::uint32_t ResolveClipboardAnsiCodePageLocked() noexcept;

    /**
     * @brief 向当前已确认焦点的前台窗口发送 Ctrl+V 模拟按键
     *
     * @return true SendInput 全部事件投递成功；false 投递被拦截或失败
     */
    static bool SendCtrlVInput() noexcept;

    /**
     * @brief 根据目标窗口状态与 UIPI 权限决定是否发送 Ctrl+V 自动粘贴
     */
    static PasteOutcome DispatchAutoPaste(HWND targetWindow) noexcept;

    /** 后台捕获管线引用 */
    ClipboardPipeline& pipeline_;
    /** 隐私策略引用 */
    PrivacyPolicy& policy_;
    /** 一次性自写抑制守卫 */
    SelfWriteGuard selfWriteGuard_;

    /** 隐藏消息窗口句柄 */
    HWND hwnd_ = nullptr;
    /** 当前应用模块句柄 */
    HINSTANCE instance_ = nullptr;
    /** 是否已成功注册剪贴板监听 */
    bool listenerRegistered_ = false;
    /** 单条文本字节上限 */
    std::uint64_t maxTextBytes_ = core::kDefaultMaxTextBytes;
    /** 单张图片载荷字节上限 */
    std::uint64_t maxImageBytes_ = core::kDefaultMaxImageBytes;
    /** 单个文件组最多允许的文件数量 */
    std::uint32_t maxFileGroupCount_ = core::kDefaultMaxFileGroupCount;
    /** 外部剪贴板变更时的回调（用于释放旧活跃文件快照保护） */
    std::function<void()> onExternalClipboardChange_;

    /** 注册后的系统隐私格式、图片格式、拖拽效果与自写标记格式 ID */
    UINT fmtExcludeMonitor_ = 0;
    UINT fmtIncludeHistory_ = 0;
    UINT fmtCloudUpload_ = 0;
    UINT fmtPng_ = 0;
    UINT fmtMimePng_ = 0;
    UINT fmtPreferredDropEffect_ = 0;
    UINT fmtSelfMarker_ = 0;

    /** 最近一次已处理完成的系统剪贴板序列号 */
    DWORD lastProcessedSeq_ = 0;
    /** 当前正在等待退避重试的序列号 */
    DWORD pendingRetrySeq_ = 0;
    /** 当前序列号已消耗的重试次数 */
    int retryCount_ = 0;
};

}  // namespace quickclip::clipboard
