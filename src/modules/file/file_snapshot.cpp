/**
 * @file file_snapshot.cpp
 * @brief 文件与压缩包校验、受管快照流式复制、组摘要计算及 DROPFILES 构造实现
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "modules/file/file_snapshot.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <random>

#include "core/sha256.h"

namespace quickclip::modules::file {

namespace {

/** 流式复制与摘要计算的缓冲区大小：64 KiB */
constexpr std::size_t kCopyChunkSize = 64 * 1024;

/**
 * @brief Win32 HANDLE RAII 守卫
 */
class HandleGuard {
public:
    explicit HandleGuard(HANDLE h = INVALID_HANDLE_VALUE) noexcept : handle_(h) {}
    ~HandleGuard() {
        if (handle_ != INVALID_HANDLE_VALUE && handle_ != nullptr) {
            CloseHandle(handle_);
        }
    }

    HandleGuard(const HandleGuard&) = delete;
    HandleGuard& operator=(const HandleGuard&) = delete;

    HandleGuard(HandleGuard&& other) noexcept : handle_(other.handle_) {
        other.handle_ = INVALID_HANDLE_VALUE;
    }

    HandleGuard& operator=(HandleGuard&& other) noexcept {
        if (this != &other) {
            if (handle_ != INVALID_HANDLE_VALUE && handle_ != nullptr) {
                CloseHandle(handle_);
            }
            handle_ = other.handle_;
            other.handle_ = INVALID_HANDLE_VALUE;
        }
        return *this;
    }

    HANDLE Get() const noexcept { return handle_; }
    bool Valid() const noexcept { return handle_ != INVALID_HANDLE_VALUE && handle_ != nullptr; }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
};

/**
 * @brief 生成 32 位随机小写十六进制组标识
 */
std::string GenerateRandomGroupId() {
    thread_local std::mt19937_64 rng([]() {
        std::random_device rd;
        return (static_cast<std::uint64_t>(rd()) << 32U) ^ static_cast<std::uint64_t>(rd());
    }());
    const std::uint64_t hi = rng();
    const std::uint64_t lo = rng();
    char buf[33]{};
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(hi),
                  static_cast<unsigned long long>(lo));
    return std::string(buf);
}

/**
 * @brief 将单段文件名清洗为可安全落盘于受管子目录内的本地文件名
 */
std::wstring SanitizeFileNameSegment(const std::wstring& rawName) {
    if (rawName.empty() || rawName == L"." || rawName == L"..") {
        return L"file";
    }

    std::wstring clean;
    clean.reserve(rawName.size());
    for (wchar_t ch : rawName) {
        if (ch < 0x20 || ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' ||
            ch == L'/' || ch == L'\\' || ch == L'|' || ch == L'?' || ch == L'*') {
            clean.push_back(L'_');
        } else {
            clean.push_back(ch);
        }
    }

    // 去除末尾空格与句点（Windows 文件名保留规则）
    while (!clean.empty() && (clean.back() == L' ' || clean.back() == L'.')) {
        clean.pop_back();
    }
    if (clean.empty() || clean == L"." || clean == L"..") {
        return L"file";
    }

    // 限制单段长度，避免拼接受管根目录后超出常见 MAX_PATH 兼容上限
    constexpr std::size_t kMaxSegmentChars = 120;
    if (clean.size() > kMaxSegmentChars) {
        const std::size_t dotPos = clean.find_last_of(L'.');
        if (dotPos != std::wstring::npos && dotPos > 0 && clean.size() - dotPos <= 16U) {
            const std::wstring ext = clean.substr(dotPos);
            clean = clean.substr(0, kMaxSegmentChars - ext.size()) + ext;
        } else {
            clean.resize(kMaxSegmentChars);
        }
    }
    return clean;
}

/**
 * @brief 比较两个 BY_HANDLE_FILE_INFORMATION 的身份、大小与修改时间是否完全一致
 */
