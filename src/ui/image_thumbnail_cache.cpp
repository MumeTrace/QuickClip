/**
 * @file image_thumbnail_cache.cpp
 * @brief 按需异步图片缩略图解码与 DirectX 11 纹理 LRU 缓存实现
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "ui/image_thumbnail_cache.h"

#include <limits>
#include <vector>

#include "core/exceptions.h"

namespace quickclip::ui {

ImageThumbnailCache::ImageThumbnailCache(storage::SqliteStorage& storage, std::uint64_t vramBudgetBytes)
    : storage_(storage), vramBudgetBytes_(vramBudgetBytes) {}

ImageThumbnailCache::~ImageThumbnailCache() {
    Stop();
    ClearGpuTextures(false);
}

void ImageThumbnailCache::SetReadyCallback(std::function<void()> callback) {
    std::lock_guard<std::mutex> lock(requestMutex_);
    onReady_ = std::move(callback);
}

void ImageThumbnailCache::Start() {
    std::lock_guard<std::mutex> lock(requestMutex_);
    if (running_) {
        return;
    }
    stopping_ = false;
    running_ = true;
    workerThread_ = std::thread(&ImageThumbnailCache::WorkerLoop, this);
}

void ImageThumbnailCache::Stop() {
    {
        std::lock_guard<std::mutex> lock(requestMutex_);
        if (!running_) {
            return;
        }
        stopping_ = true;
        requestQueue_.clear();
        pendingIds_.clear();
    }
    requestCv_.notify_all();

    if (workerThread_.joinable()) {
        workerThread_.join();
    }

    {
        std::lock_guard<std::mutex> lock(requestMutex_);
        running_ = false;
    }
    {
        std::lock_guard<std::mutex> uLock(uploadMutex_);
        uploadQueue_.clear();
    }
}

void ImageThumbnailCache::SetWindowVisible(bool visible) {
    windowVisible_.store(visible, std::memory_order_release);
    if (!visible) {
        // 窗口隐藏时取消尚未开始的排队解码任务，避免后台无谓消耗 CPU
        std::lock_guard<std::mutex> lock(requestMutex_);
        requestQueue_.clear();
        pendingIds_.clear();
    }
}

void ImageThumbnailCache::PumpUploads(ID3D11Device* device) {
    if (device == nullptr) {
        return;
    }

    std::deque<DecodedUpload> batch;
    {
        std::lock_guard<std::mutex> lock(uploadMutex_);
        batch.swap(uploadQueue_);
    }

    if (batch.empty()) {
        return;
    }

    for (auto& item : batch) {
        auto& entry = cache_[item.clipId];
        if (entry.srv != nullptr) {
            RetireSrv(entry.srv);
            entry.srv = nullptr;
            currentVramBytes_ = (currentVramBytes_ >= entry.vramBytes) ? (currentVramBytes_ - entry.vramBytes) : 0;
            entry.vramBytes = 0;
        }

        entry.lastUsedTick = ++accessTick_;
        if (item.state != ThumbnailState::Ready || item.image.width == 0U || item.image.height == 0U) {
            entry.state = item.state;
            continue;
        }

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = item.image.width;
        desc.Height = item.image.height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA initData{};
        initData.pSysMem = item.image.rgba.data();
        initData.SysMemPitch = item.image.width * 4U;

        ID3D11Texture2D* texture = nullptr;
        HRESULT hr = device->CreateTexture2D(&desc, &initData, &texture);
        if (FAILED(hr) || texture == nullptr) {
            entry.state = ThumbnailState::Failed;
            continue;
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = desc.Format;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MipLevels = 1;

        ID3D11ShaderResourceView* srv = nullptr;
        hr = device->CreateShaderResourceView(texture, &srvDesc, &srv);
        texture->Release();

        if (FAILED(hr) || srv == nullptr) {
            entry.state = ThumbnailState::Failed;
            continue;
        }

        entry.state = ThumbnailState::Ready;
        entry.srv = srv;
        entry.width = item.image.width;
        entry.height = item.image.height;
        entry.vramBytes = static_cast<std::uint64_t>(item.image.width) * static_cast<std::uint64_t>(item.image.height) * 4ULL;
        currentVramBytes_ += entry.vramBytes;
    }

    EnforceVramBudget();
}

ThumbnailView ImageThumbnailCache::GetOrRequest(std::int64_t clipId,
                                                const std::string& relpath,
                                                const std::string& formatStr) {
    ThumbnailView view;
    if (relpath.empty()) {
        view.state = ThumbnailState::Missing;
        return view;
    }

    const auto it = cache_.find(clipId);
    if (it != cache_.end()) {
        it->second.lastUsedTick = ++accessTick_;
        view.state = it->second.state;
        view.srv = it->second.srv;
        view.width = it->second.width;
        view.height = it->second.height;
        return view;
    }

    // 窗口隐藏时不排新任务
    if (!windowVisible_.load(std::memory_order_acquire)) {
        view.state = ThumbnailState::Loading;
        return view;
    }

    {
        std::lock_guard<std::mutex> lock(requestMutex_);
        if (running_ && !stopping_ && pendingIds_.insert(clipId).second) {
            requestQueue_.push_back(DecodeRequest{clipId, relpath, formatStr});
            requestCv_.notify_one();
        }
    }

    view.state = ThumbnailState::Loading;
    return view;
}

void ImageThumbnailCache::Invalidate(std::int64_t clipId) {
    const auto it = cache_.find(clipId);
    if (it != cache_.end()) {
        if (it->second.srv != nullptr) {
            RetireSrv(it->second.srv);
            it->second.srv = nullptr;
            currentVramBytes_ =
                (currentVramBytes_ >= it->second.vramBytes) ? (currentVramBytes_ - it->second.vramBytes) : 0;
        }
        cache_.erase(it);
    }

    std::lock_guard<std::mutex> lock(requestMutex_);
    pendingIds_.erase(clipId);
}

void ImageThumbnailCache::ClearGpuTextures(bool deferRelease) noexcept {
    for (auto& [id, entry] : cache_) {
        if (entry.srv != nullptr) {
            RetireSrv(entry.srv);
            entry.srv = nullptr;
        }
    }
    cache_.clear();
    currentVramBytes_ = 0;

    {
        std::lock_guard<std::mutex> lock(requestMutex_);
        pendingIds_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(uploadMutex_);
        uploadQueue_.clear();
    }

    if (!deferRelease) {
        FlushRetiredTextures();
    }
}

void ImageThumbnailCache::RetireSrv(ID3D11ShaderResourceView* srv) noexcept {
    if (srv != nullptr) {
        retiredSrvs_.push_back(srv);
    }
}

void ImageThumbnailCache::FlushRetiredTextures() noexcept {
    for (ID3D11ShaderResourceView* srv : retiredSrvs_) {
        if (srv != nullptr) {
            srv->Release();
        }
    }
    retiredSrvs_.clear();
}

void ImageThumbnailCache::EnforceVramBudget() {
    while (currentVramBytes_ > vramBudgetBytes_) {
        auto victim = cache_.end();
        std::uint64_t oldestTick = (std::numeric_limits<std::uint64_t>::max)();

        for (auto it = cache_.begin(); it != cache_.end(); ++it) {
            if (it->second.srv != nullptr && it->second.lastUsedTick < oldestTick) {
                oldestTick = it->second.lastUsedTick;
                victim = it;
            }
        }

        if (victim == cache_.end()) {
            break;
        }

        RetireSrv(victim->second.srv);
        victim->second.srv = nullptr;
        currentVramBytes_ =
            (currentVramBytes_ >= victim->second.vramBytes) ? (currentVramBytes_ - victim->second.vramBytes) : 0;
        cache_.erase(victim);
    }
}

void ImageThumbnailCache::WorkerLoop() {
    while (true) {
        DecodeRequest req;
        std::function<void()> readyCallback;
        {
            std::unique_lock<std::mutex> lock(requestMutex_);
            requestCv_.wait(lock, [this]() { return stopping_ || !requestQueue_.empty(); });
            if (stopping_) {
                break;
            }
            req = std::move(requestQueue_.front());
            requestQueue_.pop_front();
            readyCallback = onReady_;
        }

        DecodedUpload upload;
        upload.clipId = req.clipId;

        if (!windowVisible_.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> lock(requestMutex_);
            pendingIds_.erase(req.clipId);
            continue;
        }

        try {
            const auto fmtOpt = modules::image::ImageFormatFromString(req.formatStr);
            if (!fmtOpt.has_value()) {
                upload.state = ThumbnailState::Failed;
            } else {
                const auto rawBytes = storage_.ReadAssetBytes(req.relpath);
                auto thumbOpt = modules::image::ImageCodec::DecodeThumbnail(
                    rawBytes, *fmtOpt, kThumbMaxWidth, kThumbMaxHeight);
                if (thumbOpt.has_value()) {
                    upload.state = ThumbnailState::Ready;
                    upload.image = std::move(*thumbOpt);
                } else {
                    upload.state = ThumbnailState::Failed;
                }
            }
        } catch (const core::CacheFileMissingException&) {
            upload.state = ThumbnailState::Missing;
        } catch (...) {
            upload.state = ThumbnailState::Failed;
        }

        {
            std::lock_guard<std::mutex> uLock(uploadMutex_);
            uploadQueue_.push_back(std::move(upload));
        }
        {
            std::lock_guard<std::mutex> rLock(requestMutex_);
            pendingIds_.erase(req.clipId);
        }

        if (readyCallback) {
            readyCallback();
        }
    }
}

}  // namespace quickclip::ui
