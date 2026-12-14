/**
 * @file wallpaper_manager.cpp
 * @brief 双窗口独立壁纸本地外观目录存储、后台 WIC 解码与 DirectX 11 纹理复用实现
 * @author MumeTrace
 * @date 2026-12-09
 */

#include "ui/wallpaper_manager.h"

#include <commdlg.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>
#include <vector>

#include "core/logger.h"

namespace quickclip::ui {

namespace {

/**
 * @brief 线程局部 COM 初始化守卫（兼容已初始化 STA/MTA 的线程）
 */
class ScopedWallpaperCom {
public:
    ScopedWallpaperCom() noexcept {
        hr_ = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr_)) {
            needUninit_ = true;
        }
    }

    ~ScopedWallpaperCom() {
        if (needUninit_) {
            CoUninitialize();
        }
    }

    ScopedWallpaperCom(const ScopedWallpaperCom&) = delete;
    ScopedWallpaperCom& operator=(const ScopedWallpaperCom&) = delete;

private:
    HRESULT hr_ = E_FAIL;
    bool needUninit_ = false;
};

/**
 * @brief 提取安全的规范化小写扩展名（仅白名单常见图片扩展名）
 */
std::string NormalizeWallpaperExtension(const std::filesystem::path& path) {
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".webp" || ext == ".gif") {
        return ext;
    }
    return ".png";
}

/**
 * @brief 根据解码后的 RGBA32 像素创建 DirectX 11 2D 纹理与着色器资源视图
 */
ID3D11ShaderResourceView* CreateSrvFromRgba(ID3D11Device* device,
                                            const modules::image::DecodedRgbaImage& image) noexcept {
    if (device == nullptr || image.width == 0U || image.height == 0U) {
        return nullptr;
    }
    const std::size_t expectedBytes =
        static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height) * 4U;
    if (image.rgba.size() < expectedBytes) {
        return nullptr;
    }

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = image.width;
    texDesc.Height = image.height;
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.Usage = D3D11_USAGE_IMMUTABLE;
    texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = image.rgba.data();
    initData.SysMemPitch = image.width * 4U;

    ID3D11Texture2D* texture = nullptr;
    if (FAILED(device->CreateTexture2D(&texDesc, &initData, &texture)) || texture == nullptr) {
        return nullptr;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = texDesc.Format;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;
    srvDesc.Texture2D.MostDetailedMip = 0;

    ID3D11ShaderResourceView* srv = nullptr;
    const HRESULT hr = device->CreateShaderResourceView(texture, &srvDesc, &srv);
    texture->Release();
    if (FAILED(hr)) {
        return nullptr;
    }
    return srv;
}

/**
 * @brief 原子复制本地图片到受管外观目录
 */
bool AtomicCopyFile(const std::filesystem::path& src, const std::filesystem::path& dst) {
    std::error_code ec;
    if (dst.has_parent_path()) {
        std::filesystem::create_directories(dst.parent_path(), ec);
        if (ec) {
            return false;
        }
    }

    const std::filesystem::path tmp = dst.wstring() + L".tmp";
    std::ifstream ifs(src, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return false;
        }
        std::vector<char> buf(65536U);
        while (ifs) {
            ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const std::streamsize got = ifs.gcount();
            if (got > 0) {
                ofs.write(buf.data(), got);
                if (!ofs.good()) {
                    return false;
                }
            }
        }
        ofs.flush();
        if (!ofs.good()) {
            return false;
        }
    }

    if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

}  // namespace

WallpaperManager::WallpaperManager(std::filesystem::path appearanceDir,
                                   std::uint64_t maxImageBytes,
                                   std::uint64_t maxImagePixels)
    : appearanceDir_(std::move(appearanceDir)),
      maxImageBytes_(maxImageBytes),
      maxImagePixels_(maxImagePixels) {}

WallpaperManager::~WallpaperManager() {
    Stop();
    ReleaseGpuResources();
}

