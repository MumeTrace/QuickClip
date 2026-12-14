/**
 * @file image_thumbnail_cache.h
 * @brief 按需异步图片缩略图解码与 DirectX 11 纹理 LRU 缓存管理模块
 * @details 负责列表可见行的图片预览加载：
 *          1. 窗口隐藏时不排新任务；
 *          2. 后台线程读取受管原图并缩放生成 RGBA32 缩略图，渲染线程创建 D3D11 SRV 纹理；
 *          3. 按显存预算执行 LRU 淘汰，避免长列表滚动造成显存无界增长；
 *          4. 原图缓存缺失时标记为失效状态，不阻断列表渲染。
 * @author MumeTrace
 * @date 2026-12-09
 */

#pragma once

#include <d3d11.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "modules/image/image_codec.h"
#include "storage/sqlite_storage.h"

namespace quickclip::ui {

/**
 * @brief 单个条目的缩略图加载状态
 */
enum class ThumbnailState {
    /** 正在后台排队或解码中 */
    Loading = 0,
    /** GPU 纹理已就绪，可直接绘制 */
    Ready = 1,
    /** 原图受管缓存文件已缺失 */
    Missing = 2,
    /** 图片数据损坏或无法创建纹理 */
    Failed = 3
};

/**
 * @brief 查询单条记录缩略图时返回给主界面的视图结构
 */
struct ThumbnailView {
    /** 加载状态 */
    ThumbnailState state = ThumbnailState::Loading;
    /** D3D11 着色器资源视图指针（仅 Ready 时非空，生命周期由缓存管理器持有） */
    ID3D11ShaderResourceView* srv = nullptr;
    /** 缩略图宽度（像素） */
    std::uint32_t width = 0;
    /** 缩略图高度（像素） */
    std::uint32_t height = 0;
};

/**
 * @brief 异步图片缩略图与 DirectX 11 纹理 LRU 缓存
 */
class ImageThumbnailCache {
public:
    /** 默认显存预算上限：16 MiB */
    static constexpr std::uint64_t kDefaultVramBudgetBytes = 16ULL * 1024ULL * 1024ULL;
    /** 列表卡片缩略图最大宽度（像素） */
    static constexpr std::uint32_t kThumbMaxWidth = 144;
    /** 列表卡片缩略图最大高度（像素） */
    static constexpr std::uint32_t kThumbMaxHeight = 96;

    /**
     * @brief 构造缩略图缓存管理器
     *
     * @param storage SQLite 存储管理器引用
     * @param vramBudgetBytes GPU 纹理显存预算上限（字节）
     */
    explicit ImageThumbnailCache(storage::SqliteStorage& storage,
                                 std::uint64_t vramBudgetBytes = kDefaultVramBudgetBytes);

    /**
     * @brief 析构并停止后台解码线程、释放全部 GPU 纹理
     */
    ~ImageThumbnailCache();

    ImageThumbnailCache(const ImageThumbnailCache&) = delete;
    ImageThumbnailCache& operator=(const ImageThumbnailCache&) = delete;

    /**
     * @brief 设置缩略图就绪时的主窗口重绘通知回调
     *
     * @param callback 跨线程安全通知回调
     */
    void SetReadyCallback(std::function<void()> callback);

    /**
     * @brief 启动后台缩略图解码线程
     */
    void Start();

    /**
     * @brief 停止后台解码线程并清空排队任务（退出时在销毁 D3D11 设备前调用）
     */
    void Stop();

    /**
     * @brief 通知缓存当前窗口显隐状态；隐藏时清空待解码队列且不再受理新请求
     *
     * @param visible true 窗口可见；false 窗口隐藏
     */
    void SetWindowVisible(bool visible);

    /**
     * @brief 在渲染线程中将后台解码完成的缩略图上传为 D3D11 纹理并执行显存 LRU 淘汰
     *
     * @param device DirectX 11 设备指针
     */
    void PumpUploads(ID3D11Device* device);

