# ============================================================================
# lpui —— 双侧镜像侧边栏 UI 静态库（Task6）
# 依赖 lpink 的 PenSettingsImpl（参数单例），PUBLIC 传递 include 路径。
# ============================================================================

set(LPUI_SOURCES
    Icons.h             Icons.cpp
    ArrowBubble.h       ArrowBubble.cpp
    PenPanel.h          PenPanel.cpp
    EraserPanel.h       EraserPanel.cpp
    SidebarState.h      SidebarState.cpp
    SidebarWidget.h     SidebarWidget.cpp
    TrayIndicator.h     TrayIndicator.cpp
    Theme.h             Theme.cpp
    SettingsStatus.h    SettingsStatus.cpp
    SettingsDialog.h    SettingsDialog.cpp
    DefaultPresetPage.h DefaultPresetPage.cpp
    TutorialPage.h      TutorialPage.cpp
    AboutPage.h         AboutPage.cpp
)

add_library(lpui STATIC ${LPUI_SOURCES})

# 对外暴露 src/ 根目录：#include "ui/SidebarWidget.h" 等
target_include_directories(lpui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_link_libraries(lpui PUBLIC Qt6::Widgets lpink)
