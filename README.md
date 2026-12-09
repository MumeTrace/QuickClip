# QuickClip

轻量级 Windows 剪贴板历史管理器（C++20 / Win32 / DirectX 11 / Dear ImGui / SQLite3）。

> 当前软件版本：v1.5.4（第六阶段：Material Design 3 + 毛玻璃拟态、低延迟 Flip VSync 动效管线与双窗口独立壁纸已完成）

## 构建与测试

```powershell
# 1. 配置工程（自动优先使用 third_party/，否则通过 FetchContent 拉取 Dear ImGui 与 SQLite3）
cmake --preset vs2022-x64

# 2. 编译主程序与单元测试（Debug / Release）
cmake --build --preset vs2022-debug
cmake --build --preset vs2022-release

# 3. 运行 CTest 单元测试
ctest --preset vs2022-debug --output-on-failure
```

## 文档

- [开发需求与设计文档](docs/requirements-and-design.md)
- [第二阶段设计文档](docs/第二阶段设计文档.md)
- [数据库设计文档](docs/数据库设计文档.md)
