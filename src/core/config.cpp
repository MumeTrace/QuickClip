/**
 * @file config.cpp
 * @brief QuickClip 配置管理与受管数据目录实现
 * @author MumeTrace
 * @date 2026-12-08
 */

#include "core/config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#endif

namespace quickclip::core {

namespace {

/**
 * @brief 去除字符串首尾 ASCII 空白字符
 *
 * @param input 原始字符串视图
 * @return 修剪后的字符串
 */
std::string TrimAscii(std::string_view input) {
    std::size_t begin = 0;
    while (begin < input.size() && std::isspace(static_cast<unsigned char>(input[begin])) != 0) {
        ++begin;
    }
    std::size_t end = input.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(input[end - 1])) != 0) {
        --end;
    }
    return std::string(input.substr(begin, end - begin));
}

/**
 * @brief 校验壁纸文件名不包含路径穿越字符，只允许外观目录下的单级文件名
 */
bool IsSafeWallpaperFileName(std::string_view name) noexcept {
    if (name.empty() || name.size() > 160U) {
        return false;
    }
    if (name == "." || name == "..") {
        return false;
    }
    for (const char ch : name) {
        if (ch == '/' || ch == '\\' || ch == ':' || ch == '\0' || ch == '\r' || ch == '\n') {
            return false;
        }
    }
    return true;
}

const char* ThemeModeToConfigString(ThemeMode mode) noexcept {
    switch (mode) {
        case ThemeMode::Light:
            return "light";
        case ThemeMode::Dark:
            return "dark";
        case ThemeMode::System:
        default:
            return "system";
    }
}

ThemeMode ThemeModeFromConfigString(std::string_view value) noexcept {
    if (value == "light") {
        return ThemeMode::Light;
    }
    if (value == "dark") {
        return ThemeMode::Dark;
    }
    return ThemeMode::System;
}

const char* WindowPositionModeToConfigString(WindowPositionMode mode) noexcept {
    switch (mode) {
        case WindowPositionMode::ScreenCenter:
            return "center";
        case WindowPositionMode::NearCursor:
        default:
            return "cursor";
    }
}

WindowPositionMode WindowPositionModeFromConfigString(std::string_view value) noexcept {
    if (value == "center") {
        return WindowPositionMode::ScreenCenter;
    }
    return WindowPositionMode::NearCursor;
}

}  // namespace

std::filesystem::path ConfigManager::ResolveDefaultDataDir() {
#ifdef _WIN32
    PWSTR appDataPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &appDataPath)) &&
        appDataPath != nullptr) {
        std::filesystem::path baseDir(appDataPath);
        CoTaskMemFree(appDataPath);
        return baseDir / L"QuickClip";
    }
#endif
    // Shell 接口不可用时，回退读取 APPDATA 环境变量或系统临时目录
#ifdef _WIN32
    char* envAppData = nullptr;
    std::size_t envLen = 0;
    if (_dupenv_s(&envAppData, &envLen, "APPDATA") == 0 && envAppData != nullptr) {
        std::filesystem::path fallbackDir = std::filesystem::path(envAppData) / "QuickClip";
        std::free(envAppData);
        return fallbackDir;
    }
#else
    const char* envAppData = std::getenv("APPDATA");
    if (envAppData != nullptr && envAppData[0] != '\0') {
        return std::filesystem::path(envAppData) / "QuickClip";
    }
#endif
    return std::filesystem::temp_directory_path() / "QuickClip";
}