bool FileIdentityUnchanged(const BY_HANDLE_FILE_INFORMATION& before,
                           const BY_HANDLE_FILE_INFORMATION& after) noexcept {
    return before.dwVolumeSerialNumber == after.dwVolumeSerialNumber &&
           before.nFileIndexHigh == after.nFileIndexHigh &&
           before.nFileIndexLow == after.nFileIndexLow &&
           before.nFileSizeHigh == after.nFileSizeHigh &&
           before.nFileSizeLow == after.nFileSizeLow &&
           before.ftLastWriteTime.dwLowDateTime == after.ftLastWriteTime.dwLowDateTime &&
           before.ftLastWriteTime.dwHighDateTime == after.ftLastWriteTime.dwHighDateTime;
}

/**
 * @brief 合并高低 32 位文件大小
 */
std::uint64_t CombineFileSize(DWORD high, DWORD low) noexcept {
    return (static_cast<std::uint64_t>(high) << 32ULL) | static_cast<std::uint64_t>(low);
}

/**
 * @brief 递归清理仅限程序新建的临时目录（跳过重解析点）
 */
void CleanupTempDirQuietly(const std::filesystem::path& tempDir) noexcept {
    if (tempDir.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

}  // namespace

std::string FileSnapshot::WideToUtf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring FileSnapshot::Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

bool FileSnapshot::IsNetworkOrUnsupportedPath(std::wstring_view path) noexcept {
    if (path.size() < 3U) {
        return true;
    }

    // 拒绝 UNC 网络路径与设备路径（\\server\share、//server/share、\\.\、\\?\UNC\）
    if ((path[0] == L'\\' && path[1] == L'\\') || (path[0] == L'/' && path[1] == L'/')) {
        // 仅放行显式本地盘符长路径前缀 \\?\C:\...
        if (path.size() >= 7U && path.substr(0, 4) == L"\\\\?\\" &&
            ((path[4] >= L'A' && path[4] <= L'Z') || (path[4] >= L'a' && path[4] <= L'z')) &&
            path[5] == L':' && path[6] == L'\\') {
            return false;
        }
        return true;
    }

    // 仅接受标准本地驱动器绝对路径（如 C:\... 或 D:/...）
    const bool validDrive = (path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z');
    if (!validDrive || path[1] != L':' || (path[2] != L'\\' && path[2] != L'/')) {
        return true;
    }

    // 通过驱动器根目录检查是否为网络映射盘（DRIVE_REMOTE）
    const wchar_t rootDrive[4] = {path[0], L':', L'\\', L'\0'};
    const UINT driveType = GetDriveTypeW(rootDrive);
    if (driveType == DRIVE_REMOTE || driveType == DRIVE_UNKNOWN || driveType == DRIVE_NO_ROOT_DIR) {
        return true;
    }

    return false;
}

bool FileSnapshot::IsArchiveFileName(std::string_view fileNameUtf8) noexcept {
    const std::size_t dotPos = fileNameUtf8.find_last_of('.');
    if (dotPos == std::string_view::npos || dotPos + 1U >= fileNameUtf8.size()) {
        return false;
    }

    std::string ext(fileNameUtf8.substr(dotPos));
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });

    static constexpr std::string_view kArchiveExts[] = {
        ".zip", ".7z", ".rar", ".tar", ".gz", ".tgz", ".bz2", ".xz", ".zst", ".cab", ".iso"
    };
    for (std::string_view candidate : kArchiveExts) {
        if (ext == candidate) {
            return true;
        }
    }
    return false;
}

