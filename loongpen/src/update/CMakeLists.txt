# ============================================================================
# lpupdate —— 自动更新模块（清单/检查/下载/安装/状态机）
# 仅依赖 Qt6 Core + Network；不触碰 WPS/笔迹/渲染链路。
# ============================================================================

set(LPUPDATE_SOURCES
    UpdateManifest.h        UpdateManifest.cpp
    UpdateConfig.h          UpdateConfig.cpp
    UpdateChecker.h         UpdateChecker.cpp
    UpdateDownloader.h      UpdateDownloader.cpp
    UpdateInstaller.h       UpdateInstaller.cpp
    UpdateController.h      UpdateController.cpp
)

add_library(lpupdate STATIC ${LPUPDATE_SOURCES})

target_include_directories(lpupdate PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_link_libraries(lpupdate PUBLIC Qt6::Core Qt6::Network)
