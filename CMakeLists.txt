# ==============================================================================
# @file        CMakeLists.txt
# @brief       QuickClip 根构建脚本（C++20 / Win32 / DirectX 11 / Dear ImGui / SQLite3）
# @details     将核心业务、Win32 适配、UI 渲染与单元测试拆分为独立 target，
#              确保文本解码与存储逻辑可脱离窗口运行 CTest。
# @author      MumeTrace
# @date        2026-12-08
# ==============================================================================

cmake_minimum_required(VERSION 3.24)

# 启用 CMP0091 以支持通过 CMAKE_MSVC_RUNTIME_LIBRARY 静态链接 C/C++ 运行库（免额外安装 VC++ Redistributable）
if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()

project(QuickClip
    VERSION 1.6.0
    DESCRIPTION "Lightweight Windows Clipboard History Manager"
    LANGUAGES C CXX
)

# 静态链接 MSVC 运行库（Release=/MT, Debug=/MTd），确保洁净 Windows 账户零运行库依赖直接运行
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# 强制启用 C++20 标准并关闭编译器非标准扩展
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 将自定义 CMake 模块加入搜索路径
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# 加载第三方依赖（Dear ImGui + SQLite3）
include(Dependencies)

# ------------------------------------------------------------------------------
# 公共编译选项接口目标（统一字符集、告警等级与 Windows 宏）
# ------------------------------------------------------------------------------
add_library(quickclip_build_options INTERFACE)

target_compile_definitions(quickclip_build_options INTERFACE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    QUICKCLIP_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    QUICKCLIP_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    QUICKCLIP_VERSION_PATCH=${PROJECT_VERSION_PATCH}
    QUICKCLIP_VERSION_STRING="${PROJECT_VERSION}"
)

if(MSVC)
    target_compile_options(quickclip_build_options INTERFACE
        /utf-8
        /W4
        /EHsc
        /permissive-
    )
else()
    target_compile_options(quickclip_build_options INTERFACE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

# ------------------------------------------------------------------------------
# 1. 核心业务静态库（quickclip_core）
#    不依赖窗口句柄与 ImGui，供主程序与 CTest 单元测试共同链接
# ------------------------------------------------------------------------------
add_library(quickclip_core STATIC
    src/core/exceptions.cpp
    src/core/sha256.cpp
    src/core/logger.cpp
    src/core/config.cpp
    src/modules/text/text_codec.cpp
    src/modules/image/image_codec.cpp
    src/modules/file/file_snapshot.cpp
    src/clipboard/privacy_policy.cpp
    src/clipboard/clipboard_pipeline.cpp
    src/storage/sqlite_storage.cpp
)

target_include_directories(quickclip_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(quickclip_core PUBLIC
    quickclip_build_options
    quickclip_sqlite3
    windowscodecs
    ole32
)

# ------------------------------------------------------------------------------
# 2. Win32 平台适配静态库（quickclip_platform）
#    封装剪贴板监听窗口、热键管理、单实例互斥与系统托盘
# ------------------------------------------------------------------------------
add_library(quickclip_platform STATIC
    src/clipboard/win32_clipboard_monitor.cpp
    src/hotkey/hotkey_manager.cpp
    src/app/single_instance.cpp
    src/app/startup_manager.cpp
    src/app/tray_icon.cpp
)

target_include_directories(quickclip_platform PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources"
)

target_link_libraries(quickclip_platform PUBLIC
    quickclip_core
    user32
    shell32
    ole32
    advapi32
    imm32
)

# ------------------------------------------------------------------------------
# 3. 界面渲染静态库（quickclip_ui）
#    基于 Win32 + DirectX 11 + Dear ImGui 实现基础历史列表与交互
# ------------------------------------------------------------------------------
add_library(quickclip_ui STATIC
    src/ui/theme.cpp
    src/ui/wallpaper_manager.cpp
    src/ui/dx11_window.cpp
    src/ui/image_thumbnail_cache.cpp
    src/ui/main_window.cpp
    src/ui/settings_window.cpp
)

target_include_directories(quickclip_ui PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(quickclip_ui PUBLIC
    quickclip_platform
    quickclip_imgui
    d3d11
    dxgi
    dcomp
    dwmapi
    comdlg32
    imm32
)

# ------------------------------------------------------------------------------
# 4. 主应用程序目标（QuickClip）
# ------------------------------------------------------------------------------
add_executable(QuickClip WIN32
    src/app/application.cpp
    src/app/main.cpp
    resources/quickclip.rc
)

target_link_libraries(QuickClip PRIVATE
    quickclip_ui
)

# Release 分离生成独立 PDB 调试符号（不打入用户安装包）并启用链接期无用节裁剪
if(MSVC)
    target_compile_options(QuickClip PRIVATE $<$<CONFIG:Release>:/Zi>)
    target_link_options(QuickClip PRIVATE $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF>)
endif()

# ------------------------------------------------------------------------------
# 5. 单元测试与 CTest 集成
# ------------------------------------------------------------------------------
option(QUICKCLIP_BUILD_TESTS "构建 QuickClip 单元测试" ON)

if(QUICKCLIP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