std::string ConfigManager::NormalizeProcessName(std::string_view processName) {
    std::string trimmed = TrimAscii(processName);
    std::transform(trimmed.begin(), trimmed.end(), trimmed.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return trimmed;
}

AppConfig ConfigManager::Load(const std::filesystem::path& configFile,
                              const std::filesystem::path& defaultDataDir) {
    AppConfig config;
    config.dataDir = defaultDataDir;

    std::ifstream ifs(configFile, std::ios::in);
    if (!ifs.is_open()) {
        return config;
    }

    std::string line;
    while (std::getline(ifs, line)) {
        const std::string trimmed = TrimAscii(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') {
            continue;
        }
        const std::size_t sepPos = trimmed.find('=');
        if (sepPos == std::string::npos) {
            continue;
        }

        const std::string key = TrimAscii(std::string_view(trimmed).substr(0, sepPos));
        const std::string value = TrimAscii(std::string_view(trimmed).substr(sepPos + 1));

        try {
            if (key == "max_history_count") {
                const unsigned long parsed = std::stoul(value);
                if (parsed >= 1 && parsed <= 100000) {
                    config.maxHistoryCount = static_cast<std::uint32_t>(parsed);
                }
            } else if (key == "max_cache_bytes") {
                const unsigned long long parsed = std::stoull(value);
                if (parsed >= 1024ULL) {
                    config.maxCacheBytes = static_cast<std::uint64_t>(parsed);
                }
            } else if (key == "max_text_bytes") {
                const unsigned long long parsed = std::stoull(value);
                if (parsed >= 1024ULL) {
                    config.maxTextBytes = static_cast<std::uint64_t>(parsed);
                }
            } else if (key == "paused") {
                config.paused = (value == "1" || value == "true");
            } else if (key == "strict_mode") {
                config.strictMode = (value == "1" || value == "true");
            } else if (key == "launch_at_startup") {
                config.launchAtStartup = (value == "1" || value == "true");
            } else if (key == "primary_hotkey" && !value.empty()) {
                config.primaryHotkey = value;
            } else if (key == "fallback_hotkey" && !value.empty()) {
                config.fallbackHotkey = value;
            } else if (key == "excluded_apps") {
                config.excludedApps.clear();
                std::stringstream ss(value);
                std::string token;
                while (std::getline(ss, token, ',')) {
                    const std::string normalized = NormalizeProcessName(token);
                    if (!normalized.empty()) {
                        config.excludedApps.push_back(normalized);
                    }
                }
            } else if (key == "theme_mode") {
                config.themeMode = ThemeModeFromConfigString(value);
            } else if (key == "window_position_mode") {
                config.windowPositionMode = WindowPositionModeFromConfigString(value);
            } else if (key == "window_opacity") {
                const float parsed = std::stof(value);
                config.windowOpacity = std::clamp(parsed, 0.65f, 1.0f);
            } else if (key == "enable_window_shadow") {
                config.enableWindowShadow = (value == "1" || value == "true");
            } else if (key == "borderless_window") {
                config.borderlessWindow = (value == "1" || value == "true");
            } else if (key == "clipboard_wallpaper_file") {
                config.clipboardWallpaper.fileName = IsSafeWallpaperFileName(value) ? value : std::string();
            } else if (key == "clipboard_wallpaper_cx") {
                config.clipboardWallpaper.centerX = std::clamp(std::stof(value), 0.0f, 1.0f);
            } else if (key == "clipboard_wallpaper_cy") {
                config.clipboardWallpaper.centerY = std::clamp(std::stof(value), 0.0f, 1.0f);
            } else if (key == "clipboard_wallpaper_zoom") {
                config.clipboardWallpaper.zoom = std::clamp(std::stof(value), 1.0f, 4.0f);
            } else if (key == "clipboard_wallpaper_scrim") {
                config.clipboardWallpaper.scrimOpacity = std::clamp(std::stof(value), 0.0f, 0.85f);
            } else if (key == "settings_wallpaper_file") {
                config.settingsWallpaper.fileName = IsSafeWallpaperFileName(value) ? value : std::string();
            } else if (key == "settings_wallpaper_cx") {
                config.settingsWallpaper.centerX = std::clamp(std::stof(value), 0.0f, 1.0f);
            } else if (key == "settings_wallpaper_cy") {
                config.settingsWallpaper.centerY = std::clamp(std::stof(value), 0.0f, 1.0f);
            } else if (key == "settings_wallpaper_zoom") {
                config.settingsWallpaper.zoom = std::clamp(std::stof(value), 1.0f, 4.0f);
            } else if (key == "settings_wallpaper_scrim") {
                config.settingsWallpaper.scrimOpacity = std::clamp(std::stof(value), 0.0f, 0.85f);
            }
        } catch (...) {
            // 单项配置格式非法时忽略该项并沿用默认值，防止配置损坏导致启动崩溃
            continue;
        }
    }
    return config;
}

bool ConfigManager::Save(const std::filesystem::path& configFile, const AppConfig& config) {
    std::error_code ec;
    if (configFile.has_parent_path()) {
        std::filesystem::create_directories(configFile.parent_path(), ec);
        if (ec) {
            return false;
        }
    }

    // 先写入同目录临时文件，再进行同卷原子替换，避免半写文件损坏配置
    const std::filesystem::path tempFile = configFile.string() + ".tmp";
    {
        std::ofstream ofs(tempFile, std::ios::out | std::ios::trunc);
        if (!ofs.is_open()) {
            return false;
        }

        ofs << "# QuickClip Configuration\n";
        ofs << "max_history_count=" << config.maxHistoryCount << "\n";
        ofs << "max_cache_bytes=" << config.maxCacheBytes << "\n";
        ofs << "max_text_bytes=" << config.maxTextBytes << "\n";
        ofs << "paused=" << (config.paused ? "1" : "0") << "\n";
        ofs << "strict_mode=" << (config.strictMode ? "1" : "0") << "\n";
        ofs << "launch_at_startup=" << (config.launchAtStartup ? "1" : "0") << "\n";
        ofs << "primary_hotkey=" << config.primaryHotkey << "\n";
        ofs << "fallback_hotkey=" << config.fallbackHotkey << "\n";
        ofs << "excluded_apps=";
        for (std::size_t i = 0; i < config.excludedApps.size(); ++i) {
            if (i > 0) {
                ofs << ',';
            }
            ofs << NormalizeProcessName(config.excludedApps[i]);
        }
        ofs << "\n";
        ofs << "theme_mode=" << ThemeModeToConfigString(config.themeMode) << "\n";
        ofs << "window_position_mode=" << WindowPositionModeToConfigString(config.windowPositionMode) << "\n";
        ofs << "window_opacity=" << std::clamp(config.windowOpacity, 0.65f, 1.0f) << "\n";
        ofs << "enable_window_shadow=" << (config.enableWindowShadow ? "1" : "0") << "\n";
        ofs << "borderless_window=" << (config.borderlessWindow ? "1" : "0") << "\n";
        ofs << "clipboard_wallpaper_file="
            << (IsSafeWallpaperFileName(config.clipboardWallpaper.fileName) ? config.clipboardWallpaper.fileName
                                                                            : std::string())
            << "\n";
        ofs << "clipboard_wallpaper_cx=" << std::clamp(config.clipboardWallpaper.centerX, 0.0f, 1.0f) << "\n";
        ofs << "clipboard_wallpaper_cy=" << std::clamp(config.clipboardWallpaper.centerY, 0.0f, 1.0f) << "\n";
        ofs << "clipboard_wallpaper_zoom=" << std::clamp(config.clipboardWallpaper.zoom, 1.0f, 4.0f) << "\n";
        ofs << "clipboard_wallpaper_scrim=" << std::clamp(config.clipboardWallpaper.scrimOpacity, 0.0f, 0.85f) << "\n";
        ofs << "settings_wallpaper_file="
            << (IsSafeWallpaperFileName(config.settingsWallpaper.fileName) ? config.settingsWallpaper.fileName
                                                                           : std::string())
            << "\n";
        ofs << "settings_wallpaper_cx=" << std::clamp(config.settingsWallpaper.centerX, 0.0f, 1.0f) << "\n";
        ofs << "settings_wallpaper_cy=" << std::clamp(config.settingsWallpaper.centerY, 0.0f, 1.0f) << "\n";
        ofs << "settings_wallpaper_zoom=" << std::clamp(config.settingsWallpaper.zoom, 1.0f, 4.0f) << "\n";
        ofs << "settings_wallpaper_scrim=" << std::clamp(config.settingsWallpaper.scrimOpacity, 0.0f, 0.85f) << "\n";
        ofs.flush();
        if (!ofs.good()) {
            return false;
        }
    }

#ifdef _WIN32
    if (!MoveFileExW(tempFile.c_str(), configFile.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tempFile, ec);
        return false;
    }
    return true;
#else
    std::filesystem::rename(tempFile, configFile, ec);
    if (ec) {
        std::filesystem::remove(tempFile, ec);
        return false;
    }
    return true;
#endif
}

}  // namespace quickclip::core
