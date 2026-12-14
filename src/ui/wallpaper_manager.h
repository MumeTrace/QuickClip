/**
 * @file wallpaper_manager.h
 * @brief 双窗口独立壁纸本地外观目录存储、后台 WIC 解码与 DirectX 11 纹理复用管理器
 * @details 负责：
 *          1. 将两个窗口（剪贴板主窗口 / 设置中心）的壁纸独立存放于 %AppData%\QuickClip\appearance\，
 *             不进入历史数据库，清空历史不删除壁纸；
 *          2. 后台校验本地图片格式、文件体积与像素预算后解码为 RGBA32，渲染线程上传并复用 D3D11 SRV 纹理；
 *          3. 编辑草稿使用独立预览槽，取消、解码失败或设备重建均不覆盖已有配置；
 *          4. 提供原生本地图片选择对话框与按等比覆盖规则绘制背景及对比遮罩的公共辅助方法。
 * @author MumeTrace
 * @date 2026-12-09
 */

#pragma once

#include <d3d11.h>
#include <imgui.h>
#include <windows.h>

#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/models.h"
#include "modules/image/image_codec.h"
#include "ui/theme.h"

namespace quickclip::ui {

/**
 * @brief 壁纸所属目标窗口标识
 */
enum class WallpaperTarget {
    /** 剪贴板主窗口 */
    Clipboard = 0,
    /** 设置中心窗口 */
    Settings = 1
};

/**
 * @brief 纹理槽位标识（两个已应用窗口槽 + 一个设置页草稿预览槽）
 */
enum class WallpaperSlot {
    Clipboard = 0,
    Settings = 1,
    DraftPreview = 2
};

/**
 * @brief 单个壁纸纹理槽的当前状态视图
 */
struct WallpaperTextureView {
    /** 是否有可用 GPU 纹理 */
    bool ready = false;
    /** 上次加载是否因缺图或损坏失败 */
    bool failed = false;
    /** 失败时的脱敏提示文本（不暴露完整磁盘路径） */
    std::string statusText;
    /** 渲染线程持有的原图 D3D11 SRV 指针 */
    ID3D11ShaderResourceView* srv = nullptr;
    /** 渲染线程持有的预计算毛玻璃模糊纹理 SRV 指针（用于玻璃卡片透射） */
    ID3D11ShaderResourceView* blurredSrv = nullptr;
    /** 原图纹理宽度（像素） */
    std::uint32_t width = 0;
    /** 原图纹理高度（像素） */
    std::uint32_t height = 0;
};

/**
 * @brief 双窗口壁纸与草稿预览管理器
 */
class WallpaperManager {
public:
    /** 纹理上传最大边长限制（兼顾高分屏清晰度与显存占用） */
    static constexpr std::uint32_t kMaxTextureEdge = 2560U;

    /**
     * @brief 构造壁纸管理器
     *
     * @param appearanceDir 外观资源目录（默认 %AppData%\QuickClip\appearance）
     * @param maxImageBytes 允许的最大源图文件字节数
     * @param maxImagePixels 允许的最大源图解码像素总数
     */
    explicit WallpaperManager(std::filesystem::path appearanceDir,
                              std::uint64_t maxImageBytes = core::kDefaultMaxImageBytes,
                              std::uint64_t maxImagePixels = core::kDefaultMaxImagePixels);

    /**
     * @brief 析构并停止后台线程、释放全部 GPU 纹理
     */
    ~WallpaperManager();

    WallpaperManager(const WallpaperManager&) = delete;
    WallpaperManager& operator=(const WallpaperManager&) = delete;

    /**
     * @brief 设置后台壁纸解码就绪时的主窗口重绘通知回调
     */
    void SetReadyCallback(std::function<void()> callback);

    /**
     * @brief 启动后台解码线程
     */
    void Start();

    /**
     * @brief 停止后台解码线程并清空待处理任务
     */
    void Stop();

    /**
     * @brief 返回外观资源目录路径
     */
    const std::filesystem::path& AppearanceDir() const noexcept { return appearanceDir_; }

    /**
     * @brief 根据当前配置异步加载两个窗口已保存的壁纸纹理（缺图时回退默认且不覆写配置）
     */
    void SyncFromConfig(const core::WallpaperConfig& clipboardCfg,
                        const core::WallpaperConfig& settingsCfg);

