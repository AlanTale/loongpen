# ============================================================================
# lpink —— 笔迹引擎静态库（Task4：笔迹存储/渲染线程；Task5：输入处理/参数单例）
#
# 由顶层构建在集成阶段通过 add_subdirectory(ink) 引入：
#   target_link_libraries(loongpen PRIVATE lpink)
# AUTOMOC 由根 CMakeLists 全局开启，本目录含 Q_OBJECT 的头文件自动生成 moc。
# ============================================================================

set(LPINK_SOURCES
    BezierSmoother.h       BezierSmoother.cpp
    DefaultPreset.h        DefaultPreset.cpp
    EraserEngine.h         EraserEngine.cpp
    InkStoreImpl.h         InkStoreImpl.cpp
    PenSettingsImpl.h      PenSettingsImpl.cpp
    RenderWorkerImpl.h     RenderWorkerImpl.cpp
    InkInputHandler.h      InkInputHandler.cpp
)

add_library(lpink STATIC ${LPINK_SOURCES})

# 对外暴露 src/ 根目录：
#   模块内   #include "common/Contracts.h" / "ink/Xxx.h"
#   外部集成 #include "ink/RenderWorkerImpl.h" 等
target_include_directories(lpink PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_link_libraries(lpink PUBLIC Qt6::Widgets)
