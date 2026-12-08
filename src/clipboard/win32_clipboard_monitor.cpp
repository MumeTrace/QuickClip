/**
 * @file win32_clipboard_monitor.cpp
 * @brief Win32 剪贴板隐藏消息窗口监听、文本写回与 UIPI 安全自动粘贴实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "clipboard/win32_clipboard_monitor.h"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <thread>
#include <vector>

#include "core/exceptions.h"
#include "core/logger.h"
#include "modules/text/text_codec.h"

namespace quickclip::clipboard {

namespace {

/** 隐藏消息窗口类名 */
constexpr wchar_t kMonitorWindowClassName[] = L"QuickClipClipboardMonitorWindow";

/**
 * @brief OpenClipboard / CloseClipboard RAII 守卫，确保锁内异常也能立即释放系统剪贴板
 */
class ClipboardLockGuard {
public:
    explicit ClipboardLockGuard(HWND owner) noexcept {
        locked_ = (OpenClipboard(owner) != FALSE);
    }

    ~ClipboardLockGuard() {
        if (locked_) {
            CloseClipboard();
        }
    }

    ClipboardLockGuard(const ClipboardLockGuard&) = delete;
    ClipboardLockGuard& operator=(const ClipboardLockGuard&) = delete;

    bool IsLocked() const noexcept { return locked_; }

private:
    bool locked_ = false;
};

/**
 * @brief HGLOBAL 局部所有权守卫，在 SetClipboardData 接管前负责安全释放
 */
class GlobalMemGuard {
public:
    explicit GlobalMemGuard(HGLOBAL handle = nullptr) noexcept : handle_(handle) {}
    ~GlobalMemGuard() {
        if (handle_ != nullptr) {
            GlobalFree(handle_);
        }
    }

    GlobalMemGuard(const GlobalMemGuard&) = delete;
    GlobalMemGuard& operator=(const GlobalMemGuard&) = delete;

    HGLOBAL Get() const noexcept { return handle_; }

    /**
     * @brief 释放当前托管句柄并接管新句柄
     *
     * @param newHandle 新的可移动内存句柄
     */
    void Reset(HGLOBAL newHandle = nullptr) noexcept {
        if (handle_ != nullptr) {
            GlobalFree(handle_);
        }
        handle_ = newHandle;
    }

    /**
     * @brief 释放所有权（仅在 SetClipboardData 返回成功后调用）
     */
    HGLOBAL Release() noexcept {
        HGLOBAL temp = handle_;
        handle_ = nullptr;
        return temp;
    }

private:
    HGLOBAL handle_ = nullptr;
};

/**
 * @brief 获取当前 UTC 毫秒时间戳
 *
 * @return std::int64_t 自 Unix 纪元起的毫秒数
 */
std::int64_t CurrentUtcMillis() noexcept {
    const auto now = std::chrono::system_clock::now();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
}

/**
 * @brief 将 UTF-16 宽字符串转换为 UTF-8（仅用于短进程名转换）
 *
 * @param wide 宽字符串
 * @return UTF-8 字符串
 */
std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int sizeNeeded = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (sizeNeeded <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(sizeNeeded), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), sizeNeeded, nullptr, nullptr);
    return utf8;
}

/**
 * @brief 读取指定进程句柄的完整性级别 RID（如 SECURITY_MANDATORY_MEDIUM_RID / HIGH_RID）
 *
 * @param processHandle 进程句柄
 * @param outIntegrityRid 输出完整性级别 RID
 * @return true 查询成功
 */
bool QueryProcessIntegrityRid(HANDLE processHandle, DWORD& outIntegrityRid) noexcept {
    HANDLE token = nullptr;
    if (!OpenProcessToken(processHandle, TOKEN_QUERY, &token) || token == nullptr) {
        return false;
    }

    DWORD requiredBytes = 0;
    GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &requiredBytes);
    if (requiredBytes == 0) {
        CloseHandle(token);
        return false;
    }

    std::vector<std::uint8_t> buffer(requiredBytes);
    const BOOL ok = GetTokenInformation(
        token, TokenIntegrityLevel, buffer.data(), requiredBytes, &requiredBytes);
    CloseHandle(token);
    if (!ok) {
        return false;
    }

    const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data());
    if (label->Label.Sid == nullptr) {
        return false;
    }
    const PUCHAR subAuthCount = GetSidSubAuthorityCount(label->Label.Sid);
    if (subAuthCount == nullptr || *subAuthCount == 0) {
        return false;
    }
    const PDWORD ridPtr = GetSidSubAuthority(label->Label.Sid, static_cast<DWORD>(*subAuthCount - 1));
    if (ridPtr == nullptr) {
        return false;
    }
    outIntegrityRid = *ridPtr;
    return true;
}

}  // namespace