    /**
     * @brief 为设置页草稿预览槽请求异步解码指定本地图片文件（不写入外观目录，不改动配置）
     */
    void RequestDraftPreviewFile(const std::filesystem::path& sourcePath);

    /**
     * @brief 清空草稿预览槽纹理
     */
    void ClearDraftPreview() noexcept;

    /**
     * @brief 将草稿壁纸确认应用到目标窗口：校验并原子复制到外观目录，返回更新后的配置
     * @details 若 newSourcePath 非空则校验并复制新图片，同时清理该目标旧壁纸文件；
     *          若 newSourcePath 为空则沿用 currentConfig.fileName 并更新裁剪与遮罩参数。
     *          失败时不修改已有外观文件与配置。
     *
     * @param target 目标窗口
     * @param currentConfig 目标窗口当前已生效配置
     * @param newSourcePath 可选的新本地图片路径（未重新选图时为空）
     * @param centerX 新裁剪中心 X
     * @param centerY 新裁剪中心 Y
     * @param zoom 新缩放倍率
     * @param scrimOpacity 新对比遮罩不透明度
     * @param outAppliedConfig 输出应用成功后的新配置
     * @param outError 输出失败原因
     * @return true 应用成功；false 校验或写入失败（原配置未受影响）
     */
    bool ApplyWallpaper(WallpaperTarget target,
                        const core::WallpaperConfig& currentConfig,
                        const std::filesystem::path& newSourcePath,
                        float centerX,
                        float centerY,
                        float zoom,
                        float scrimOpacity,
                        core::WallpaperConfig& outAppliedConfig,
                        std::string& outError);

    /**
     * @brief 恢复指定目标窗口为默认无壁纸状态（仅删除该目标窗口的受管壁纸，不影响另一窗口）
     */
    void ClearTargetWallpaper(WallpaperTarget target, core::WallpaperConfig& inOutConfig);

    /**
     * @brief 在渲染线程将后台解码完成的壁纸上传为 D3D11 纹理
     */
    void PumpUploads(ID3D11Device* device);

    /**
     * @brief 设备丢失或退出时仅释放 GPU 纹理，不改变已保存配置，待设备恢复后可重新加载
     */
    void ReleaseGpuResources() noexcept;

    /**
     * @brief 释放当前帧内被替换或清空的退役壁纸 D3D11 SRV（应在帧提交 Present 之后调用）
     */
    void FlushRetiredTextures() noexcept;

    /**
     * @brief 返回当前等待帧末释放的退役壁纸 SRV 数量（供单元测试验证生命周期）
     */
    std::size_t PendingRetiredCount() const noexcept { return retiredSrvs_.size(); }

    /**
     * @brief 设备重建完成后重新请求加载当前已登记槽位的壁纸纹理
     */
    void ReloadAfterDeviceRestored();

    /**
     * @brief 获取指定槽位的当前纹理视图（仅限渲染线程调用）
     */
    WallpaperTextureView GetTextureView(WallpaperSlot slot) const;

    /**
     * @brief 使用 WIC 校验并解码任意本地常见图片（PNG/JPG/BMP/WEBP/GIF），可供单测直接验证
     *
     * @param filePath 图片路径
     * @param maxBytes 允许最大字节数
     * @param maxPixels 允许最大像素数
     * @param maxEdge 输出最大边长（超限时等比缩放，0 表示不缩放）
     * @param outError 失败说明
     * @return std::optional<modules::image::DecodedRgbaImage> 成功时返回 RGBA32 图像
     */
    static std::optional<modules::image::DecodedRgbaImage> DecodeLocalImageFile(
        const std::filesystem::path& filePath,
        std::uint64_t maxBytes,
        std::uint64_t maxPixels,
        std::uint32_t maxEdge,
        std::string& outError);

    /**
     * @brief 弹出 Windows 原生本地图片选择框（过滤 PNG/JPG/JPEG/BMP/WEBP）
     *
     * @param owner 父窗口句柄
     * @param outPath 用户选中的图片路径
     * @return true 用户选择了有效文件；false 用户取消
     */
    static bool BrowseLocalImageFile(HWND owner, std::filesystem::path& outPath);

