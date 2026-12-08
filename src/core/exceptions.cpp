/**
 * @file exceptions.cpp
 * @brief QuickClip 统一异常体系实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "core/exceptions.h"

namespace quickclip::core {

const char* ErrorCodeToString(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::ClipboardBusy:
            return "CLIPBOARD_BUSY";
        case ErrorCode::InvalidClipboardData:
            return "INVALID_CLIPBOARD_DATA";
        case ErrorCode::HotkeyRegistrationFailed:
            return "HOTKEY_REGISTRATION_FAILED";
        case ErrorCode::StorageFailure:
            return "STORAGE_FAILURE";
        case ErrorCode::DiskSpaceInsufficient:
            return "DISK_SPACE_INSUFFICIENT";
        case ErrorCode::CacheFileMissing:
            return "CACHE_FILE_MISSING";
        case ErrorCode::AlreadyRunning:
            return "ALREADY_RUNNING";
        case ErrorCode::Unknown:
        default:
            return "UNKNOWN";
    }
}

QuickClipException::QuickClipException(ErrorCode code, const std::string& message)
    : std::runtime_error(message), code_(code) {}

ErrorCode QuickClipException::Code() const noexcept {
    return code_;
}

ClipboardBusyException::ClipboardBusyException(const std::string& message)
    : QuickClipException(ErrorCode::ClipboardBusy, message) {}

InvalidClipboardDataException::InvalidClipboardDataException(const std::string& message)
    : QuickClipException(ErrorCode::InvalidClipboardData, message) {}

HotkeyRegistrationException::HotkeyRegistrationException(const std::string& message)
    : QuickClipException(ErrorCode::HotkeyRegistrationFailed, message) {}

StorageException::StorageException(const std::string& message, ErrorCode code)
    : QuickClipException(code, message) {}

DiskSpaceException::DiskSpaceException(const std::string& message)
    : StorageException(message, ErrorCode::DiskSpaceInsufficient) {}

CacheFileMissingException::CacheFileMissingException(const std::string& message)
    : QuickClipException(ErrorCode::CacheFileMissing, message) {}

AlreadyRunningException::AlreadyRunningException(const std::string& message)
    : QuickClipException(ErrorCode::AlreadyRunning, message) {}

}  // namespace quickclip::core
