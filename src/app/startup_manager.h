/**
 * @file startup_manager.h
 * @brief Windows 当前用户级开机自启注册表管理工具
 * @details 通过读写 HKCU\Software\Microsoft\Windows\CurrentVersion\Run 实现免管理员权限的
 *          开机自启开关，支持自动包裹含空格路径、附加静默自启参数及自定义测试注册表子键。
 * @author MumeTrace
 * @date 2026-12-09
 */

#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace quickclip::app {

/**
 * @brief Windows 用户级开机自启管理器
 */
class StartupManager {
public:
    /** Windows 当前用户开机自启默认注册表子键 */
    static constexpr std::wstring_view kDefaultRunSubKey =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

    /** QuickClip 在 Run 键下使用的默认项名 */
    static constexpr std::wstring_view kDefaultValueName = L"QuickClip";

    /** 开机自启时附加的静默启动参数 */
    static constexpr std::wstring_view kAutostartArg = L"--autostart";

    /**
     * @brief 构造写入注册表 Run 键的完整启动命令行（自动引号包裹路径并附加 --autostart）
     *
     * @param exePath 可执行文件完整路径
     * @return std::wstring 规范化启动命令行；路径为空时返回空串
     */
    static std::wstring BuildStartupCommand(const std::filesystem::path& exePath);

    /**
     * @brief 判断进程命令行是否包含开机自启静默标记（--autostart）
     *
     * @param cmdLine 宽字符命令行参数串
     * @return true 由开机自启触发；false 手动启动
     */
    static bool HasAutostartFlag(std::wstring_view cmdLine) noexcept;

    /**
     * @brief 获取当前运行进程的可执行文件完整路径（支持超过 MAX_PATH 的长路径）
     *
     * @return std::filesystem::path 当前 EXE 路径；获取失败时返回空路径
     */
    static std::filesystem::path GetCurrentExecutablePath();

    /**
     * @brief 查询指定 HKCU 子键下是否存在非空自启注册表项
     *
     * @param valueName 注册表值名，默认 QuickClip
     * @param subKey HKCU 下的子键路径，默认 Run 键
     * @return true 已启用开机自启；false 未启用或读取失败
     */
    static bool IsEnabled(std::wstring_view valueName = kDefaultValueName,
                          std::wstring_view subKey = kDefaultRunSubKey) noexcept;

    /**
     * @brief 开启或关闭当前用户开机自启
     *
     * @param enabled true 写入自启命令行，false 删除自启项（项不存在时视为成功）
     * @param outError 失败时输出可读错误说明
     * @param exePath 指定可执行文件路径；为空时自动取当前进程路径
     * @param valueName 注册表值名，默认 QuickClip
     * @param subKey HKCU 下的子键路径，默认 Run 键
     * @return true 操作成功；false 注册表写入或删除失败
     */
    static bool SetEnabled(bool enabled,
                           std::string& outError,
                           const std::filesystem::path& exePath = {},
                           std::wstring_view valueName = kDefaultValueName,
                           std::wstring_view subKey = kDefaultRunSubKey);
};

}  // namespace quickclip::app