    /**
     * @brief 获取指定记录的缩略图状态；若未缓存且窗口可见则按需投递后台解码
     *
     * @param clipId 记录稳定 ID
     * @param relpath 受管缓存相对路径
     * @param formatStr 格式字符串（"png" / "dibv5" / "dib"）
     * @return ThumbnailView 缩略图状态与纹理句柄
     */
    ThumbnailView GetOrRequest(std::int64_t clipId,
                               const std::string& relpath,
                               const std::string& formatStr);

    /**
     * @brief 使指定记录的纹理与状态失效（删除单条记录后调用；纹理延后至本帧提交结束后释放）
     *
     * @param clipId 被删记录 ID
     */
    void Invalidate(std::int64_t clipId);

    /**
     * @brief 清空缓存状态并回收 GPU 纹理（清空历史、隐藏窗口、设备重建或退出时调用）
     *
     * @param deferRelease true 仅将纹理移入待回收队列，留待本帧提交结束后由 FlushRetiredTextures 释放；
     *                     false 立即释放全部已缓存及待回收纹理（仅在渲染帧外调用）
     */
    void ClearGpuTextures(bool deferRelease = false) noexcept;

    /**
     * @brief 释放当前帧内已退役的全部 D3D11 SRV（应在 ImGui_ImplDX11_RenderDrawData 与 Present 之后调用）
     */
    void FlushRetiredTextures() noexcept;

    /**
     * @brief 返回当前等待帧末释放的退役 SRV 数量（供单元测试验证生命周期）
     */
    std::size_t PendingRetiredCount() const noexcept { return retiredSrvs_.size(); }

private:
    /** 后台待解码请求 */
    struct DecodeRequest {
        std::int64_t clipId = 0;
        std::string relpath;
        std::string formatStr;
    };

    /** 后台解码完成、等待渲染线程上传至 GPU 的结果 */
    struct DecodedUpload {
        std::int64_t clipId = 0;
        ThumbnailState state = ThumbnailState::Failed;
        modules::image::DecodedRgbaImage image;
    };

    /** 渲染线程持有的 GPU 纹理缓存项 */
    struct CacheEntry {
        ThumbnailState state = ThumbnailState::Loading;
        ID3D11ShaderResourceView* srv = nullptr;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint64_t vramBytes = 0;
        std::uint64_t lastUsedTick = 0;
    };

    /**
     * @brief 后台解码线程主循环
     */
    void WorkerLoop();

    /**
     * @brief 将不再使用的 SRV 移入帧末延迟回收队列，防止渲染帧提交前提前释放导致悬空指针
     *
     * @param srv 待回收的 D3D11 着色器资源视图指针
     */
    void RetireSrv(ID3D11ShaderResourceView* srv) noexcept;

    /**
     * @brief 当总显存占用超出预算时，按最久未使用顺序淘汰多余 GPU 纹理至延迟回收队列
     */
    void EnforceVramBudget();

    /** 存储层引用 */
    storage::SqliteStorage& storage_;
    /** 显存预算上限（字节） */
    const std::uint64_t vramBudgetBytes_;
    /** 窗口当前可见标志 */
    std::atomic<bool> windowVisible_{false};
    /** 缩略图就绪通知回调 */
    std::function<void()> onReady_;

    /** 请求队列与工作线程同步状态 */
    std::mutex requestMutex_;
    std::condition_variable requestCv_;
    std::deque<DecodeRequest> requestQueue_;
    std::unordered_set<std::int64_t> pendingIds_;
    bool running_ = false;
    bool stopping_ = false;
    std::thread workerThread_;

    /** 已解码待上传队列 */
    std::mutex uploadMutex_;
    std::deque<DecodedUpload> uploadQueue_;

    /** 渲染线程独占的纹理缓存表、LRU 计数与帧末待释放 SRV 队列 */
    std::unordered_map<std::int64_t, CacheEntry> cache_;
    std::vector<ID3D11ShaderResourceView*> retiredSrvs_;
    std::uint64_t currentVramBytes_ = 0;
    std::uint64_t accessTick_ = 0;
};

}  // namespace quickclip::ui
