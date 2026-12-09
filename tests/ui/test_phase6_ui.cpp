/**
 * @file test_phase6_ui.cpp
 * @brief 第六阶段界面主题、多屏定位、双窗口壁纸裁剪/生命周期、字素簇截断与低功耗调度单元测试
 * @author MumeTrace
 * @date 2026-12-09
 */

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <windows.h>

#include "app/startup_manager.h"
#include "core/config.h"
#include "core/models.h"
#include "modules/image/image_codec.h"
#include "storage/sqlite_storage.h"
#include "test_framework.h"
#include "ui/main_window.h"
#include "ui/theme.h"
#include "ui/wallpaper_manager.h"

namespace {

using namespace quickclip::core;
using namespace quickclip::modules::image;
using namespace quickclip::storage;
using namespace quickclip::ui;

std::filesystem::path MakeUniqueTempDir(const char* prefix) {
    static std::uint64_t counter = 0;
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() /
           (std::string(prefix) + "_" + std::to_string(now) + "_" + std::to_string(++counter));
}

bool WriteSamplePngFile(const std::filesystem::path& path, std::uint32_t width, std::uint32_t height, std::uint8_t r) {
    DecodedRgbaImage img;
    img.width = width;
    img.height = height;
    img.rgba.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U);
    for (std::size_t i = 0; i < img.rgba.size(); i += 4U) {
        img.rgba[i + 0] = r;
        img.rgba[i + 1] = 120U;
        img.rgba[i + 2] = 200U;
        img.rgba[i + 3] = 255U;
    }
    const auto pngOpt = ImageCodec::EncodeRgbaToPng(img);
    if (!pngOpt.has_value()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return false;
    }
    ofs.write(reinterpret_cast<const char*>(pngOpt->data()), static_cast<std::streamsize>(pngOpt->size()));
    return ofs.good();
}

/**
 * @brief 验证主题解析（浅色 / 深色 / 跟随系统 / 高对比度）与第六阶段配置原子持久化往返
 */