StagedFileGroup FileSnapshot::StageGroup(const std::vector<std::wstring>& sourcePaths,
                                         const std::filesystem::path& cacheRoot,
                                         bool memoryFallbackMode,
                                         std::uint32_t maxFileCount,
                                         std::uint64_t maxGroupBytes) {
    StagedFileGroup result;

    if (sourcePaths.empty()) {
        result.skipReason = core::SkipReason::EmptyPayload;
        return result;
    }
    if (sourcePaths.size() > maxFileCount) {
        result.skipReason = core::SkipReason::SizeLimitExceeded;
        return result;
    }

    // 1. 预检全部成员路径：不允许目录、网络路径、虚拟路径或重解析点，不支持部分成功
    for (const std::wstring& srcPath : sourcePaths) {
        if (IsNetworkOrUnsupportedPath(srcPath)) {
            result.skipReason = core::SkipReason::UnsupportedFormat;
            return result;
        }
        const DWORD attrs = GetFileAttributesW(srcPath.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            result.skipReason = core::SkipReason::InvalidEncoding;
            return result;
        }
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
            (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            (attrs & FILE_ATTRIBUTE_OFFLINE) != 0) {
            result.skipReason = core::SkipReason::UnsupportedFormat;
            return result;
        }
    }

    const std::string groupId = GenerateRandomGroupId();
    result.groupRelDir = "files/" + groupId;

    std::filesystem::path filesBaseDir;
    std::filesystem::path tempGroupDir;
    std::filesystem::path finalGroupDir;

    if (!memoryFallbackMode) {
        if (cacheRoot.empty()) {
            result.skipReason = core::SkipReason::InvalidEncoding;
            return result;
        }
        filesBaseDir = (cacheRoot / "files").lexically_normal();
        tempGroupDir = filesBaseDir / (".tmp_" + groupId);
        finalGroupDir = filesBaseDir / groupId;

        std::error_code ec;
        std::filesystem::create_directories(tempGroupDir, ec);
        if (ec) {
            result.skipReason = core::SkipReason::InvalidEncoding;
            return result;
        }

        // 复制前粗略检查目标卷剩余磁盘空间
        ULARGE_INTEGER freeBytesAvailable{};
        if (GetDiskFreeSpaceExW(filesBaseDir.c_str(), &freeBytesAvailable, nullptr, nullptr) != FALSE) {
            if (freeBytesAvailable.QuadPart < maxGroupBytes + 4ULL * 1024ULL * 1024ULL) {
                // 仅当剩余空间极低时在下方按实际累计大小继续精确判定，避免小文件在空间紧张盘误判
                if (freeBytesAvailable.QuadPart < 1024ULL * 1024ULL) {
                    CleanupTempDirQuietly(tempGroupDir);
                    result.diskFull = true;
                    result.skipReason = core::SkipReason::SizeLimitExceeded;
                    return result;
                }
            }
        }
    }

    // 2. 逐个成员流式复制到受管临时目录（或内存缓冲），实时累计字节与校验文件身份
    std::vector<std::uint8_t> ioBuf(kCopyChunkSize);
    std::uint64_t cumulativeBytes = 0;
    result.members.reserve(sourcePaths.size());

    for (std::size_t i = 0; i < sourcePaths.size(); ++i) {
        const std::wstring& srcPath = sourcePaths[i];
        const std::uint32_t ordinal = static_cast<std::uint32_t>(i);

        // 带 FILE_FLAG_OPEN_REPARSE_POINT 打开，避免打开瞬间跟随重解析点；拒绝独占锁定失败时整组放弃
        HandleGuard srcHandle(CreateFileW(
            srcPath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr));

        if (!srcHandle.Valid()) {
            CleanupTempDirQuietly(tempGroupDir);
            result.skipReason = core::SkipReason::InvalidEncoding;
            return result;
        }

        BY_HANDLE_FILE_INFORMATION infoBefore{};
        if (!GetFileInformationByHandle(srcHandle.Get(), &infoBefore)) {
            CleanupTempDirQuietly(tempGroupDir);
            result.skipReason = core::SkipReason::InvalidEncoding;
            return result;
        }
        if ((infoBefore.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
            (infoBefore.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            CleanupTempDirQuietly(tempGroupDir);
            result.skipReason = core::SkipReason::UnsupportedFormat;
            return result;
        }

        const std::uint64_t expectedFileSize = CombineFileSize(infoBefore.nFileSizeHigh, infoBefore.nFileSizeLow);
        if (expectedFileSize > maxGroupBytes || cumulativeBytes > maxGroupBytes - expectedFileSize) {
            CleanupTempDirQuietly(tempGroupDir);
            result.skipReason = core::SkipReason::SizeLimitExceeded;
            return result;
        }

        const std::filesystem::path srcFsPath(srcPath);
        const std::wstring origFileNameW = srcFsPath.filename().wstring();
        const std::wstring safeFileNameW = SanitizeFileNameSegment(origFileNameW);
        const std::string displayNameUtf8 = WideToUtf8(origFileNameW.empty() ? safeFileNameW : origFileNameW);
        const std::string safeFileNameUtf8 = WideToUtf8(safeFileNameW);

        StagedFileMember member;
        member.ordinal = ordinal;
        member.displayName = displayNameUtf8;
        member.format = IsArchiveFileName(displayNameUtf8) ? "archive" : "file";
        member.relpath = "files/" + groupId + "/" + std::to_string(ordinal) + "/" + safeFileNameUtf8;

        HandleGuard dstHandle;
        if (!memoryFallbackMode) {
            const std::filesystem::path memberDir = tempGroupDir / std::to_wstring(ordinal);
            std::error_code ec;
            std::filesystem::create_directories(memberDir, ec);
            if (ec) {
                CleanupTempDirQuietly(tempGroupDir);
                result.skipReason = core::SkipReason::InvalidEncoding;
                return result;
            }

            const std::filesystem::path dstFilePath = memberDir / safeFileNameW;
            dstHandle = HandleGuard(CreateFileW(
                dstFilePath.c_str(),
                GENERIC_WRITE,
                0,
                nullptr,
                CREATE_ALWAYS,
                FILE_ATTRIBUTE_NORMAL,
                nullptr));
            if (!dstHandle.Valid()) {
                const DWORD err = GetLastError();
                CleanupTempDirQuietly(tempGroupDir);
                result.diskFull = (err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL);
                result.skipReason = core::SkipReason::InvalidEncoding;
                return result;
            }
        } else {
            member.memoryBytes.reserve(static_cast<std::size_t>(expectedFileSize));
        }

        // 流式复制并实时计算单文件 SHA-256 与真实累计字节（防御复制期间文件增长）
        core::Sha256 fileHasher;
        std::uint64_t actualCopied = 0;

        while (true) {
            DWORD bytesRead = 0;
            if (!ReadFile(srcHandle.Get(), ioBuf.data(), static_cast<DWORD>(ioBuf.size()), &bytesRead, nullptr)) {
                CleanupTempDirQuietly(tempGroupDir);
                result.skipReason = core::SkipReason::InvalidEncoding;
                return result;
            }
            if (bytesRead == 0) {
                break;
            }

            if (cumulativeBytes + bytesRead > maxGroupBytes) {
                CleanupTempDirQuietly(tempGroupDir);
                result.skipReason = core::SkipReason::SizeLimitExceeded;
                return result;
            }

            fileHasher.Update(std::span<const std::uint8_t>(ioBuf.data(), bytesRead));

            if (!memoryFallbackMode) {
                DWORD bytesWritten = 0;
                if (!WriteFile(dstHandle.Get(), ioBuf.data(), bytesRead, &bytesWritten, nullptr) ||
                    bytesWritten != bytesRead) {
                    const DWORD err = GetLastError();
                    CleanupTempDirQuietly(tempGroupDir);
                    result.diskFull = (err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL);
                    result.skipReason = core::SkipReason::SizeLimitExceeded;
                    return result;
                }
            } else {
                member.memoryBytes.insert(member.memoryBytes.end(), ioBuf.data(), ioBuf.data() + bytesRead);
            }

            actualCopied += bytesRead;
            cumulativeBytes += bytesRead;
        }

        // 复制结束后二次核对源文件身份、大小与修改时间，变化则放弃整组
        BY_HANDLE_FILE_INFORMATION infoAfter{};
        if (!GetFileInformationByHandle(srcHandle.Get(), &infoAfter) ||
            !FileIdentityUnchanged(infoBefore, infoAfter) ||
            actualCopied != expectedFileSize) {
            CleanupTempDirQuietly(tempGroupDir);
            result.skipReason = core::SkipReason::InvalidEncoding;
            return result;
        }

        member.bytes = actualCopied;
        member.contentDigest = fileHasher.Finalize();
        result.members.push_back(std::move(member));
    }

    // 3. 按组内顺序计算文件组摘要（顺序 + 原文件名 + 大小 + 成员内容摘要共同参与判等）
    core::Sha256 groupHasher;
    const std::uint32_t count = static_cast<std::uint32_t>(result.members.size());
    groupHasher.Update(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(&count), sizeof(count)));
    for (const auto& m : result.members) {
        groupHasher.Update(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(&m.ordinal), sizeof(m.ordinal)));
        const std::uint32_t nameLen = static_cast<std::uint32_t>(m.displayName.size());
        groupHasher.Update(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(&nameLen), sizeof(nameLen)));
        groupHasher.Update(m.displayName);
        groupHasher.Update(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(&m.bytes), sizeof(m.bytes)));
        groupHasher.Update(m.contentDigest);
    }
    result.groupDigest = groupHasher.Finalize();
    result.totalBytes = cumulativeBytes;

    // 4. 磁盘模式同卷原子改名：临时目录 -> 正式受管组目录
    if (!memoryFallbackMode) {
        if (!MoveFileExW(tempGroupDir.c_str(), finalGroupDir.c_str(), MOVEFILE_WRITE_THROUGH)) {
            CleanupTempDirQuietly(tempGroupDir);
            result.skipReason = core::SkipReason::InvalidEncoding;
            return result;
        }
    }

    result.success = true;
    result.skipReason = core::SkipReason::None;
    return result;
}

