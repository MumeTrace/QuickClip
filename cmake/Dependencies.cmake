# ==============================================================================
# @file        Dependencies.cmake
# @brief       QuickClip 第三方依赖集成配置（Dear ImGui / SQLite3）
# @details     优先复用本地 third_party/ 目录下的源码包以支持离线构建；
#              若本地不存在，则通过 FetchContent 拉取锁定版本的官方发布包。
# @author      MumeTrace
# @date        2026-12-08
# ==============================================================================

include(FetchContent)

# ------------------------------------------------------------------------------
# 1. 集成 Dear ImGui（Win32 + DirectX 11 后端）
# ------------------------------------------------------------------------------
set(QUICKCLIP_LOCAL_IMGUI_DIR "${CMAKE_SOURCE_DIR}/third_party/imgui")

if(EXISTS "${QUICKCLIP_LOCAL_IMGUI_DIR}/imgui.cpp")
    message(STATUS "[QuickClip] 使用本地 Dear ImGui 源码: ${QUICKCLIP_LOCAL_IMGUI_DIR}")
    set(IMGUI_SOURCE_DIR "${QUICKCLIP_LOCAL_IMGUI_DIR}")
else()
    message(STATUS "[QuickClip] 通过 FetchContent 拉取 Dear ImGui v1.91.8")
    FetchContent_Declare(
        imgui_src
        URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.8.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(imgui_src)
    set(IMGUI_SOURCE_DIR "${imgui_src_SOURCE_DIR}")
endif()

# 构建 Dear ImGui 静态库，仅包含核心渲染与 Win32/DX11 后端
add_library(quickclip_imgui STATIC
    "${IMGUI_SOURCE_DIR}/imgui.cpp"
    "${IMGUI_SOURCE_DIR}/imgui_draw.cpp"
    "${IMGUI_SOURCE_DIR}/imgui_tables.cpp"
    "${IMGUI_SOURCE_DIR}/imgui_widgets.cpp"
    "${IMGUI_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
    "${IMGUI_SOURCE_DIR}/backends/imgui_impl_dx11.cpp"
)

target_include_directories(quickclip_imgui PUBLIC
    "${IMGUI_SOURCE_DIR}"
    "${IMGUI_SOURCE_DIR}/backends"
)

# 禁用第三方库内部的编译告警干扰主工程告警级别
if(MSVC)
    target_compile_options(quickclip_imgui PRIVATE /W0 /utf-8)
else()
    target_compile_options(quickclip_imgui PRIVATE -w)
endif()

target_link_libraries(quickclip_imgui PUBLIC d3d11 dxgi dwmapi)

# ------------------------------------------------------------------------------
# 2. 集成 SQLite3（嵌入式单文件 Amalgamation）
# ------------------------------------------------------------------------------
set(QUICKCLIP_LOCAL_SQLITE_DIR "${CMAKE_SOURCE_DIR}/third_party/sqlite3")

if(EXISTS "${QUICKCLIP_LOCAL_SQLITE_DIR}/sqlite3.c")
    message(STATUS "[QuickClip] 使用本地 SQLite3 源码: ${QUICKCLIP_LOCAL_SQLITE_DIR}")
    set(SQLITE3_SOURCE_DIR "${QUICKCLIP_LOCAL_SQLITE_DIR}")
else()
    message(STATUS "[QuickClip] 通过 FetchContent 拉取 SQLite3 3.49.1")
    FetchContent_Declare(
        sqlite3_src
        URL https://www.sqlite.org/2025/sqlite-amalgamation-3490100.zip
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(sqlite3_src)
    set(SQLITE3_SOURCE_DIR "${sqlite3_src_SOURCE_DIR}")
endif()

add_library(quickclip_sqlite3 STATIC
    "${SQLITE3_SOURCE_DIR}/sqlite3.c"
)

target_include_directories(quickclip_sqlite3 PUBLIC
    "${SQLITE3_SOURCE_DIR}"
)

# 开启线程安全与默认外键约束，契合数据库设计文档要求
target_compile_definitions(quickclip_sqlite3 PUBLIC
    SQLITE_THREADSAFE=1
    SQLITE_DEFAULT_FOREIGN_KEYS=1
    SQLITE_OMIT_LOAD_EXTENSION=1
)

if(MSVC)
    target_compile_options(quickclip_sqlite3 PRIVATE /W0)
else()
    target_compile_options(quickclip_sqlite3 PRIVATE -w)
endif()