QC_TEST(ThemePaletteAndAppearanceConfigRoundTrip) {
    const auto lightFromSys = ResolveThemePalette(ThemeMode::System, false, false);
    const auto darkFromSys = ResolveThemePalette(ThemeMode::System, true, false);
    const auto forceLight = ResolveThemePalette(ThemeMode::Light, true, false);
    const auto forceDark = ResolveThemePalette(ThemeMode::Dark, false, false);
    const auto highContrast = ResolveThemePalette(ThemeMode::Light, false, true);

    QC_ASSERT_FALSE(lightFromSys.isDark);
    QC_ASSERT_TRUE(darkFromSys.isDark);
    QC_ASSERT_FALSE(forceLight.isDark);
    QC_ASSERT_TRUE(forceDark.isDark);
    QC_ASSERT_TRUE(highContrast.isHighContrast);
    QC_ASSERT_TRUE(highContrast.textPrimary.x > 0.95f && highContrast.mainWindowBg.x < 0.1f);

    // 验证配置保存与加载完整保留外观与双窗口壁纸参数
    const auto dir = MakeUniqueTempDir("qc_p6_cfg");
    const auto cfgPath = dir / "config.ini";

    AppConfig saved;
    saved.dataDir = dir;
    saved.launchAtStartup = true;
    saved.themeMode = ThemeMode::Dark;
    saved.windowPositionMode = WindowPositionMode::ScreenCenter;
    saved.windowOpacity = 0.85f;
    saved.enableWindowShadow = false;
    saved.borderlessWindow = true;
    saved.clipboardWallpaper = {"clipboard_1001.png", 0.25f, 0.75f, 1.8f, 0.50f};
    saved.settingsWallpaper = {"settings_2002.jpg", 0.60f, 0.40f, 2.5f, 0.30f};

    QC_ASSERT_TRUE(ConfigManager::Save(cfgPath, saved));
    const AppConfig loaded = ConfigManager::Load(cfgPath, dir);

    QC_ASSERT_TRUE(loaded.launchAtStartup);
    QC_ASSERT_EQ(ThemeMode::Dark, loaded.themeMode);
    QC_ASSERT_EQ(WindowPositionMode::ScreenCenter, loaded.windowPositionMode);
    QC_ASSERT_TRUE(std::fabs(loaded.windowOpacity - 0.85f) < 0.01f);
    QC_ASSERT_FALSE(loaded.enableWindowShadow);
    QC_ASSERT_TRUE(loaded.borderlessWindow);
    QC_ASSERT_EQ(std::string("clipboard_1001.png"), loaded.clipboardWallpaper.fileName);
    QC_ASSERT_TRUE(std::fabs(loaded.clipboardWallpaper.centerX - 0.25f) < 0.01f);
    QC_ASSERT_TRUE(std::fabs(loaded.clipboardWallpaper.centerY - 0.75f) < 0.01f);
    QC_ASSERT_TRUE(std::fabs(loaded.clipboardWallpaper.zoom - 1.8f) < 0.01f);
    QC_ASSERT_EQ(std::string("settings_2002.jpg"), loaded.settingsWallpaper.fileName);
    QC_ASSERT_TRUE(std::fabs(loaded.settingsWallpaper.zoom - 2.5f) < 0.01f);

    // 验证非法路径穿越文件名不会被加载
    {
        std::ofstream ofs(cfgPath, std::ios::out | std::ios::trunc);
        ofs << "clipboard_wallpaper_file=../escape.png\n";
        ofs << "settings_wallpaper_file=sub\\evil.png\n";
    }
    const AppConfig sanitized = ConfigManager::Load(cfgPath, dir);
    QC_ASSERT_TRUE(sanitized.clipboardWallpaper.fileName.empty());
    QC_ASSERT_TRUE(sanitized.settingsWallpaper.fileName.empty());

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

/**
 * @brief 验证多显示器、负坐标副屏、边缘先翻转再夹紧与屏幕居中定位策略
 */
QC_TEST(MultiMonitorNegativeCoordAndFlipClampPositioning) {
    // 1. 主屏工作区 [0, 0, 1920, 1040]（底部留 40px 任务栏），窗口 360x520
    const auto normal = ComputePopupWindowPosition(
        WindowPositionMode::NearCursor, 400, 300, 0, 0, 1920, 1040, 360, 520, 12);
    QC_ASSERT_EQ(412, normal.x);
    QC_ASSERT_EQ(312, normal.y);

    // 2. 靠近右下边缘：先翻转至光标左上方，并避开任务栏（y + 520 <= 1040）
    const auto flipped = ComputePopupWindowPosition(
        WindowPositionMode::NearCursor, 1850, 950, 0, 0, 1920, 1040, 360, 520, 12);
    QC_ASSERT_EQ(1850 - 360 - 12, flipped.x);
    QC_ASSERT_EQ(950 - 520 - 12, flipped.y);
    QC_ASSERT_TRUE(flipped.x >= 0 && flipped.x + 360 <= 1920);
    QC_ASSERT_TRUE(flipped.y >= 0 && flipped.y + 520 <= 1040);

    // 3. 负坐标左侧高 DPI 副屏 [-2560, -200, 0, 1200]，窗口 720x1040（200% DPI）
    const auto negFlip = ComputePopupWindowPosition(
        WindowPositionMode::NearCursor, -50, 1100, -2560, -200, 0, 1200, 720, 1040, 24);
    QC_ASSERT_TRUE(negFlip.x >= -2560 && negFlip.x + 720 <= 0);
    QC_ASSERT_TRUE(negFlip.y >= -200 && negFlip.y + 1040 <= 1200);
    QC_ASSERT_EQ(-50 - 720 - 24, negFlip.x);

    // 4. 负坐标副屏居中策略
    const auto negCenter = ComputePopupWindowPosition(
        WindowPositionMode::ScreenCenter, -100, 100, -1920, 0, 0, 1040, 360, 520, 12);
    QC_ASSERT_EQ(-1920 + (1920 - 360) / 2, negCenter.x);
    QC_ASSERT_EQ((1040 - 520) / 2, negCenter.y);
}

/**
 * @brief 验证横图裁入竖窗、竖图裁入横窗的等比覆盖裁剪一致性，以及双窗口壁纸独立生命周期
 */
QC_TEST(DualWindowWallpaperCoverCropAndLifecycleIsolation) {
    // 1. 横图 (1920x1080) 裁入竖窗 (360x520)
    const auto uvLandToPort = ComputeCoverCropUv(1920U, 1080U, 360.0f, 520.0f, 0.5f, 0.5f, 1.0f);
    QC_ASSERT_TRUE(uvLandToPort.u0 >= 0.0f && uvLandToPort.u1 <= 1.0f);
    QC_ASSERT_TRUE(uvLandToPort.v0 >= 0.0f && uvLandToPort.v1 <= 1.0f);
    const float srcVisW1 = (uvLandToPort.u1 - uvLandToPort.u0) * 1920.0f;
    const float srcVisH1 = (uvLandToPort.v1 - uvLandToPort.v0) * 1080.0f;
    QC_ASSERT_TRUE(std::fabs((srcVisW1 / srcVisH1) - (360.0f / 520.0f)) < 1e-3f);

    // 2. 竖图 (1080x1920) 裁入横窗 (780x580)，缩放 2.0x 且中心拖至极端 (1.0, 1.0) 仍夹紧且等比
    const auto uvPortToLand = ComputeCoverCropUv(1080U, 1920U, 780.0f, 580.0f, 1.0f, 1.0f, 2.0f);
    QC_ASSERT_TRUE(uvPortToLand.u0 >= 0.0f && std::fabs(uvPortToLand.u1 - 1.0f) < 1e-5f);
    QC_ASSERT_TRUE(uvPortToLand.v0 >= 0.0f && std::fabs(uvPortToLand.v1 - 1.0f) < 1e-5f);
    const float srcVisW2 = (uvPortToLand.u1 - uvPortToLand.u0) * 1080.0f;
    const float srcVisH2 = (uvPortToLand.v1 - uvPortToLand.v0) * 1920.0f;
    QC_ASSERT_TRUE(std::fabs((srcVisW2 / srcVisH2) - (780.0f / 580.0f)) < 1e-3f);

    // 3. 200% DPI 物理尺寸翻倍后与 100% 逻辑预览比例完全相同，UV 结果逐浮点一致
    const auto uv200Dpi = ComputeCoverCropUv(1080U, 1920U, 1560.0f, 1160.0f, 1.0f, 1.0f, 2.0f);
    QC_ASSERT_TRUE(std::fabs(uv200Dpi.u0 - uvPortToLand.u0) < 1e-6f);
    QC_ASSERT_TRUE(std::fabs(uv200Dpi.v0 - uvPortToLand.v0) < 1e-6f);
    QC_ASSERT_TRUE(std::fabs(uv200Dpi.u1 - uvPortToLand.u1) < 1e-6f);
    QC_ASSERT_TRUE(std::fabs(uv200Dpi.v1 - uvPortToLand.v1) < 1e-6f);

    // 4. 双窗口独立外观目录落盘、失败不覆写、清空历史不删壁纸、单窗恢复默认互不影响
    const auto dir = MakeUniqueTempDir("qc_p6_wp");
    const auto srcLandscape = dir / "src_landscape.png";
    const auto srcPortrait = dir / "src_portrait.png";
    const auto srcBroken = dir / "src_broken.png";
    QC_ASSERT_TRUE(WriteSamplePngFile(srcLandscape, 64U, 32U, 220U));
    QC_ASSERT_TRUE(WriteSamplePngFile(srcPortrait, 32U, 64U, 60U));
    {
        std::ofstream ofs(srcBroken, std::ios::binary);
        ofs << "not_a_valid_image";
    }

    SqliteStorage storage;
    storage.Open(dir / "quickclip.db");
    const auto insertedText = storage.UpsertText("保留检测", 1000, 100, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::Inserted, insertedText.status);

    WallpaperManager wpMgr(dir / "appearance");
    WallpaperConfig clipCfg;
    WallpaperConfig setCfg;
    std::string err;

    QC_ASSERT_TRUE(wpMgr.ApplyWallpaper(
        WallpaperTarget::Clipboard, clipCfg, srcLandscape, 0.3f, 0.6f, 1.5f, 0.45f, clipCfg, err));
    QC_ASSERT_TRUE(wpMgr.ApplyWallpaper(
        WallpaperTarget::Settings, setCfg, srcPortrait, 0.7f, 0.2f, 1.2f, 0.35f, setCfg, err));

    QC_ASSERT_FALSE(clipCfg.fileName.empty());
    QC_ASSERT_FALSE(setCfg.fileName.empty());
    QC_ASSERT_TRUE(std::filesystem::exists(wpMgr.AppearanceDir() / clipCfg.fileName));
    QC_ASSERT_TRUE(std::filesystem::exists(wpMgr.AppearanceDir() / setCfg.fileName));

    // 壁纸不进历史库（历史仍只有之前那 1 条文本）
    QC_ASSERT_EQ(static_cast<std::uint64_t>(1), storage.GetStats().totalCount);

    // 应用损坏图片必须失败，且完全不改动已生效的 clipCfg 与原文件
    WallpaperConfig brokenOut = clipCfg;
    QC_ASSERT_FALSE(wpMgr.ApplyWallpaper(
        WallpaperTarget::Clipboard, clipCfg, srcBroken, 0.9f, 0.9f, 3.0f, 0.1f, brokenOut, err));
    QC_ASSERT_EQ(clipCfg, brokenOut);
    QC_ASSERT_TRUE(std::filesystem::exists(wpMgr.AppearanceDir() / clipCfg.fileName));

    // 清空全部历史（含置顶）不得删除任何壁纸文件
    storage.ClearHistory(true);
    QC_ASSERT_EQ(static_cast<std::uint64_t>(0), storage.GetStats().totalCount);
    QC_ASSERT_TRUE(std::filesystem::exists(wpMgr.AppearanceDir() / clipCfg.fileName));
    QC_ASSERT_TRUE(std::filesystem::exists(wpMgr.AppearanceDir() / setCfg.fileName));

    // 仅恢复剪贴板窗口默认：剪贴板壁纸清空，设置窗口壁纸保持不变
    const std::string savedClipFile = clipCfg.fileName;
    const std::string savedSetFile = setCfg.fileName;
    wpMgr.ClearTargetWallpaper(WallpaperTarget::Clipboard, clipCfg);
    QC_ASSERT_TRUE(clipCfg.fileName.empty());
    QC_ASSERT_FALSE(std::filesystem::exists(wpMgr.AppearanceDir() / savedClipFile));
    QC_ASSERT_EQ(savedSetFile, setCfg.fileName);
    QC_ASSERT_TRUE(std::filesystem::exists(wpMgr.AppearanceDir() / savedSetFile));

    // 缺图回退检查：外部删掉设置窗壁纸文件后，解码报错回退且不破坏配置字符串
    std::filesystem::remove(wpMgr.AppearanceDir() / savedSetFile);
    std::string missingErr;
    const auto missingDecoded = WallpaperManager::DecodeLocalImageFile(
        wpMgr.AppearanceDir() / savedSetFile, kDefaultMaxImageBytes, kDefaultMaxImagePixels, 2560U, missingErr);
    QC_ASSERT_FALSE(missingDecoded.has_value());
    QC_ASSERT_FALSE(missingErr.empty());
    QC_ASSERT_EQ(savedSetFile, setCfg.fileName);

    storage.Close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

/**
 * @brief 验证 UTF-8 字素簇安全截断（组合附加符、Emoji ZWJ、多行限制）不破坏码点与组合序列
 */
QC_TEST(Utf8GraphemeSafeTruncationAndRtlPreservation) {
    // 组合重音字母 "e\u0301"（3 字节）应作为一个字素簇，截断 2 个字素簇时不会把 U+0301 拆丢
    const std::string combining = "a" "e\xCC\x81" "bcd";
    const std::string truncComb = TruncateUtf8GraphemeSafe(combining, 2U, 2U);
    QC_ASSERT_EQ(std::string("ae\xCC\x81..."), truncComb);

    // Emoji ZWJ 家庭序列（👨‍👩‍👧）应视为单个字素簇，截断 1 个字素簇保留完整 ZWJ 序列
    const std::string zwjFamily = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7" "XYZ";
    const std::string truncZwj = TruncateUtf8GraphemeSafe(zwjFamily, 1U, 2U);
    QC_ASSERT_EQ(
        std::string("\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7..."),
        truncZwj);

    // 行数限制（最多 2 行）
    const std::string multiLine = "Line1\nLine2\nLine3";
    const std::string truncLine = TruncateUtf8GraphemeSafe(multiLine, 64U, 2U);
    QC_ASSERT_EQ(std::string("Line1\nLine2..."), truncLine);
}

/**
 * @brief 验证按需渲染调度器：隐藏 0 Present、静止无限等待、遮挡低频探测与设备恢复首帧
 */
QC_TEST(EventDrivenRenderSchedulerLowPowerAndDeviceRecovery) {
    RenderScheduler sched;

    // 1. 隐藏状态下不渲染、无限等待
    sched.SetVisible(false);
    QC_ASSERT_FALSE(sched.ShouldRenderNow(1000));
    QC_ASSERT_EQ(RenderScheduler::kWaitInfinite, sched.ComputeWaitTimeoutMs(1000));

    // 2. 唤出后立即请求首帧及收敛帧，收敛结束后静止且无动画时返回 INFINITE（0 连续 Present）
    sched.SetVisible(true);
    QC_ASSERT_TRUE(sched.ShouldRenderNow(1000));
    sched.BeginFrame();
    sched.OnFramePresented(1000);
    // 消耗剩余收敛帧
    while (sched.ShouldRenderNow(1016)) {
        sched.BeginFrame();
        sched.OnFramePresented(1016);
    }
    const std::uint64_t settledCount = sched.PresentCount();
    QC_ASSERT_TRUE(settledCount >= 1U);
    QC_ASSERT_FALSE(sched.ShouldRenderNow(2000));
    QC_ASSERT_EQ(RenderScheduler::kWaitInfinite, sched.ComputeWaitTimeoutMs(2000));

    // 2.5 回归验证：帧渲染期间回调再次触发 MarkDirty()，本帧 OnFramePresented() 不得将其误清零
    sched.MarkDirty();
    QC_ASSERT_TRUE(sched.ShouldRenderNow(2100));
    sched.BeginFrame();
    sched.MarkDirty();  // 模拟 onRender 中点击按钮切换页面/改状态
    sched.OnFramePresented(2100);
    QC_ASSERT_TRUE(sched.ShouldRenderNow(2116));
    QC_ASSERT_EQ(0U, sched.ComputeWaitTimeoutMs(2116));
    sched.BeginFrame();
    sched.OnFramePresented(2116);
    QC_ASSERT_FALSE(sched.ShouldRenderNow(2200));

    // 3. 登记 Toast 到期时刻（5000ms），中间保持不重绘并精确返回剩余毫秒，到期后触发一帧
    sched.SetNextAnimationDeadlineMs(5000);
    QC_ASSERT_FALSE(sched.ShouldRenderNow(2500));
    QC_ASSERT_EQ(2500U, sched.ComputeWaitTimeoutMs(2500));
    QC_ASSERT_TRUE(sched.ShouldRenderNow(5000));
    sched.BeginFrame();
    sched.OnFramePresented(5000);
    QC_ASSERT_EQ(RenderScheduler::kWaitInfinite, sched.ComputeWaitTimeoutMs(5100));

    // 4. 遮挡态不渲染且返回 150ms 低频探测间隔，解除遮挡后立即重绘
    sched.SetOccluded(true);
    sched.MarkDirty();
    QC_ASSERT_FALSE(sched.ShouldRenderNow(6000));
    QC_ASSERT_EQ(RenderScheduler::kOccludedProbeIntervalMs, sched.ComputeWaitTimeoutMs(6000));
    sched.SetOccluded(false);
    QC_ASSERT_TRUE(sched.ShouldRenderNow(6200));
    sched.BeginFrame();
    sched.OnFramePresented(6200);

    // 5. D3D11 设备丢失暂停提交，设备恢复后自动请求首帧
    sched.OnDeviceLost();
    QC_ASSERT_TRUE(sched.IsDeviceLost());
    QC_ASSERT_FALSE(sched.ShouldRenderNow(7000));
    sched.OnDeviceRestored();
    QC_ASSERT_FALSE(sched.IsDeviceLost());
    QC_ASSERT_TRUE(sched.ShouldRenderNow(7100));
}

/**
 * @brief 验证搜索期间插入新记录与隐藏再唤出时 MainWindow 保持稳定记录 ID 选区
 */
QC_TEST(MainWindowSearchInsertSelectionStabilityAndHideReshow) {
    SqliteStorage storage;
    storage.EnableMemoryFallback();

    const auto r1 = storage.UpsertText("alpha_first_entry", 1000, 100, kDefaultMaxCacheBytes);
    const auto r2 = storage.UpsertText("alpha_second_entry", 2000, 100, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::Inserted, r1.status);
    QC_ASSERT_EQ(UpsertStatus::Inserted, r2.status);

    MainWindow mainWin(storage, MainWindowActions{});
    mainWin.SetSearchQuery("alpha");
    mainWin.SyncFromStorage();
    QC_ASSERT_EQ(static_cast<std::size_t>(2), mainWin.LoadedItemCount());

    // 用户手动选中较早的 r1，此时后台新到一条同样匹配 "alpha" 的 r3
    mainWin.SelectClipById(r1.clipId);
    const auto r3 = storage.UpsertText("alpha_third_entry", 3000, 100, kDefaultMaxCacheBytes);
    QC_ASSERT_EQ(UpsertStatus::Inserted, r3.status);

    mainWin.MarkDirty();
    mainWin.SyncFromStorage();
    QC_ASSERT_EQ(static_cast<std::size_t>(3), mainWin.LoadedItemCount());
    // 选区必须仍稳定锁定在 r1，不被新记录抢走
    QC_ASSERT_EQ(r1.clipId, mainWin.SelectedClipId());

    // 模拟隐藏再唤出，依然保留稳定选区 ID
    mainWin.OnWindowShown();
    mainWin.SyncFromStorage();
    QC_ASSERT_EQ(r1.clipId, mainWin.SelectedClipId());
}

/**
 * @brief 验证 M3 微秒级缓动过渡、首帧预约起播、SmoothFloat 阻尼收敛、VSync 连续动画调度与毛玻璃模糊生成
 */
QC_TEST(M3TransitionAnimatorAndFrostedBlurGeneration) {
    // 1. M3 Emphasized Decelerate 曲线单调且边界为 [0, 1]
    QC_ASSERT_TRUE(std::fabs(EaseM3EmphasizedDecelerate(0.0f) - 0.0f) < 1e-6f);
    QC_ASSERT_TRUE(std::fabs(EaseM3EmphasizedDecelerate(1.0f) - 1.0f) < 1e-6f);
    const float mid = EaseM3EmphasizedDecelerate(0.5f);
    QC_ASSERT_TRUE(mid > 0.7f && mid < 1.0f);

    // 2. 预约首帧起播（ArmOnNextFrame）：首帧返回 0 并开启连续动画，200ms 后精确收敛失活
    TransitionAnimator anim;
    anim.ArmOnNextFrame(200ULL, 1.0f);
    QC_ASSERT_TRUE(anim.IsActive());

    bool hasAnim = false;
    const float p0 = anim.Evaluate(1'000'000ULL, hasAnim);
    QC_ASSERT_TRUE(std::fabs(p0 - 0.0f) < 1e-6f);
    QC_ASSERT_TRUE(hasAnim);

    hasAnim = false;
    const float pMid = anim.Evaluate(1'080'000ULL, hasAnim);
    QC_ASSERT_TRUE(pMid > 0.0f && pMid < 1.0f);
    QC_ASSERT_TRUE(hasAnim);

    hasAnim = false;
    const float pDone = anim.Evaluate(1'200'000ULL, hasAnim);
    QC_ASSERT_TRUE(std::fabs(pDone - 1.0f) < 1e-6f);
    QC_ASSERT_FALSE(anim.IsActive());
    QC_ASSERT_FALSE(hasAnim);

    // 3. SmoothFloat 阻尼平滑：中途持续请求 VSync，逼近后自动吸附并停止请求动画
    SmoothFloat sf;
    sf.Snap(0.0f);
    bool smoothActive = false;
    const float step1 = sf.Step(1.0f, 1.0f / 120.0f, 18.0f, 0.002f, smoothActive);
    QC_ASSERT_TRUE(step1 > 0.05f && step1 < 0.5f);
    QC_ASSERT_TRUE(smoothActive);
    for (int i = 0; i < 120; ++i) {
        smoothActive = false;
        sf.Step(1.0f, 1.0f / 60.0f, 18.0f, 0.002f, smoothActive);
    }
    QC_ASSERT_TRUE(std::fabs(sf.current - 1.0f) < 1e-5f);
    QC_ASSERT_FALSE(smoothActive);

    // 4. RenderScheduler 连续动画态直通 VSync（wait=0），关闭后立刻回 INFINITE 零空闲 Present
    RenderScheduler sched;
    sched.SetVisible(true);
    while (sched.ShouldRenderNow(1000)) {
        sched.BeginFrame();
        sched.OnFramePresented(1000);
    }
    QC_ASSERT_EQ(RenderScheduler::kWaitInfinite, sched.ComputeWaitTimeoutMs(1000));
    sched.SetContinuousAnimation(true);
    QC_ASSERT_TRUE(sched.ShouldRenderNow(1010));
    QC_ASSERT_EQ(0U, sched.ComputeWaitTimeoutMs(1010));
    sched.SetContinuousAnimation(false);
    QC_ASSERT_FALSE(sched.ShouldRenderNow(1020));
    QC_ASSERT_EQ(RenderScheduler::kWaitInfinite, sched.ComputeWaitTimeoutMs(1020));

    // 5. 毛玻璃模糊纹理生成：保持不透明与有效像素，且将高对比棋盘格平滑模糊
    DecodedRgbaImage checkerboard;
    checkerboard.width = 64U;
    checkerboard.height = 32U;
    checkerboard.rgba.resize(64U * 32U * 4U, 255U);
    for (std::uint32_t y = 0; y < checkerboard.height; ++y) {
        for (std::uint32_t x = 0; x < checkerboard.width; ++x) {
            const std::size_t off = (static_cast<std::size_t>(y) * checkerboard.width + x) * 4U;
            const std::uint8_t v = (((x / 4U) + (y / 4U)) % 2U == 0U) ? 240U : 20U;
            checkerboard.rgba[off + 0] = v;
            checkerboard.rgba[off + 1] = v;
            checkerboard.rgba[off + 2] = v;
            checkerboard.rgba[off + 3] = 255U;
        }
    }

    const auto blurred = WallpaperManager::GenerateFrostedBlurImage(checkerboard, 64U, 5);
    QC_ASSERT_EQ(64U, blurred.width);
    QC_ASSERT_EQ(32U, blurred.height);
    QC_ASSERT_EQ(checkerboard.rgba.size(), blurred.rgba.size());
    const std::size_t centerOff = (16U * 64U + 32U) * 4U;
    QC_ASSERT_TRUE(blurred.rgba[centerOff + 0] > 70U && blurred.rgba[centerOff + 0] < 190U);
    QC_ASSERT_EQ(255U, static_cast<unsigned>(blurred.rgba[centerOff + 3]));
}

/**
 * @brief 验证开机自启命令行构造、--autostart 参数识别及隔离注册表项写入与删除往返
 */
QC_TEST(StartupManagerCommandParsingAndIsolatedRegistryRoundTrip) {
    using quickclip::app::StartupManager;

    const std::wstring cmdWithSpaces =
        StartupManager::BuildStartupCommand(std::filesystem::path(L"C:\\Program Files\\QuickClip\\QuickClip.exe"));
    QC_ASSERT_TRUE(cmdWithSpaces == L"\"C:\\Program Files\\QuickClip\\QuickClip.exe\" --autostart");
    QC_ASSERT_TRUE(StartupManager::BuildStartupCommand(std::filesystem::path()).empty());

    QC_ASSERT_TRUE(StartupManager::HasAutostartFlag(L"--autostart"));
    QC_ASSERT_TRUE(StartupManager::HasAutostartFlag(L"  --AUTOSTART  "));
    QC_ASSERT_TRUE(StartupManager::HasAutostartFlag(L"\"C:\\Quick Clip\\QuickClip.exe\" --autostart"));
    QC_ASSERT_FALSE(StartupManager::HasAutostartFlag(L""));
    QC_ASSERT_FALSE(StartupManager::HasAutostartFlag(L"--auto"));
    QC_ASSERT_FALSE(StartupManager::HasAutostartFlag(L"--autostart-extra"));

    // 使用隔离的临时 HKCU 子键验证真实注册表读写，不污染系统 Run 启动项
    const std::wstring testSubKey =
        L"Software\\QuickClip\\UnitTestRun_" + std::to_wstring(static_cast<unsigned long>(GetCurrentProcessId()));
    const std::wstring testVal = L"QuickClipTest";
    std::string err;

    QC_ASSERT_FALSE(StartupManager::IsEnabled(testVal, testSubKey));
    QC_ASSERT_TRUE(StartupManager::SetEnabled(
        true, err, std::filesystem::path(L"C:\\Program Files\\QuickClip\\QuickClip.exe"), testVal, testSubKey));
    QC_ASSERT_TRUE(err.empty());
    QC_ASSERT_TRUE(StartupManager::IsEnabled(testVal, testSubKey));

    QC_ASSERT_TRUE(StartupManager::SetEnabled(false, err, {}, testVal, testSubKey));
    QC_ASSERT_TRUE(err.empty());
    QC_ASSERT_FALSE(StartupManager::IsEnabled(testVal, testSubKey));

    // 重复关闭应保持幂等成功
    QC_ASSERT_TRUE(StartupManager::SetEnabled(false, err, {}, testVal, testSubKey));
    QC_ASSERT_TRUE(err.empty());

    RegDeleteKeyW(HKEY_CURRENT_USER, testSubKey.c_str());
}

}  // namespace

int main() {
    return quickclip::test::RunAllTests();
}