std::optional<std::vector<std::uint8_t>> FileSnapshot::BuildWideDropFilesBuffer(
    const std::vector<std::wstring>& paths) {
    if (paths.empty()) {
        return std::nullopt;
    }

    // 计算宽字符区长度：每个路径含一个 NUL，末尾额外一个 NUL 构成双 NUL 终止
    std::size_t totalWchars = 1;
    for (const std::wstring& p : paths) {
        if (p.empty()) {
            return std::nullopt;
        }
        totalWchars += p.size() + 1U;
    }

    const std::size_t totalBytes = sizeof(DROPFILES) + totalWchars * sizeof(wchar_t);
    std::vector<std::uint8_t> buffer(totalBytes, 0);

    DROPFILES header{};
    header.pFiles = sizeof(DROPFILES);
    header.pt.x = 0;
    header.pt.y = 0;
    header.fNC = FALSE;
    header.fWide = TRUE;
    std::memcpy(buffer.data(), &header, sizeof(DROPFILES));

    wchar_t* dst = reinterpret_cast<wchar_t*>(buffer.data() + sizeof(DROPFILES));
    for (const std::wstring& p : paths) {
        std::memcpy(dst, p.data(), p.size() * sizeof(wchar_t));
        dst += p.size();
        *dst++ = L'\0';
    }
    *dst = L'\0';

    return buffer;
}

