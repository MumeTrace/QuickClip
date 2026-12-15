# QuickClip

轻量级 Windows 剪贴板历史管理器（C++20 / Win32 / DirectX 11 / Dear ImGui / SQLite3）。

> 当前软件版本：v1.6.1（已完成全七阶段交付，并修复带图片缩略图粘贴及帧内纹理释放引发的 D3D11 驱动崩溃）

## 核心特性

- **多类型无损收录**：纯文本（UTF-16 / ANSI 严格码元保留）、图片与截图（无损原图保存、兼容 Windows 合成 `CF_DIBV5` 额外 12 字节掩码与 `PNG + CF_DIB` 回写）、本地文件与压缩包快照（顺序敏感 SHA-256 去重与延后回收）。
- **隐私与边界保护**：遵守系统禁止历史标记、支持暂停记录/严格模式/排除应用进程名列表、单实例互斥、脱敏日志、UIPI 权限降级气泡提示。
- **Material Design 3 + 毛玻璃界面**：浅色 / 深色 / 跟随系统 / 高对比度主题，双窗口独立壁纸裁剪与实时预览（独立存放于 `%AppData%\QuickClip\appearance\`，清空历史不删壁纸），后台 3-pass 模糊纹理透射毛玻璃卡片与圆角毛玻璃 Tooltip。
- **低延迟 VSync 动效与零空闲功耗**：微秒级时钟 + `DXGI_SWAP_EFFECT_FLIP_DISCARD` 交换链，动效期间满帧贴合显示器刷新率，静止或隐藏时零连续 `Present`。

## 构建与测试

```powershell
# 1. 配置工程（自动优先使用 third_party/，否则通过 FetchContent 拉取 Dear ImGui 与 SQLite3）
cmake --preset vs2022-x64

# 2. 编译主程序与单元测试（Debug / Release）
cmake --build --preset vs2022-debug
cmake --build --preset vs2022-release

# 3. 运行 CTest 单元测试（共 9 套测试、48 项用例）
ctest --preset vs2022-debug --output-on-failure
ctest --test-dir build/vs2022-x64 -C Release --output-on-failure

# 4. 一键 Release 构建、静态运行库审计、符号分离与打包（若安装 Inno Setup 6 自动产出 Setup 安装包）
pwsh -ExecutionPolicy Bypass -File installer/scripts/build_release.ps1
```

## 文档

- [开发需求与设计文档](docs/requirements-and-design.md)
- [数据库设计文档](docs/数据库设计文档.md)
- [第一阶段设计文档（原型与存储架构）](docs/第一阶段设计文档.md)
- [第二阶段设计文档（基础文本复制粘贴）](docs/第二阶段设计文档.md)
- [第三阶段设计文档（图片与截图无损收录）](docs/第三阶段设计文档.md)
- [第四阶段设计文档（文件与压缩包快照）](docs/第四阶段设计文档.md)
- [第五阶段设计文档（全功能测试与质量保障）](docs/第五阶段设计文档.md)
- [第六阶段设计文档（界面美观与交互体验优化）](docs/第六阶段设计文档.md)
- [第七阶段设计文档（打包安装与卸载）](docs/第七阶段设计文档.md)

## 开源协议

本项目基于 [MIT License](LICENSE) 开源。