Win32ClipboardMonitor::Win32ClipboardMonitor(ClipboardPipeline& pipeline, PrivacyPolicy& policy)
    : pipeline_(pipeline), policy_(policy) {}

Win32ClipboardMonitor::~Win32ClipboardMonitor() {
    Stop();
}

bool Win32ClipboardMonitor::Start(HINSTANCE instance, std::uint64_t maxTextBytes) {
    if (hwnd_ != nullptr) {
        return true;
    }

    instance_ = instance;
    maxTextBytes_ = maxTextBytes;

    // 预注册 Windows 标准隐私标记格式与进程内自写标记格式
    fmtExcludeMonitor_ = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    fmtIncludeHistory_ = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    fmtCloudUpload_ = RegisterClipboardFormatW(L"CanUploadClipboardContentToCloud");
    fmtPng_ = RegisterClipboardFormatW(L"PNG");
    fmtSelfMarker_ = RegisterClipboardFormatW(L"QuickClip.InternalWriteMarker");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = &Win32ClipboardMonitor::WindowProc;
    wc.hInstance = instance_;
    wc.lpszClassName = kMonitorWindowClassName;

    // 忽略“已注册同名窗口类”错误，兼容重启监听场景
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    hwnd_ = CreateWindowExW(
        0,
        kMonitorWindowClassName,
        L"QuickClipClipboardMonitor",
        0,
        0,
        0,
        0,
        0,
        HWND_MESSAGE,
        nullptr,
        instance_,
        this);

    if (hwnd_ == nullptr) {
        return false;
    }

    // 记录启动时刻的序列号，避免启动瞬间将旧系统剪贴板当作新增复制
    lastProcessedSeq_ = GetClipboardSequenceNumber();

    if (!AddClipboardFormatListener(hwnd_)) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        return false;
    }

    listenerRegistered_ = true;
    core::Logger::Instance().Log(core::LogLevel::Info, {"clipboard", "LISTENER_STARTED", -1, 1});
    return true;
}

void Win32ClipboardMonitor::Stop() {
    if (hwnd_ == nullptr) {
        return;
    }

    // 严格遵守退出顺序：先注销剪贴板监听，再取消在途重试定时器，最后销毁隐藏窗口
    if (listenerRegistered_) {
        RemoveClipboardFormatListener(hwnd_);
        listenerRegistered_ = false;
    }
    KillTimer(hwnd_, kRetryTimerId);
    pendingRetrySeq_ = 0;
    retryCount_ = 0;

    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    core::Logger::Instance().Log(core::LogLevel::Info, {"clipboard", "LISTENER_STOPPED", -1, 1});
}

void Win32ClipboardMonitor::SetMaxTextBytes(std::uint64_t maxTextBytes) noexcept {
    maxTextBytes_ = maxTextBytes;
}