void WallpaperManager::SetReadyCallback(std::function<void()> callback) {
    onReady_ = std::move(callback);
}

void WallpaperManager::Start() {
    std::lock_guard<std::mutex> lock(jobMutex_);
    if (running_) {
        return;
    }
    stopping_ = false;
    running_ = true;
    workerThread_ = std::thread(&WallpaperManager::WorkerLoop, this);
}

void WallpaperManager::Stop() {
    {
        std::lock_guard<std::mutex> lock(jobMutex_);
        if (!running_) {
            return;
        }
        stopping_ = true;
        jobQueue_.clear();
    }
    jobCv_.notify_all();
    if (workerThread_.joinable()) {
        workerThread_.join();
    }
    {
        std::lock_guard<std::mutex> lock(jobMutex_);
        running_ = false;
        stopping_ = false;
    }
    {
        std::lock_guard<std::mutex> lock(uploadMutex_);
        uploadQueue_.clear();
    }
}

void WallpaperManager::ClearSlotTexture(std::size_t idx) noexcept {
    if (idx >= slots_.size()) {
        return;
    }
    // 槽位纹理可能已在当前帧写入 ImDrawList，先移入退役队列，留待帧末 Present 后再 Release
    if (slots_[idx].srv != nullptr) {
        RetireSrv(slots_[idx].srv);
        slots_[idx].srv = nullptr;
    }
    if (slots_[idx].blurredSrv != nullptr) {
        RetireSrv(slots_[idx].blurredSrv);
        slots_[idx].blurredSrv = nullptr;
    }
    slots_[idx].ready = false;
    slots_[idx].width = 0;
    slots_[idx].height = 0;
}

void WallpaperManager::RetireSrv(ID3D11ShaderResourceView* srv) noexcept {
    if (srv != nullptr) {
        retiredSrvs_.push_back(srv);
    }
}

void WallpaperManager::FlushRetiredTextures() noexcept {
    for (ID3D11ShaderResourceView* srv : retiredSrvs_) {
        if (srv != nullptr) {
            srv->Release();
        }
    }
    retiredSrvs_.clear();
}

void WallpaperManager::EnqueueSlotLoad(WallpaperSlot slot, const std::filesystem::path& path) {
    const std::size_t idx = SlotIndex(slot);
    if (path.empty()) {
        ClearSlotTexture(idx);
        slots_[idx].expectedPath.clear();
        slots_[idx].failed = false;
        slots_[idx].statusText.clear();
        ++slots_[idx].generation;
        return;
    }

    // 同路径且纹理已就绪时直接复用，避免重复解码
    if (slots_[idx].expectedPath == path && slots_[idx].ready && slots_[idx].srv != nullptr) {
        return;
    }

    ClearSlotTexture(idx);
    slots_[idx].expectedPath = path;
    slots_[idx].failed = false;
    slots_[idx].statusText.clear();
    const std::uint64_t gen = ++slots_[idx].generation;

    {
        std::lock_guard<std::mutex> lock(jobMutex_);
        // 移除同槽位的过时排队任务
        jobQueue_.erase(
            std::remove_if(jobQueue_.begin(), jobQueue_.end(), [slot](const DecodeJob& j) {
                return j.slot == slot;
            }),
            jobQueue_.end());
        jobQueue_.push_back(DecodeJob{slot, gen, path});
    }
    jobCv_.notify_one();
}

void WallpaperManager::SyncFromConfig(const core::WallpaperConfig& clipboardCfg,
                                      const core::WallpaperConfig& settingsCfg) {
    const std::filesystem::path clipPath =
        clipboardCfg.fileName.empty() ? std::filesystem::path() : (appearanceDir_ / clipboardCfg.fileName);
    const std::filesystem::path setPath =
        settingsCfg.fileName.empty() ? std::filesystem::path() : (appearanceDir_ / settingsCfg.fileName);

    EnqueueSlotLoad(WallpaperSlot::Clipboard, clipPath);
    EnqueueSlotLoad(WallpaperSlot::Settings, setPath);
}

