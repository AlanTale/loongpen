cmake_minimum_required(VERSION 3.16)

project(loongpen VERSION 0.0.1 LANGUAGES CXX)

# ---------------------------------------------------------------------------
# C++17 强制
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# AUTOMOC：处理 src/common/Contracts.h 等含 Q_OBJECT 的抽象接口头文件
set(CMAKE_AUTOMOC ON)

# ---------------------------------------------------------------------------
# 调试日志开关（三态）：
#   RUNTIME（默认）：不定义宏 —— LP_DEBUG 走运行期环境变量 LOONGPEN_DEBUG。
#                    交付包为 Release 时靠它现场取证（见 .trae/lp-regress3.sh R6）
#   ON ：恒输出（定义 LOONGPEN_DEBUG_LOG），本机调试用
#   OFF：彻底剥离 —— 定义 LOONGPEN_DEBUG_LOG_STRIPPED，LP_DEBUG 编译为空，
#        探针字符串不进入二进制（.trae/build_variants.sh 会断言其不残留）
# 注：默认值与显式 OFF 必须区分开 —— 前者要保留运行期开关（Release 取证），
#     后者要彻底移除探针，故用三态字符串而非 bool option。
# ---------------------------------------------------------------------------
set(LOONGPEN_ENABLE_DEBUG_LOG "RUNTIME" CACHE STRING
    "调试日志：RUNTIME(默认,运行期开关) / ON(恒输出) / OFF(彻底剥离探针)")
string(TOUPPER "${LOONGPEN_ENABLE_DEBUG_LOG}" LOONGPEN_DEBUG_LOG_MODE)
if(LOONGPEN_DEBUG_LOG_MODE STREQUAL "ON" OR LOONGPEN_DEBUG_LOG_MODE STREQUAL "TRUE"
   OR LOONGPEN_DEBUG_LOG_MODE STREQUAL "1" OR LOONGPEN_DEBUG_LOG_MODE STREQUAL "YES")
    add_compile_definitions(LOONGPEN_DEBUG_LOG)
elseif(LOONGPEN_DEBUG_LOG_MODE STREQUAL "OFF" OR LOONGPEN_DEBUG_LOG_MODE STREQUAL "FALSE"
       OR LOONGPEN_DEBUG_LOG_MODE STREQUAL "0" OR LOONGPEN_DEBUG_LOG_MODE STREQUAL "NO")
    add_compile_definitions(LOONGPEN_DEBUG_LOG_STRIPPED)
endif()

# ---------------------------------------------------------------------------
# Qt6 组件：Widgets / DBus / Gui / Network
# Network：自动更新（HTTPS 拉取 version.json、下载安装包）。
# 版本下限 6.2：代码仅使用 Qt6.0+ 稳定 API（QEventPoint/points/globalPosition
# 等），未依赖任何 6.5 独有特性；放宽门槛以兼容 Ubuntu 22.04 / 麒麟源。
# ---------------------------------------------------------------------------
find_package(Qt6 6.2 REQUIRED COMPONENTS Widgets DBus Gui Network)

# X11 依赖（不引入 QtX11；X11 相关源文件在 src/x11/ 内做条件编译）。
# 运行必需：缺失时 src/CMakeLists.txt 给出明确配置错误
find_package(X11)

# ---------------------------------------------------------------------------
# loongarch64 优化：Release 加 -O2；-march 由 LOONGPEN_MARCH 控制
# 默认 loongarch64（基础 ISA，跨机器可分发）；native 仅限本机性能验证
# ---------------------------------------------------------------------------
include(CheckCXXCompilerFlag)
set(LOONGPEN_MARCH "loongarch64" CACHE STRING "loongarch64 目标微架构（native=本机）")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "loongarch64")
    add_compile_options($<$<CONFIG:Release>:-O2>)
    string(STRIP "${LOONGPEN_MARCH}" LOONGPEN_MARCH)
    if(LOONGPEN_MARCH)
        check_cxx_compiler_flag("-march=${LOONGPEN_MARCH}" LOONGPEN_HAVE_MARCH)
        if(LOONGPEN_HAVE_MARCH)
            add_compile_options(-march=${LOONGPEN_MARCH})
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# 编译加固（GNU/Clang）：栈保护 + 宏加固 + RELRO
# ---------------------------------------------------------------------------
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-fstack-protector-strong)
    # 常用告警全开（不启用 -Werror，避免环境差异阻断构建）
    add_compile_options(-Wall -Wextra)
    # _FORTIFY_SOURCE 需要优化才生效，仅非 Debug 配置启用（避免 -O0 下告警）
    add_compile_definitions($<$<NOT:$<CONFIG:Debug>>:_FORTIFY_SOURCE=2>)
    add_link_options(-Wl,-z,relro,-z,now)
endif()

add_subdirectory(src)

install(TARGETS loongpen DESTINATION bin)