LRESULT CALLBACK Win32ClipboardMonitor::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Win32ClipboardMonitor* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* createStruct = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<Win32ClipboardMonitor*>(createStruct->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<Win32ClipboardMonitor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self != nullptr) {
        return self->HandleMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT Win32ClipboardMonitor::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    try {
        switch (msg) {
            case WM_CLIPBOARDUPDATE:
                OnClipboardUpdate();
                return 0;
            case WM_TIMER:
                if (wParam == kRetryTimerId) {
                    OnRetryTimer();
                    return 0;
                }
                break;
            default:
                break;
        }
    } catch (const core::QuickClipException& ex) {
        core::Logger::Instance().Log(
            core::LogLevel::Error,
            {"clipboard", core::ErrorCodeToString(ex.Code()), -1, 1});
    } catch (...) {
        core::Logger::Instance().Log(
            core::LogLevel::Error,
            {"clipboard", "UNEXPECTED_MONITOR_EXCEPTION", -1, 1});
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void Win32ClipboardMonitor::OnClipboardUpdate() {
    const DWORD currentSeq = GetClipboardSequenceNumber();

    // 按序列号合并重复到达的剪贴板变更通知
    if (currentSeq == lastProcessedSeq_) {
        return;
    }

    // 新序列号到达时立即取消旧序列号的退避重试，防止旧任务延迟覆盖新内容
    if (pendingRetrySeq_ != 0 && pendingRetrySeq_ != currentSeq) {
        KillTimer(hwnd_, kRetryTimerId);
        pendingRetrySeq_ = 0;
        retryCount_ = 0;
    }

    if (!TryCaptureSnapshot(currentSeq)) {
        pendingRetrySeq_ = currentSeq;
        retryCount_ = 1;
        SetTimer(hwnd_, kRetryTimerId, kRetryIntervalMs, nullptr);
    }
}

void Win32ClipboardMonitor::OnRetryTimer() {
    KillTimer(hwnd_, kRetryTimerId);
    const DWORD latestSeq = GetClipboardSequenceNumber();

    if (latestSeq == lastProcessedSeq_) {
        pendingRetrySeq_ = 0;
        retryCount_ = 0;
        return;
    }

    // 若等待期间已有更新序列号，重置重试计数并改捕最新序列号
    if (latestSeq != pendingRetrySeq_) {
        pendingRetrySeq_ = latestSeq;
        retryCount_ = 0;
    }

    if (TryCaptureSnapshot(pendingRetrySeq_)) {
        pendingRetrySeq_ = 0;
        retryCount_ = 0;
        return;
    }

    if (retryCount_ < kMaxRetryCount) {
        ++retryCount_;
        SetTimer(hwnd_, kRetryTimerId, kRetryIntervalMs, nullptr);
        return;
    }

    // 达到重试上限仍被其他程序独占，记录 ClipboardBusy 警告并跳过本次捕获
    pendingRetrySeq_ = 0;
    retryCount_ = 0;
    core::Logger::Instance().Log(
        core::LogLevel::Warn,
        {"clipboard", core::ErrorCodeToString(core::ErrorCode::ClipboardBusy), -1, kMaxRetryCount});
}

bool Win32ClipboardMonitor::TryCaptureSnapshot(DWORD expectedSeq) {
    const std::uint64_t captureEpoch = policy_.CurrentEpoch();

    // 先检查全局暂停开关，已暂停时无需争抢系统剪贴板锁
    if (policy_.IsPaused()) {
        lastProcessedSeq_ = expectedSeq;
        policy_.RecordSkip(core::SkipReason::Paused);
        return true;
    }

    ClipboardLockGuard lock(hwnd_);
    if (!lock.IsLocked()) {
        return false;
    }

    const DWORD seqBefore = GetClipboardSequenceNumber();

    // 1. 核对进程内自写一次性抑制标记与系统隐私标记
    const auto selfMarker = ReadSelfWriteMarkerLocked();
    CapturePolicyContext policyCtx;
    policyCtx.isSelfWrite = selfWriteGuard_.TryConsumeSuppression(selfMarker, seqBefore);
    policyCtx.markers = ReadPrivacyMarkersLocked();
    policyCtx.ownerProcessName = QueryClipboardOwnerProcessName();

    const core::SkipReason skipReason = policy_.Evaluate(policyCtx);
    if (skipReason != core::SkipReason::None) {
        lastProcessedSeq_ = seqBefore;
        policy_.RecordSkip(skipReason);
        return true;
    }

    // 2. 格式优先级判定：第二阶段对文件与原生图片仅做识别并跳过，不误将其当普通文本
    const bool hasFileDrop = (IsClipboardFormatAvailable(CF_HDROP) != FALSE);
    const bool hasNativeImage =
        (fmtPng_ != 0 && IsClipboardFormatAvailable(fmtPng_) != FALSE) ||
        (IsClipboardFormatAvailable(CF_DIBV5) != FALSE) ||
        (IsClipboardFormatAvailable(CF_DIB) != FALSE);
    if (hasFileDrop || hasNativeImage) {
        lastProcessedSeq_ = seqBefore;
        policy_.RecordSkip(core::SkipReason::UnsupportedFormat);
        return true;
    }

    // 3. 优先提取 CF_UNICODETEXT，其次降级提取旧式 CF_TEXT + CF_LOCALE 代码页
    TextCaptureTask task;
    task.sequenceNumber = seqBefore;
    task.policyEpoch = captureEpoch;
    task.capturedMs = CurrentUtcMillis();

    UINT chosenFormat = 0;
    if (IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE) {
        chosenFormat = CF_UNICODETEXT;
        task.encoding = RawTextEncoding::Utf16;
    } else if (IsClipboardFormatAvailable(CF_TEXT) != FALSE) {
        chosenFormat = CF_TEXT;
        task.encoding = RawTextEncoding::Ansi;
        task.codePage = ResolveClipboardAnsiCodePageLocked();
    } else {
        lastProcessedSeq_ = seqBefore;
        policy_.RecordSkip(core::SkipReason::UnsupportedFormat);
        return true;
    }

    HANDLE hData = GetClipboardData(chosenFormat);
    if (hData == nullptr) {
        lastProcessedSeq_ = seqBefore;
        policy_.RecordSkip(core::SkipReason::InvalidEncoding);
        core::Logger::Instance().Log(
            core::LogLevel::Debug,
            {"clipboard", core::ErrorCodeToString(core::ErrorCode::InvalidClipboardData), -1, 0});
        return true;
    }

    const SIZE_T rawSize = GlobalSize(hData);
    if (rawSize == 0) {
        lastProcessedSeq_ = seqBefore;
        policy_.RecordSkip(core::SkipReason::EmptyPayload);
        return true;
    }

    // 分配独立快照前先检查长度上界，防止极端大块耗尽内存
    const std::uint64_t rawUpperLimit = (task.encoding == RawTextEncoding::Utf16)
                                            ? (maxTextBytes_ * 4ULL + sizeof(char16_t))
                                            : (maxTextBytes_ * 4ULL + 1ULL);
    if (static_cast<std::uint64_t>(rawSize) > rawUpperLimit) {
        lastProcessedSeq_ = seqBefore;
        policy_.RecordSkip(core::SkipReason::SizeLimitExceeded);
        return true;
    }

    const void* lockedPtr = GlobalLock(hData);
    if (lockedPtr == nullptr) {
        lastProcessedSeq_ = seqBefore;
        policy_.RecordSkip(core::SkipReason::InvalidEncoding);
        return true;
    }

    task.rawBytes.resize(static_cast<std::size_t>(rawSize));
    std::memcpy(task.rawBytes.data(), lockedPtr, static_cast<std::size_t>(rawSize));
    GlobalUnlock(hData);

    // 读前后序列号校验：若期间系统剪贴板再次变更，立即丢弃旧快照
    const DWORD seqAfter = GetClipboardSequenceNumber();
    if (seqAfter != seqBefore) {
        policy_.RecordSkip(core::SkipReason::SequenceSuperseded);
        return true;
    }

    lastProcessedSeq_ = seqBefore;
    // 剪贴板锁随作用域结束自动释放后再投递后台解码，绝不持锁跨线程处理
    pipeline_.Enqueue(std::move(task));
    return true;
}

std::string Win32ClipboardMonitor::QueryClipboardOwnerProcessName() {
    HWND ownerHwnd = GetClipboardOwner();
    if (ownerHwnd == nullptr) {
        return {};
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(ownerHwnd, &pid);
    if (pid == 0) {
        return {};
    }

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) {
        return {};
    }

    std::wstring pathBuf(512, L'\0');
    DWORD bufLen = static_cast<DWORD>(pathBuf.size());
    const BOOL ok = QueryFullProcessImageNameW(process, 0, pathBuf.data(), &bufLen);
    CloseHandle(process);

    if (!ok || bufLen == 0) {
        return {};
    }

    pathBuf.resize(bufLen);
    const std::filesystem::path exePath(pathBuf);
    return WideToUtf8(exePath.filename().wstring());
}

PrivacyMarkerSnapshot Win32ClipboardMonitor::ReadPrivacyMarkersLocked() const {
    PrivacyMarkerSnapshot snapshot;

    if (fmtExcludeMonitor_ != 0 && IsClipboardFormatAvailable(fmtExcludeMonitor_) != FALSE) {
        snapshot.hasExcludeMonitor = true;
    }

    if (fmtIncludeHistory_ != 0 && IsClipboardFormatAvailable(fmtIncludeHistory_) != FALSE) {
        snapshot.hasIncludeHistoryFlag = true;
        HANDLE hFlag = GetClipboardData(fmtIncludeHistory_);
        if (hFlag == nullptr || GlobalSize(hFlag) < sizeof(DWORD)) {
            snapshot.includeHistoryCorrupted = true;
        } else {
            const void* ptr = GlobalLock(hFlag);
            if (ptr == nullptr) {
                snapshot.includeHistoryCorrupted = true;
            } else {
                DWORD value = 0;
                std::memcpy(&value, ptr, sizeof(DWORD));
                GlobalUnlock(hFlag);
                snapshot.includeHistoryValue = value;
            }
        }
    }

    if (fmtCloudUpload_ != 0 && IsClipboardFormatAvailable(fmtCloudUpload_) != FALSE) {
        snapshot.hasCloudUploadFlag = true;
        HANDLE hCloud = GetClipboardData(fmtCloudUpload_);
        if (hCloud != nullptr && GlobalSize(hCloud) >= sizeof(DWORD)) {
            const void* ptr = GlobalLock(hCloud);
            if (ptr != nullptr) {
                DWORD value = 1;
                std::memcpy(&value, ptr, sizeof(DWORD));
                GlobalUnlock(hCloud);
                snapshot.cloudUploadValue = value;
            }
        }
    }

    return snapshot;
}

std::optional<std::uint64_t> Win32ClipboardMonitor::ReadSelfWriteMarkerLocked() const {
    if (fmtSelfMarker_ == 0 || IsClipboardFormatAvailable(fmtSelfMarker_) == FALSE) {
        return std::nullopt;
    }

    HANDLE hMarker = GetClipboardData(fmtSelfMarker_);
    if (hMarker == nullptr || GlobalSize(hMarker) < sizeof(std::uint64_t)) {
        return std::nullopt;
    }

    const void* ptr = GlobalLock(hMarker);
    if (ptr == nullptr) {
        return std::nullopt;
    }

    std::uint64_t token = 0;
    std::memcpy(&token, ptr, sizeof(std::uint64_t));
    GlobalUnlock(hMarker);
    return token;
}

std::uint32_t Win32ClipboardMonitor::ResolveClipboardAnsiCodePageLocked() noexcept {
    if (IsClipboardFormatAvailable(CF_LOCALE) != FALSE) {
        HANDLE hLocale = GetClipboardData(CF_LOCALE);
        if (hLocale != nullptr && GlobalSize(hLocale) >= sizeof(LCID)) {
            const void* ptr = GlobalLock(hLocale);
            if (ptr != nullptr) {
                LCID lcid = 0;
                std::memcpy(&lcid, ptr, sizeof(LCID));
                GlobalUnlock(hLocale);

                UINT codePage = 0;
                if (GetLocaleInfoW(
                        lcid,
                        LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER,
                        reinterpret_cast<LPWSTR>(&codePage),
                        sizeof(codePage) / sizeof(wchar_t)) > 0 &&
                    codePage != 0) {
                    return static_cast<std::uint32_t>(codePage);
                }
            }
        }
    }
    return static_cast<std::uint32_t>(GetACP());
}

bool Win32ClipboardMonitor::IsWindowElevatedComparedToSelf(HWND targetWindow) noexcept {
    if (targetWindow == nullptr || !IsWindow(targetWindow)) {
        return false;
    }

    DWORD selfRid = SECURITY_MANDATORY_MEDIUM_RID;
    QueryProcessIntegrityRid(GetCurrentProcess(), selfRid);

    DWORD targetPid = 0;
    GetWindowThreadProcessId(targetWindow, &targetPid);
    if (targetPid == 0) {
        return false;
    }

    HANDLE targetProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, targetPid);
    if (targetProcess == nullptr) {
        // 普通权限无法查询高权限目标进程令牌时，保守判定存在 UIPI 权限隔离
        return GetLastError() == ERROR_ACCESS_DENIED;
    }

    DWORD targetRid = SECURITY_MANDATORY_MEDIUM_RID;
    const bool queried = QueryProcessIntegrityRid(targetProcess, targetRid);
    CloseHandle(targetProcess);

    if (!queried) {
        return true;
    }
    return targetRid > selfRid;
}

bool Win32ClipboardMonitor::SendCtrlVInput() noexcept {
    INPUT inputs[4]{};

    // 1. 按下 Left Ctrl
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_CONTROL;

    // 2. 按下 V
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = 'V';

    // 3. 抬起 V
    inputs[2].type = INPUT_KEYBOARD;
    inputs[2].ki.wVk = 'V';
    inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;

    // 4. 抬起 Left Ctrl
    inputs[3].type = INPUT_KEYBOARD;
    inputs[3].ki.wVk = VK_CONTROL;
    inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;

    const UINT sent = SendInput(4, inputs, sizeof(INPUT));
    return sent == 4;
}

PasteOutcome Win32ClipboardMonitor::WriteTextAndOptionallyPaste(std::string_view utf8Text,
                                                                HWND targetWindow,
                                                                bool autoPaste) {
    // 1. 先准备带 NUL 终止符的 UTF-16 可移动内存，避免占用剪贴板期间进行编码计算
    const auto utf16Opt = modules::text::TextCodec::EncodeUtf8ToUtf16NullTerminated(utf8Text);
    if (!utf16Opt.has_value()) {
        return PasteOutcome::WriteFailed;
    }

    const std::size_t textBytes = utf16Opt->size() * sizeof(char16_t);
    GlobalMemGuard textMem(GlobalAlloc(GMEM_MOVEABLE, textBytes));
    if (textMem.Get() == nullptr) {
        return PasteOutcome::WriteFailed;
    }

    void* textPtr = GlobalLock(textMem.Get());
    if (textPtr == nullptr) {
        return PasteOutcome::WriteFailed;
    }
    std::memcpy(textPtr, utf16Opt->data(), textBytes);
    GlobalUnlock(textMem.Get());

    // 准备进程内自写一次性抑制标记内存
    GlobalMemGuard markerMem;
    if (fmtSelfMarker_ != 0) {
        markerMem.Reset(GlobalAlloc(GMEM_MOVEABLE, sizeof(std::uint64_t)));
        if (markerMem.Get() != nullptr) {
            void* markerPtr = GlobalLock(markerMem.Get());
            if (markerPtr != nullptr) {
                const std::uint64_t token = selfWriteGuard_.ProcessToken();
                std::memcpy(markerPtr, &token, sizeof(std::uint64_t));
                GlobalUnlock(markerMem.Get());
            }
        }
    }

    // 2. 短间隔退避打开剪贴板并清空后写回
    bool writeSucceeded = false;
    DWORD writtenSeq = 0;
    for (int attempt = 0; attempt < kMaxRetryCount; ++attempt) {
        ClipboardLockGuard lock(hwnd_);
        if (!lock.IsLocked()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(kRetryIntervalMs));
            continue;
        }

        if (!EmptyClipboard()) {
            return PasteOutcome::WriteFailed;
        }

        // SetClipboardData 成功后所有权即移交系统，立即 Release 防止双释放
        if (SetClipboardData(CF_UNICODETEXT, textMem.Get()) == nullptr) {
            return PasteOutcome::WriteFailed;
        }
        textMem.Release();

        if (fmtSelfMarker_ != 0 && markerMem.Get() != nullptr) {
            if (SetClipboardData(fmtSelfMarker_, markerMem.Get()) != nullptr) {
                markerMem.Release();
            }
        }

        writtenSeq = GetClipboardSequenceNumber();
        writeSucceeded = true;
        break;
    }

    if (!writeSucceeded) {
        core::Logger::Instance().Log(
            core::LogLevel::Warn,
            {"clipboard", core::ErrorCodeToString(core::ErrorCode::ClipboardBusy), -1, kMaxRetryCount});
        return PasteOutcome::WriteFailed;
    }

    // 3. 登记一次性自写抑制，避免本次自身回写触发额外历史记录更新
    selfWriteGuard_.ArmOneShot(writtenSeq);

    if (!autoPaste) {
        return PasteOutcome::CopiedOnly;
    }

    // 4. 自动粘贴前严格检查目标窗口存活、前台切换与 UIPI 权限边界
    if (targetWindow == nullptr || !IsWindow(targetWindow) || IsWindowElevatedComparedToSelf(targetWindow)) {
        core::Logger::Instance().Log(core::LogLevel::Info, {"clipboard", "PASTE_DEGRADED_UIPI_OR_INVALID", -1, 1});
        return PasteOutcome::CopiedManualPasteRequired;
    }

    SetForegroundWindow(targetWindow);
    std::this_thread::sleep_for(std::chrono::milliseconds(25));

    // 目标窗口若未成功获得焦点（例如已最小化、被抢占或被系统拦截），绝不向陌生窗口发送 Ctrl+V
    if (GetForegroundWindow() != targetWindow) {
        core::Logger::Instance().Log(core::LogLevel::Info, {"clipboard", "PASTE_DEGRADED_FOCUS_MISMATCH", -1, 1});
        return PasteOutcome::CopiedManualPasteRequired;
    }

    if (!SendCtrlVInput()) {
        core::Logger::Instance().Log(core::LogLevel::Warn, {"clipboard", "PASTE_DEGRADED_SENDINPUT_BLOCKED", -1, 1});
        return PasteOutcome::CopiedManualPasteRequired;
    }

    return PasteOutcome::CopiedAndPasteSent;
}

}  // namespace quickclip::clipboard