void WallpaperManager::RequestDraftPreviewFile(const std::filesystem::path& sourcePath) {
    EnqueueSlotLoad(WallpaperSlot::DraftPreview, sourcePath);
}

void WallpaperManager::ClearDraftPreview() noexcept {
    const std::size_t idx = SlotIndex(WallpaperSlot::DraftPreview);
    ClearSlotTexture(idx);
    slots_[idx].expectedPath.clear();
    slots_[idx].failed = false;
    slots_[idx].statusText.clear();
    ++slots_[idx].generation;
}

bool WallpaperManager::ApplyWallpaper(WallpaperTarget target,
                                      const core::WallpaperConfig& currentConfig,
                                      const std::filesystem::path& newSourcePath,
                                      float centerX,
                                      float centerY,
                                      float zoom,
                                      float scrimOpacity,
                                      core::WallpaperConfig& outAppliedConfig,
                                      std::string& outError) {
    outError.clear();
    core::WallpaperConfig candidate = currentConfig;
    candidate.centerX = std::clamp(centerX, 0.0f, 1.0f);
    candidate.centerY = std::clamp(centerY, 0.0f, 1.0f);
    candidate.zoom = std::clamp(zoom, 1.0f, 4.0f);
    candidate.scrimOpacity = std::clamp(scrimOpacity, 0.0f, 0.85f);

    std::string oldFileToRemove;
    std::filesystem::path finalPath;

    if (!newSourcePath.empty()) {
        // 先校验图片格式、字节数与像素预算，失败时完全不触碰现有外观目录与配置
        std::string decodeErr;
        const auto decodedOpt =
            DecodeLocalImageFile(newSourcePath, maxImageBytes_, maxImagePixels_, kMaxTextureEdge, decodeErr);
        if (!decodedOpt.has_value()) {
            outError = decodeErr.empty() ? "无法解码所选图片，请更换常见 PNG/JPG/BMP/WEBP 文件" : decodeErr;
            return false;
        }

        const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
        const std::string prefix = (target == WallpaperTarget::Clipboard) ? "clipboard_" : "settings_";
        const std::string ext = NormalizeWallpaperExtension(newSourcePath);
        const std::string newFileName = prefix + std::to_string(nowMs) + ext;
        finalPath = appearanceDir_ / newFileName;

        if (!AtomicCopyFile(newSourcePath, finalPath)) {
            outError = "写入外观资源目录失败，已保留原壁纸配置";
            return false;
        }

        if (!currentConfig.fileName.empty() && currentConfig.fileName != newFileName) {
            oldFileToRemove = currentConfig.fileName;
        }
        candidate.fileName = newFileName;

        // 顺手将已校验解码的像素直接投递到渲染上传队列，应用后无需再次读盘解码
        const WallpaperSlot targetSlot =
            (target == WallpaperTarget::Clipboard) ? WallpaperSlot::Clipboard : WallpaperSlot::Settings;
        const std::size_t idx = SlotIndex(targetSlot);
        ClearSlotTexture(idx);
        slots_[idx].expectedPath = finalPath;
        slots_[idx].failed = false;
        slots_[idx].statusText.clear();
        const std::uint64_t gen = ++slots_[idx].generation;

        auto blurred = GenerateFrostedBlurImage(*decodedOpt);
        {
            std::lock_guard<std::mutex> lock(uploadMutex_);
            uploadQueue_.push_back(DecodedUpload{targetSlot, gen, true, {}, *decodedOpt, std::move(blurred)});
        }
        if (onReady_) {
            onReady_();
        }
    } else if (!candidate.fileName.empty()) {
        finalPath = appearanceDir_ / candidate.fileName;
        const WallpaperSlot targetSlot =
            (target == WallpaperTarget::Clipboard) ? WallpaperSlot::Clipboard : WallpaperSlot::Settings;
        EnqueueSlotLoad(targetSlot, finalPath);
    }

    if (!oldFileToRemove.empty()) {
        std::error_code ec;
        std::filesystem::remove(appearanceDir_ / oldFileToRemove, ec);
    }

    outAppliedConfig = std::move(candidate);
    return true;
}