std::optional<std::vector<std::wstring>> FileSnapshot::ParseWideDropFilesBuffer(
    std::span<const std::uint8_t> rawBytes) {
    if (rawBytes.size() < sizeof(DROPFILES) + 2U * sizeof(wchar_t)) {
        return std::nullopt;
    }

    DROPFILES header{};
    std::memcpy(&header, rawBytes.data(), sizeof(DROPFILES));
    if (!header.fWide || header.pFiles < sizeof(DROPFILES) || header.pFiles >= rawBytes.size()) {
        return std::nullopt;
    }

    const std::size_t payloadBytes = rawBytes.size() - header.pFiles;
    if (payloadBytes < sizeof(wchar_t)) {
        return std::nullopt;
    }

    const std::size_t wcharCount = payloadBytes / sizeof(wchar_t);
    std::vector<wchar_t> wideData(wcharCount);
    std::memcpy(wideData.data(), rawBytes.data() + header.pFiles, wcharCount * sizeof(wchar_t));

    std::vector<std::wstring> paths;
    std::size_t idx = 0;
    bool foundDoubleNul = false;

    while (idx < wideData.size()) {
        if (wideData[idx] == L'\0') {
            foundDoubleNul = true;
            break;
        }
        const std::size_t start = idx;
        while (idx < wideData.size() && wideData[idx] != L'\0') {
            ++idx;
        }
        if (idx >= wideData.size()) {
            return std::nullopt;
        }
        paths.emplace_back(wideData.data() + start, idx - start);
        ++idx;
    }

    if (!foundDoubleNul || paths.empty()) {
        return std::nullopt;
    }
    return paths;
}

std::string FileSnapshot::BuildGroupSummaryTitle(std::string_view firstDisplayName, std::uint32_t fileCount) {
    if (fileCount <= 1U) {
        return std::string(firstDisplayName.empty() ? "文件" : firstDisplayName);
    }
    return std::string(firstDisplayName.empty() ? "文件" : firstDisplayName) +
           " 等 " + std::to_string(fileCount) + " 个文件";
}

}  // namespace quickclip::modules::file
