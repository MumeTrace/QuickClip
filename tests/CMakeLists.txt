# ==============================================================================
# @file        CMakeLists.txt
# @brief       QuickClip 单元测试构建与 CTest 注册配置
# @details     按模块建立独立无窗口单元测试目标，覆盖第二阶段核心基础、文本编解码、
#              SQLite 存储层、隐私策略与异步管线测试。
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

# 2. 文本模块严格解码、往返编码与摘要可视化单元测试（覆盖第二阶段 6.1 全部固定样本）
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