void WallpaperManager::ClearTargetWallpaper(WallpaperTarget target, core::WallpaperConfig& inOutConfig) {
    if (!inOutConfig.fileName.empty()) {
        std::error_code ec;
        std::filesystem::remove(appearanceDir_ / inOutConfig.fileName, ec);
    }
    inOutConfig = core::WallpaperConfig{};
    const WallpaperSlot slot =
        (target == WallpaperTarget::Clipboard) ? WallpaperSlot::Clipboard : WallpaperSlot::Settings;
    EnqueueSlotLoad(slot, {});
}

void WallpaperManager::PumpUploads(ID3D11Device* device) {
    if (device == nullptr) {
        return;
    }

    std::deque<DecodedUpload> pending;
    {
        std::lock_guard<std::mutex> lock(uploadMutex_);
        pending.swap(uploadQueue_);
    }

    for (auto& item : pending) {
        const std::size_t idx = SlotIndex(item.slot);
        if (idx >= slots_.size() || item.generation != slots_[idx].generation) {
            continue;
        }
        ClearSlotTexture(idx);
        if (!item.success) {
            slots_[idx].failed = true;
            slots_[idx].statusText = std::move(item.statusText);
            continue;
        }

        ID3D11ShaderResourceView* srv = CreateSrvFromRgba(device, item.image);
        if (srv == nullptr) {
            slots_[idx].failed = true;
            slots_[idx].statusText = "纹理上传失败，已回退默认背景";
            continue;
        }

        slots_[idx].srv = srv;
        slots_[idx].blurredSrv = CreateSrvFromRgba(device, item.blurredImage);
        slots_[idx].width = item.image.width;
        slots_[idx].height = item.image.height;
        slots_[idx].ready = true;
        slots_[idx].failed = false;
        slots_[idx].statusText.clear();
    }
}

void WallpaperManager::ReleaseGpuResources() noexcept {
    // 设备丢失或重建仅释放 D3D11 纹理，保留 expectedPath 供恢复后重新加载，不覆盖配置
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        ClearSlotTexture(i);
    }
    FlushRetiredTextures();
}

void WallpaperManager::ReloadAfterDeviceRestored() {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].expectedPath.empty()) {
            const std::filesystem::path savedPath = slots_[i].expectedPath;
            EnqueueSlotLoad(static_cast<WallpaperSlot>(i), savedPath);
        }
    }
}

WallpaperTextureView WallpaperManager::GetTextureView(WallpaperSlot slot) const {
    const std::size_t idx = SlotIndex(slot);
    WallpaperTextureView view;
    if (idx >= slots_.size()) {
        return view;
    }
    view.ready = slots_[idx].ready && slots_[idx].srv != nullptr;
    view.failed = slots_[idx].failed;
    view.statusText = slots_[idx].statusText;
    view.srv = slots_[idx].srv;
    view.blurredSrv = slots_[idx].blurredSrv;
    view.width = slots_[idx].width;
    view.height = slots_[idx].height;
    return view;
}

