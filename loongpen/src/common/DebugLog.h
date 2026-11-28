#pragma once
// ============================================================================
// DebugLog.h —— 调试日志
//
// 三种构建模式（由 CMake 选项 LOONGPEN_ENABLE_DEBUG_LOG 决定）：
//   1) RUNTIME（默认）：不定义宏 → 运行期读一次环境变量 LOONGPEN_DEBUG
//      （非空且非 '0'）→ 输出。交付包是 Release（无编译期宏），现场无法重新
//      编译时用它取证：LOONGPEN_DEBUG=1 /usr/bin/loongpen 2>/tmp/lp.log
//      （探针字符串保留在二进制只读数据段 —— 这是运行期开关的前提）
//   2) ON：定义 LOONGPEN_DEBUG_LOG（LOONGPEN_ENABLE_DEBUG_LOG=ON）→ 恒输出
//   3) OFF：定义 LOONGPEN_DEBUG_LOG_STRIPPED（=OFF）→ LP_DEBUG 编译为空，
//      探针字符串不进入二进制（极致精简/分发构建；build_variants.sh 会断言）
//
// 用法：
//   LP_DEBUG("TOUCH", "x=%.3f y=%.3f p=%.2f", x, y, pressure);
//
// 分类约定（category 参数）：
//   TOUCH  触控点/输入    WPS     WPS 状态
//   PAGE   页码           WIN     窗口位置/几何
//   RENDER 渲染线程       ERASER  擦除
//   UI     侧边栏/面板
// ============================================================================

#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <ctime>

#if defined(LOONGPEN_DEBUG_LOG_STRIPPED)

// 彻底剥离：LP_DEBUG 为空语句，参数不求值，字符串常量不进入二进制。
// 注意本模式下 lpDebugEnabled/lpDebugWrite 不再定义（无调用点，见 grep）。
#define LP_DEBUG(category, ...) ((void)0)

#else

// 开关判定：编译期宏优先；否则读一次环境变量并缓存（避免热路径反复 getenv）
inline bool lpDebugEnabled()
{
#ifdef LOONGPEN_DEBUG_LOG
    return true;
#else
    static const bool on = []() {
        const char* v = std::getenv("LOONGPEN_DEBUG");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
#endif
}

inline void lpDebugWrite(const char* category, const char* fmt, ...)
{
    std::timespec ts{};
    ::timespec_get(&ts, TIME_UTC);
    std::tm tmv{};
#ifdef _WIN32
    ::localtime_s(&tmv, &ts.tv_sec);
#else
    ::localtime_r(&ts.tv_sec, &tmv);
#endif
    char stamp[24];
    std::snprintf(stamp, sizeof(stamp), "%02d:%02d:%02d.%03ld",
                  tmv.tm_hour, tmv.tm_min, tmv.tm_sec,
                  static_cast<long>(ts.tv_nsec / 1000000L));
    std::fprintf(stderr, "[LP %s][%s] ", stamp, category);
    std::va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

#define LP_DEBUG(category, ...) \
    do { if (::lpDebugEnabled()) ::lpDebugWrite(category, __VA_ARGS__); } while (0)

#endif // LOONGPEN_DEBUG_LOG_STRIPPED
