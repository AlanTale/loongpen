# ============================================================================
# loongpen/src 构建脚本
# 模块化：ink（笔迹引擎/渲染线程/触控）、wps+dbus（WPS 状态同步）、
#        x11（窗口同步/叠加层/穿透，X11 可用时）、ui（双侧镜像侧边栏）、
#        core（AppController 装配）。
# ============================================================================

# —— 模块静态库 ——
add_subdirectory(ink)
add_subdirectory(wps)
if(X11_FOUND)
    add_subdirectory(x11)
endif()
add_subdirectory(ui)
add_subdirectory(update)
add_subdirectory(collab)

set(LOONGPEN_SOURCES
    main.cpp
    core/AppController.h
    core/AppController.cpp
    common/Contracts.h
    common/DebugLog.h
)

add_executable(loongpen ${LOONGPEN_SOURCES})

# 品牌图标以 Qt 资源内嵌（窗口图标 / 关于页），运行期不依赖安装路径查找。
# 刻意挂在可执行目标而不是 lpui 静态库上：静态库里的资源初始化对象可能被
# 链接器丢弃（没有任何符号被引用时），运行期 :/icons/loongpen.png 就取不到。
qt_add_resources(loongpen "loongpen_logo"
    PREFIX "/icons"
    BASE "ui/resources"
    FILES ui/resources/loongpen.png)

# 版本号唯一来源：CMake PROJECT_VERSION → main.cpp 的 applicationVersion()
target_compile_definitions(loongpen PRIVATE LP_VERSION="${PROJECT_VERSION}")

target_include_directories(loongpen PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(loongpen PRIVATE
    lpink
    lpwps
    lpui
    lpupdate
    lpcollab
    Qt6::Widgets
    Qt6::DBus
    Qt6::Gui
    Qt6::Network
)

# X11 窗口同步模块为运行必需（叠加层/输入穿透/窗口跟踪均在其中）；
# 缺失时直接报明确错误，避免 AppController 编译失败产生混乱信息。
if(NOT TARGET lpx11)
    message(FATAL_ERROR
        "loongpen 需要 X11 开发依赖（pkg-config x11 + xcb）。"
        "请安装 libx11-dev libxcb1-dev 后重新配置"
        "（libxext-dev 可选，用于 XShape 输入穿透，缺失时自动降级）。")
endif()
target_link_libraries(loongpen PRIVATE lpx11 ${X11_LIBRARIES})