std::optional<modules::image::DecodedRgbaImage> WallpaperManager::DecodeLocalImageFile(
    const std::filesystem::path& filePath,
    std::uint64_t maxBytes,
    std::uint64_t maxPixels,
    std::uint32_t maxEdge,
    std::string& outError) {
    outError.clear();
    std::error_code ec;
    if (!std::filesystem::exists(filePath, ec) || !std::filesystem::is_regular_file(filePath, ec)) {
        outError = "壁纸图片文件不存在，已回退默认背景";
        return std::nullopt;
    }

    const std::uint64_t fileSize = std::filesystem::file_size(filePath, ec);
    if (ec || fileSize == 0ULL) {
        outError = "壁纸图片文件为空或不可读";
        return std::nullopt;
    }
    if (fileSize > maxBytes) {
        outError = "壁纸文件超过体积上限（32 MiB）";
        return std::nullopt;
    }

    ScopedWallpaperCom comGuard;
    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory));
    if (FAILED(hr) || !factory) {
        outError = "系统图像解码组件初始化失败";
        return std::nullopt;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromFilename(
        filePath.c_str(),
        nullptr,
        GENERIC_READ,
        WICDecodeMetadataCacheOnDemand,
        &decoder);
    if (FAILED(hr) || !decoder) {
        outError = "不支持的图片格式或文件已损坏";
        return std::nullopt;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr) || !frame) {
        outError = "无法读取图片图像帧";
        return std::nullopt;
    }

    UINT srcW = 0;
    UINT srcH = 0;
    hr = frame->GetSize(&srcW, &srcH);
    if (FAILED(hr) || srcW == 0U || srcH == 0U) {
        outError = "图片尺寸无效";
        return std::nullopt;
    }

    // 解码前检查像素总量预算，防止超大分辨率图片耗尽内存
    if (static_cast<std::uint64_t>(srcW) > maxPixels / static_cast<std::uint64_t>(srcH)) {
        outError = "图片分辨率超过像素预算上限（3200 万像素）";
        return std::nullopt;
    }

    Microsoft::WRL::ComPtr<IWICBitmapSource> source = frame;
    UINT outW = srcW;
    UINT outH = srcH;

    if (maxEdge > 0U && (srcW > maxEdge || srcH > maxEdge)) {
        const double scale = std::min(
            static_cast<double>(maxEdge) / static_cast<double>(srcW),
            static_cast<double>(maxEdge) / static_cast<double>(srcH));
        outW = std::max<UINT>(1U, static_cast<UINT>(std::lround(static_cast<double>(srcW) * scale)));
        outH = std::max<UINT>(1U, static_cast<UINT>(std::lround(static_cast<double>(srcH) * scale)));

        Microsoft::WRL::ComPtr<IWICBitmapScaler> scaler;
        hr = factory->CreateBitmapScaler(&scaler);
        if (SUCCEEDED(hr) && scaler &&
            SUCCEEDED(scaler->Initialize(frame.Get(), outW, outH, WICBitmapInterpolationModeFant))) {
            source = scaler;
        } else {
            outW = srcW;
            outH = srcH;
        }
    }

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr) || !converter) {
        outError = "无法创建像素格式转换器";
        return std::nullopt;
    }

    hr = converter->Initialize(
        source.Get(),
        GUID_WICPixelFormat32bppRGBA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0,
        WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        outError = "图片像素格式转换失败";
        return std::nullopt;
    }

    const std::uint64_t stride64 = static_cast<std::uint64_t>(outW) * 4ULL;
    const std::uint64_t total64 = stride64 * static_cast<std::uint64_t>(outH);
    if (stride64 > (std::numeric_limits<UINT>::max)() || total64 > (std::numeric_limits<UINT>::max)()) {
        outError = "图片解码尺寸溢出";
        return std::nullopt;
    }

    modules::image::DecodedRgbaImage img;
    img.width = outW;
    img.height = outH;
    img.rgba.resize(static_cast<std::size_t>(total64));

    hr = converter->CopyPixels(
        nullptr,
        static_cast<UINT>(stride64),
        static_cast<UINT>(total64),
        img.rgba.data());
    if (FAILED(hr)) {
        outError = "读取图片像素失败";
        return std::nullopt;
    }

    return img;
}

bool WallpaperManager::BrowseLocalImageFile(HWND owner, std::filesystem::path& outPath) {
    wchar_t fileBuf[MAX_PATH * 4]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(OPENFILENAMEW);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter =
        L"图片文件 (*.png;*.jpg;*.jpeg;*.bmp;*.webp)\0*.png;*.jpg;*.jpeg;*.bmp;*.webp\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(fileBuf));
    ofn.lpstrTitle = L"选择窗口壁纸图片";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (GetOpenFileNameW(&ofn) != FALSE && fileBuf[0] != L'\0') {
        outPath = std::filesystem::path(fileBuf);
        return true;
    }
    return false;
}

