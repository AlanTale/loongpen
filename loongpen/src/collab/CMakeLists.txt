# ============================================================================
# lpcollab —— ClassIsland 课程批注协作模块（协议解析 + 本机 Unix 域套接字接收器）
# 只负责接收与缓存待用预设；应用时机由 AppController 在进入放映时决定。
# 由上层构建脚本 add_subdirectory(collab) 后 target_link_libraries(loongpen lpcollab)。
# ============================================================================

add_library(lpcollab STATIC
    CollabProtocol.h CollabProtocol.cpp
    CollabReceiver.h CollabReceiver.cpp
    ClassIslandPluginInstaller.h ClassIslandPluginInstaller.cpp
)

# 对外暴露 src/ 根目录：#include "collab/CollabProtocol.h"、"common/DebugLog.h" 等
target_include_directories(lpcollab PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_link_libraries(lpcollab PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Network
)