    /**
     * @brief 为给定 RGBA32 原图生成低分辨率高斯近似毛玻璃模糊图像（后台调用，供玻璃卡片透射与单测使用）
     *
     * @param source 源 RGBA32 图像
     * @param maxBlurEdge 模糊纹理最大边长（默认 256 像素，极低显存与计算开销）
     * @param radius 盒式模糊半径（3 次叠代近似高斯模糊）
     * @return modules::image::DecodedRgbaImage 模糊后的 RGBA32 图像
     */
    static modules::image::DecodedRgbaImage GenerateFrostedBlurImage(
        const modules::image::DecodedRgbaImage& source,
        std::uint32_t maxBlurEdge = 256U,
        int radius = 7);

    /**
     * @brief 按统一绘制顺序在指定矩形内绘制壁纸底图与增强对比遮罩（预览与实际窗口共用）
     */
    static bool DrawWallpaperWithScrim(ImDrawList* drawList,
                                       const ImVec2& rectMin,
                                       const ImVec2& rectMax,
                                       const WallpaperTextureView& texView,
                                       const core::WallpaperConfig& config,
                                       const UiThemePalette& palette,
                                       float rounding = 0.0f) noexcept;

    /**
     * @brief 在指定矩形绘制 M3 毛玻璃拟态表面（有壁纸时实时透射对应区域模糊壁纸，无壁纸时呈现柔和 Tonal 玻璃）
     *
     * @param drawList 目标 ImGui 绘制列表
     * @param panelMin 玻璃面板左上角屏幕坐标
     * @param panelMax 玻璃面板右下角屏幕坐标
     * @param windowMin 宿主窗口左上角屏幕坐标（用于计算局部 UV 映射）
     * @param windowMax 宿主窗口右下角屏幕坐标
     * @param texView 当前窗口壁纸纹理视图
     * @param config 当前窗口壁纸裁剪配置
     * @param palette 当前 M3 主题调色板
     * @param surfaceTint 玻璃表面叠加底色（含透明度）
     * @param borderColor 外描边颜色
     * @param rounding 圆角半径
     * @param borderThickness 描边粗细
     */
    static void DrawGlassPanel(ImDrawList* drawList,
                               const ImVec2& panelMin,
                               const ImVec2& panelMax,
                               const ImVec2& windowMin,
                               const ImVec2& windowMax,
                               const WallpaperTextureView& texView,
                               const core::WallpaperConfig& config,
                               const UiThemePalette& palette,
                               const ImVec4& surfaceTint,
                               const ImVec4& borderColor,
                               float rounding,
                               float borderThickness = 1.0f) noexcept;

private:
    struct DecodeJob {
        WallpaperSlot slot = WallpaperSlot::Clipboard;
        std::uint64_t generation = 0;
        std::filesystem::path filePath;
    };

    struct DecodedUpload {
        WallpaperSlot slot = WallpaperSlot::Clipboard;
        std::uint64_t generation = 0;
        bool success = false;
        std::string statusText;
        modules::image::DecodedRgbaImage image;
        modules::image::DecodedRgbaImage blurredImage;
    };

    struct SlotState {
        std::filesystem::path expectedPath;
        std::uint64_t generation = 0;
        bool ready = false;
        bool failed = false;
        std::string statusText;
        ID3D11ShaderResourceView* srv = nullptr;
        ID3D11ShaderResourceView* blurredSrv = nullptr;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
    };

    static constexpr std::size_t SlotIndex(WallpaperSlot slot) noexcept {
        return static_cast<std::size_t>(slot);
    }

    void EnqueueSlotLoad(WallpaperSlot slot, const std::filesystem::path& path);
    void ClearSlotTexture(std::size_t idx) noexcept;
    void RetireSrv(ID3D11ShaderResourceView* srv) noexcept;
    void WorkerLoop();

    std::filesystem::path appearanceDir_;
    const std::uint64_t maxImageBytes_;
    const std::uint64_t maxImagePixels_;
    std::function<void()> onReady_;

    std::mutex jobMutex_;
    std::condition_variable jobCv_;
    std::deque<DecodeJob> jobQueue_;
    bool running_ = false;
    bool stopping_ = false;
    std::thread workerThread_;

    std::mutex uploadMutex_;
    std::deque<DecodedUpload> uploadQueue_;

    /** 三个纹理槽（Clipboard / Settings / DraftPreview），仅在主/渲染线程读写 GPU 指针 */
    std::array<SlotState, 3> slots_{};
    /** 帧内替换或清空后等待本帧 Present 完成再释放的退役 SRV 队列 */
    std::vector<ID3D11ShaderResourceView*> retiredSrvs_;
};

}  // namespace quickclip::ui