modules::image::DecodedRgbaImage WallpaperManager::GenerateFrostedBlurImage(
    const modules::image::DecodedRgbaImage& source,
    std::uint32_t maxBlurEdge,
    int radius) {
    if (source.width == 0U || source.height == 0U || source.rgba.empty()) {
        return {};
    }

    modules::image::DecodedRgbaImage downsampled =
        modules::image::ImageCodec::ResizeThumbnail(source, std::max<std::uint32_t>(16U, maxBlurEdge),
                                                    std::max<std::uint32_t>(16U, maxBlurEdge));
    if (downsampled.width == 0U || downsampled.height == 0U || downsampled.rgba.empty()) {
        return {};
    }

    const int w = static_cast<int>(downsampled.width);
    const int h = static_cast<int>(downsampled.height);
    const int r = std::clamp(radius, 1, std::max(1, std::min(w, h) / 2));
    const int kernelLen = r * 2 + 1;

    std::vector<std::uint8_t> cur = downsampled.rgba;
    std::vector<std::uint8_t> tmp(cur.size(), 255U);

    // 3 次可分离水平 + 垂直盒式模糊，近似高斯磨砂毛玻璃效果
    for (int pass = 0; pass < 3; ++pass) {
        // 水平方向滑动窗口
        for (int y = 0; y < h; ++y) {
            std::uint32_t sumR = 0;
            std::uint32_t sumG = 0;
            std::uint32_t sumB = 0;
            const std::size_t rowOff = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4U;

            for (int k = -r; k <= r; ++k) {
                const int sx = std::clamp(k, 0, w - 1);
                const std::size_t off = rowOff + static_cast<std::size_t>(sx) * 4U;
                sumR += cur[off + 0];
                sumG += cur[off + 1];
                sumB += cur[off + 2];
            }

            for (int x = 0; x < w; ++x) {
                const std::size_t dstOff = rowOff + static_cast<std::size_t>(x) * 4U;
                tmp[dstOff + 0] = static_cast<std::uint8_t>(sumR / static_cast<std::uint32_t>(kernelLen));
                tmp[dstOff + 1] = static_cast<std::uint8_t>(sumG / static_cast<std::uint32_t>(kernelLen));
                tmp[dstOff + 2] = static_cast<std::uint8_t>(sumB / static_cast<std::uint32_t>(kernelLen));
                tmp[dstOff + 3] = 255U;

                const int outX = std::clamp(x - r, 0, w - 1);
                const int inX = std::clamp(x + r + 1, 0, w - 1);
                const std::size_t outOff = rowOff + static_cast<std::size_t>(outX) * 4U;
                const std::size_t inOff = rowOff + static_cast<std::size_t>(inX) * 4U;
                sumR = sumR - cur[outOff + 0] + cur[inOff + 0];
                sumG = sumG - cur[outOff + 1] + cur[inOff + 1];
                sumB = sumB - cur[outOff + 2] + cur[inOff + 2];
            }
        }

        // 垂直方向滑动窗口
        for (int x = 0; x < w; ++x) {
            std::uint32_t sumR = 0;
            std::uint32_t sumG = 0;
            std::uint32_t sumB = 0;

            for (int k = -r; k <= r; ++k) {
                const int sy = std::clamp(k, 0, h - 1);
                const std::size_t off = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(w) +
                                         static_cast<std::size_t>(x)) * 4U;
                sumR += tmp[off + 0];
                sumG += tmp[off + 1];
                sumB += tmp[off + 2];
            }

            for (int y = 0; y < h; ++y) {
                const std::size_t dstOff = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                            static_cast<std::size_t>(x)) * 4U;
                cur[dstOff + 0] = static_cast<std::uint8_t>(sumR / static_cast<std::uint32_t>(kernelLen));
                cur[dstOff + 1] = static_cast<std::uint8_t>(sumG / static_cast<std::uint32_t>(kernelLen));
                cur[dstOff + 2] = static_cast<std::uint8_t>(sumB / static_cast<std::uint32_t>(kernelLen));
                cur[dstOff + 3] = 255U;

                const int outY = std::clamp(y - r, 0, h - 1);
                const int inY = std::clamp(y + r + 1, 0, h - 1);
                const std::size_t outOff = (static_cast<std::size_t>(outY) * static_cast<std::size_t>(w) +
                                            static_cast<std::size_t>(x)) * 4U;
                const std::size_t inOff = (static_cast<std::size_t>(inY) * static_cast<std::size_t>(w) +
                                           static_cast<std::size_t>(x)) * 4U;
                sumR = sumR - tmp[outOff + 0] + tmp[inOff + 0];
                sumG = sumG - tmp[outOff + 1] + tmp[inOff + 1];
                sumB = sumB - tmp[outOff + 2] + tmp[inOff + 2];
            }
        }
    }

    downsampled.rgba = std::move(cur);
    return downsampled;
}

