# ============================================================================
# loongpen/src/x11 —— X11/XCB 模块（Task3）
#
# 组件（lpx11 静态库）：
#   - XcbTrackerImpl          XCB 窗口跟踪（事件驱动 + 自适应兜底轮询 + 自动重连）
#   - OverlayWindow           透明置顶批注叠加窗口（QWidget）
#   - InputRegionController   XShape 输入穿透控制（Xlib + libXext）
#
# 依赖：Qt6::Widgets；pkg-config x11 / xcb / xext（XShape 位于 libXext）。
#
# 集成方式：由 src/CMakeLists.txt 通过 add_subdirectory(x11) 纳入构建
# （Task7 装配时追加，建议包裹于 if(X11_FOUND)）。
#
# 降级策略：
#   - 缺少 pkg-config 或 x11/xcb → 跳过本模块（上层以 if(TARGET lpx11) 判断）；
#   - 缺少 xext，或选项 LOONGPEN_NO_XSHAPE=ON → 定义 LOONGPEN_NO_XSHAPE 编译，
#     输入穿透降级为"整窗接受输入"（功能可用但画面区域不穿透）。
# 说明：根 CMakeLists 已全局 CMAKE_AUTOMOC ON，本模块 Q_OBJECT 头文件自动 moc。
# ============================================================================

option(LOONGPEN_NO_XSHAPE "禁用 XShape 输入穿透（无 libXext 环境降级编译）" OFF)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LP_PC_X11  IMPORTED_TARGET QUIET x11)
    pkg_check_modules(LP_PC_XCB  IMPORTED_TARGET QUIET xcb)
    pkg_check_modules(LP_PC_XEXT IMPORTED_TARGET QUIET xext)
endif()

if(NOT LP_PC_X11_FOUND OR NOT LP_PC_XCB_FOUND)
    message(WARNING "loongpen/src/x11: pkg-config 未找到 x11/xcb，跳过 lpx11 模块"
                    "（X11 窗口跟踪与输入穿透不可用）")
    return()
endif()

set(LP_X11_MODULE_SOURCES
    XcbTrackerImpl.h
    XcbTrackerImpl.cpp
    OverlayWindow.h
    OverlayWindow.cpp
    InputRegionController.h
    InputRegionController.cpp
)

add_library(lpx11 STATIC ${LP_X11_MODULE_SOURCES})

# 以 src/ 为包含根，统一 "x11/..."、"common/..." 引用方式；PUBLIC 传递给链接方
target_include_directories(lpx11 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_link_libraries(lpx11 PUBLIC
    Qt6::Widgets
    PkgConfig::LP_PC_X11
    PkgConfig::LP_PC_XCB
)

# OverlayWindow include "ink/InkInputHandler.h"（InkMode 枚举），声明对 lpink 的
# 真实依赖，避免仅靠双方 PUBLIC 暴露 src/ 根才碰巧编译通过
if(TARGET lpink)
    target_link_libraries(lpx11 PUBLIC lpink)
endif()

if(NOT LOONGPEN_NO_XSHAPE AND LP_PC_XEXT_FOUND)
    target_link_libraries(lpx11 PUBLIC PkgConfig::LP_PC_XEXT)
else()
    target_compile_definitions(lpx11 PUBLIC LOONGPEN_NO_XSHAPE)
    if(NOT LOONGPEN_NO_XSHAPE)
        message(WARNING "loongpen/src/x11: 未找到 xext（libXext），"
                        "XShape 输入穿透降级为整窗接受输入")
    endif()
endif()
