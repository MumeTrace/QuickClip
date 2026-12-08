/**
 * @file config.h
 * @brief QuickClip 配置管理与受管用户数据目录解析接口
 * @details 负责解析 %AppData%\QuickClip\ 目录，并以原子写入方式持久化配置，
 *          确保与程序安装目录彻底解耦，避免权限冲突。
 * @author MumeTrace
 * @date 2026-12-08
 */

#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "core/models.h"

namespace quickclip::core {

/**
 * @brief 配置读写与受管路径管理工具类
 */
class ConfigManager {
public:
    /**
     * @brief 解析当前用户的受管数据目录（%AppData%\QuickClip）
     *
     * @return std::filesystem::path 受管数据根目录路径
     */
    static std::filesystem::path ResolveDefaultDataDir();

    /**
     * @brief 归一化进程名（去除首尾空白并转为小写，统一用于排除应用比对）
     *
     * @param processName 原始进程名
     * @return 归一化后的进程名
     */
    static std::string NormalizeProcessName(std::string_view processName);

    /**
     * @brief 从指定配置文件加载配置；文件不存在时返回默认配置
     *
     * @param configFile 配置文件完整路径
     * @param defaultDataDir 默认数据目录
     * @return AppConfig 加载或初始化后的配置对象
     */
    static AppConfig Load(const std::filesystem::path& configFile,
                          const std::filesystem::path& defaultDataDir);

    /**
     * @brief 以“先写临时文件再同卷替换”的原子方式保存配置
     *
     * @param configFile 目标配置文件路径
     * @param config 待保存的配置对象
     * @return true 保存成功；false 写入失败
     */
    static bool Save(const std::filesystem::path& configFile, const AppConfig& config);
};

}  // namespace quickclip::core