bool WallpaperManager::DrawWallpaperWithScrim(ImDrawList* drawList,
                                              const ImVec2& rectMin,
                                              const ImVec2& rectMax,
                                              const WallpaperTextureView& texView,
                                              const core::WallpaperConfig& config,
                                              const UiThemePalette& palette,
                                              float rounding) noexcept {
    if (drawList == nullptr || !texView.ready || texView.srv == nullptr ||
        texView.width == 0U || texView.height == 0U) {
        return false;
    }

    const float targetW = rectMax.x - rectMin.x;
    const float targetH = rectMax.y - rectMin.y;
    if (targetW <= 1.0f || targetH <= 1.0f) {
        return false;
    }

    // 1. 底层：使用统一的等比覆盖裁剪公式绘制壁纸纹理
    const CoverCropUv uv = ComputeCoverCropUv(
        texView.width,
        texView.height,
        targetW,
        targetH,
        config.centerX,
        config.centerY,
        config.zoom);

    if (rounding > 0.5f) {
        drawList->AddImageRounded(
            reinterpret_cast<ImTextureID>(texView.srv),
            rectMin,
            rectMax,
            ImVec2(uv.u0, uv.v0),
            ImVec2(uv.u1, uv.v1),
            IM_COL32(255, 255, 255, 255),
            rounding);
    } else {
        drawList->AddImage(
            reinterpret_cast<ImTextureID>(texView.srv),
            rectMin,
            rectMax,
            ImVec2(uv.u0, uv.v0),
            ImVec2(uv.u1, uv.v1));
    }

    // 2. 中层：绘制增强对比的半透明底色遮罩（高对比度模式下强制提高下限保证文字清晰）
    float effectiveScrim = std::clamp(config.scrimOpacity, 0.0f, 0.85f);
    if (palette.isHighContrast) {
        effectiveScrim = std::max(effectiveScrim, 0.82f);
    }
    if (effectiveScrim > 0.005f) {
        ImVec4 scrim = palette.wallpaperScrimBase;
        scrim.w = effectiveScrim;
        drawList->AddRectFilled(rectMin, rectMax, ImGui::ColorConvertFloat4ToU32(scrim), rounding);
    }
    return true;
}

