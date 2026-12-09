# ==============================================================================
# @file        CMakeLists.txt
# @brief       QuickClip 单元测试构建与 CTest 注册配置
# @details     按模块注册独立的无窗口单元测试目标，覆盖核心基础、文本编解码、
#              SQLite 存储层、隐私策略与异步管线。
# @author      MumeTrace
# @date        2026-12-08
# ==============================================================================

# 1. 核心基础模块、热键精准匹配与设置解析单元测试
add_executable(test_core
    core/test_core.cpp
)
target_include_directories(test_core PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(test_core PRIVATE quickclip_ui)
add_test(NAME quickclip.core COMMAND test_core)

# 2. 文本模块编解码、往返一致性与摘要可视化单元测试
add_executable(test_text
    modules/text/test_text.cpp
)
target_include_directories(test_text PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(test_text PRIVATE quickclip_core)
add_test(NAME quickclip.modules.text COMMAND test_text)

# 3. SQLite 存储层、去重、淘汰、置顶保护与损坏容错单元测试
add_executable(test_storage
    storage/test_storage.cpp
)
target_include_directories(test_storage PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(test_storage PRIVATE quickclip_core)
add_test(NAME quickclip.storage COMMAND test_storage)

# 4. 隐私过滤、策略代次、自写抑制与后台管线单元测试
add_executable(test_clipboard_logic
    clipboard/test_clipboard_logic.cpp
)
target_include_directories(test_clipboard_logic PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(test_clipboard_logic PRIVATE quickclip_core)
add_test(NAME quickclip.clipboard COMMAND test_clipboard_logic)

# 5. 图片编解码、无损缓存、去重、孤儿对账与前两阶段回归单元测试
add_executable(test_image
    modules/image/test_image.cpp
)
target_include_directories(test_image PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(test_image PRIVATE quickclip_core)
add_test(NAME quickclip.modules.image COMMAND test_image)

# 6. 文件与压缩包快照、去重、延后回收、DROPFILES 与前三阶段回归单元测试
add_executable(test_file
    modules/file/test_file.cpp
)
target_include_directories(test_file PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(test_file PRIVATE quickclip_core)
add_test(NAME quickclip.modules.file COMMAND test_file)

# 7. 第五阶段全链路集成、异常注入与边界容错测试
add_executable(test_phase5_integration
    integration/test_phase5_integration.cpp
)
target_include_directories(test_phase5_integration PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(test_phase5_integration PRIVATE quickclip_platform)
add_test(NAME quickclip.integration.phase5 COMMAND test_phase5_integration)

# 8. 第五阶段性能压测、内存/句柄稳定性与隐私零残留专项测试
add_executable(test_phase5_perf_privacy
    integration/test_phase5_perf_privacy.cpp
)
target_include_directories(test_phase5_perf_privacy PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(test_phase5_perf_privacy PRIVATE quickclip_core psapi)
add_test(NAME quickclip.integration.perf_privacy COMMAND test_phase5_perf_privacy)

# 9. 第六阶段主题、多屏定位、双窗口壁纸裁剪/生命周期、字素簇截断与低功耗调度单元测试
add_executable(test_phase6_ui
    ui/test_phase6_ui.cpp
)
target_include_directories(test_phase6_ui PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(test_phase6_ui PRIVATE quickclip_ui)
add_test(NAME quickclip.ui.phase6 COMMAND test_phase6_ui)
