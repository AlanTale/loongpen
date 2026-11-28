# ============================================================================
# lpwps —— WPS 状态同步模块（Task2）
# 内容：WpsMonitorImpl（契约实现类）+ WpsDBusClient（D-Bus 客户端封装）
#       + PageTracker（独立页码变化检测）
#       + WpsBridge（WPS 加载项桥：本机回环事件接收，官方接口通道）
#       + XcbPoller（XCB 轮询降级）+ XtestKeys（XTEST 按键兜底）
# 由上层构建脚本 add_subdirectory(wps) 后 target_link_libraries(loongpen lpwps)。
# 说明：XTEST 扩展的 pkg-config 包名是 xtst（Xlib 扩展）；xcb 侧并无实际
# 存在名为 xcb-test 的包，故按真实包名 xcb / x11 / xext / xtst 探测。
# 缺 xtst/x11 → 定义 LOONGPEN_NO_XTEST（XtestKeys 空实现）；
# 缺 xcb      → 定义 LOONGPEN_NO_XCB（XcbPoller 空实现）。
# ============================================================================

set(LPWPS_DIR ${CMAKE_CURRENT_SOURCE_DIR})

set(LPWPS_SOURCES
    ${LPWPS_DIR}/WpsMonitorImpl.cpp
    ${LPWPS_DIR}/PageTracker.cpp
    ${LPWPS_DIR}/WpsBridge.cpp
    ${LPWPS_DIR}/WpsAddonInstaller.cpp
    ${LPWPS_DIR}/XcbPoller.cpp
    ${LPWPS_DIR}/XtestKeys.cpp
    ${LPWPS_DIR}/../dbus/WpsDBusClient.cpp
)

set(LPWPS_HEADERS
    ${LPWPS_DIR}/WpsMonitorImpl.h
    ${LPWPS_DIR}/PageTracker.h
    ${LPWPS_DIR}/WpsBridge.h
    ${LPWPS_DIR}/WpsAddonInstaller.h
    ${LPWPS_DIR}/XcbPoller.h
    ${LPWPS_DIR}/XtestKeys.h
    ${LPWPS_DIR}/../dbus/WpsDBusClient.h
)

# ---------------------------------------------------------------------------
# X11 / XCB 依赖探测（pkg-config）
# ---------------------------------------------------------------------------
find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
    pkg_check_modules(LPWPS_XCB  QUIET IMPORTED_TARGET xcb)
    pkg_check_modules(LPWPS_X11  QUIET IMPORTED_TARGET x11)
    pkg_check_modules(LPWPS_XEXT QUIET IMPORTED_TARGET xext)
    pkg_check_modules(LPWPS_XTST QUIET IMPORTED_TARGET xtst)
endif()

add_library(lpwps STATIC ${LPWPS_SOURCES} ${LPWPS_HEADERS})

# 对外暴露模块目录与 src 根目录（供 "common/Contracts.h"、"dbus/..." 方式包含）
target_include_directories(lpwps PUBLIC
    ${LPWPS_DIR}
    ${LPWPS_DIR}/..
)

# Qt6 依赖（本模块仅用 Core/Gui（Contracts.h 的 QColor 属 QtGui）+ QtDBus）
target_link_libraries(lpwps PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::DBus
)

# xcb：找不到时空实现 XcbPoller
if(LPWPS_XCB_FOUND)
    target_link_libraries(lpwps PUBLIC PkgConfig::LPWPS_XCB)
else()
    target_compile_definitions(lpwps PUBLIC LOONGPEN_NO_XCB)
    message(STATUS "loongpen: xcb (pkg-config) 未找到，XcbPoller 编译为空实现")
endif()

# x11 / xext
if(LPWPS_X11_FOUND)
    target_link_libraries(lpwps PUBLIC PkgConfig::LPWPS_X11)
endif()
if(LPWPS_XEXT_FOUND)
    target_link_libraries(lpwps PUBLIC PkgConfig::LPWPS_XEXT)
endif()

# xtst（XTEST）：找不到（或缺 x11）时空实现 XtestKeys
if(LPWPS_XTST_FOUND AND LPWPS_X11_FOUND)
    target_link_libraries(lpwps PUBLIC PkgConfig::LPWPS_XTST)
else()
    target_compile_definitions(lpwps PUBLIC LOONGPEN_NO_XTEST)
    message(STATUS "loongpen: xtst/x11 (pkg-config) 未找到，XtestKeys 编译为空实现")
endif()

# ---------------------------------------------------------------------------
# 防止 AUTOMOC 在本目标重复生成 moc_Contracts.cpp：
# Contracts.h 由主程序目标（src/CMakeLists.txt 已列出）与本模块共同包含，
# 若两侧都生成 moc 会造成 WpsMonitor 元对象符号重复定义。
# （契约头文件的 moc 由主程序目标统一编译，本模块仅使用其符号。）
# ---------------------------------------------------------------------------
set_source_files_properties(${LPWPS_DIR}/../common/Contracts.h
    PROPERTIES SKIP_AUTOMOC ON)