void WallpaperManager::DrawGlassPanel(ImDrawList* drawList,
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
                                      float borderThickness) noexcept {
    if (drawList == nullptr || panelMax.x <= panelMin.x + 1.0f || panelMax.y <= panelMin.y + 1.0f) {
        return;
    }

    // 1. 轻微玻璃投影层次（高对比度模式不加模糊投影）
    if (!palette.isHighContrast) {
        drawList->AddRectFilled(
            ImVec2(panelMin.x, panelMin.y + 1.5f),
            ImVec2(panelMax.x, panelMax.y + 2.5f),
            ImGui::ColorConvertFloat4ToU32(palette.glassShadowColor),
            rounding);
    }

    // 2. 若当前窗口启用壁纸且模糊纹理已就绪，将面板覆盖的局部壁纸模糊区域透射到玻璃内部
    const float winW = windowMax.x - windowMin.x;
    const float winH = windowMax.y - windowMin.y;
    if (!palette.isHighContrast && texView.ready && texView.blurredSrv != nullptr &&
        texView.width > 0U && texView.height > 0U && winW > 1.0f && winH > 1.0f) {
        const CoverCropUv fullUv = ComputeCoverCropUv(
            texView.width, texView.height, winW, winH, config.centerX, config.centerY, config.zoom);

        const float rx0 = std::clamp((panelMin.x - windowMin.x) / winW, 0.0f, 1.0f);
        const float ry0 = std::clamp((panelMin.y - windowMin.y) / winH, 0.0f, 1.0f);
        const float rx1 = std::clamp((panelMax.x - windowMin.x) / winW, 0.0f, 1.0f);
        const float ry1 = std::clamp((panelMax.y - windowMin.y) / winH, 0.0f, 1.0f);

        const ImVec2 uv0(fullUv.u0 + (fullUv.u1 - fullUv.u0) * rx0, fullUv.v0 + (fullUv.v1 - fullUv.v0) * ry0);
        const ImVec2 uv1(fullUv.u0 + (fullUv.u1 - fullUv.u0) * rx1, fullUv.v0 + (fullUv.v1 - fullUv.v0) * ry1);

        drawList->AddImageRounded(
            reinterpret_cast<ImTextureID>(texView.blurredSrv),
            panelMin,
            panelMax,
            uv0,
            uv1,
            IM_COL32(255, 255, 255, 255),
            rounding);
    }

    // 3. 叠加 M3 磨砂玻璃着色层
    drawList->AddRectFilled(panelMin, panelMax, ImGui::ColorConvertFloat4ToU32(surfaceTint), rounding);

    // 4. 顶部玻璃折射高光微线 + 外边框
    if (!palette.isHighContrast && (panelMax.x - panelMin.x) > rounding * 2.0f + 4.0f) {
        drawList->AddLine(
            ImVec2(panelMin.x + rounding, panelMin.y + 1.0f),
            ImVec2(panelMax.x - rounding, panelMin.y + 1.0f),
            ImGui::ColorConvertFloat4ToU32(palette.glassRimHighlight),
            1.0f);
    }
    drawList->AddRect(panelMin, panelMax, ImGui::ColorConvertFloat4ToU32(borderColor), rounding, 0, borderThickness);
}

void WallpaperManager::WorkerLoop() {
    while (true) {
        DecodeJob job;
        {
            std::unique_lock<std::mutex> lock(jobMutex_);
            jobCv_.wait(lock, [this]() { return stopping_ || !jobQueue_.empty(); });
            if (stopping_) {
                break;
            }
            job = std::move(jobQueue_.front());
            jobQueue_.pop_front();
        }

        DecodedUpload upload;
        upload.slot = job.slot;
        upload.generation = job.generation;

        std::string err;
        auto decodedOpt =
            DecodeLocalImageFile(job.filePath, maxImageBytes_, maxImagePixels_, kMaxTextureEdge, err);
        if (decodedOpt.has_value()) {
            upload.success = true;
            upload.blurredImage = GenerateFrostedBlurImage(*decodedOpt);
            upload.image = std::move(*decodedOpt);
        } else {
            upload.success = false;
            upload.statusText = std::move(err);
            core::Logger::Instance().Log(core::LogLevel::Warn, {"ui", "WALLPAPER_LOAD_FALLBACK", -1, 1});
        }

        {
            std::lock_guard<std::mutex> lock(uploadMutex_);
            uploadQueue_.push_back(std::move(upload));
        }

        if (onReady_) {
            onReady_();
        }
    }
}

}  // namespace quickclip::ui
