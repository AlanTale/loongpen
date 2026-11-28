#pragma once
// ============================================================================
// XcbTrackerImpl.h —— lp::XcbTracker 的 XCB 实现（Task3）
//
// 职责：
//   1. 事件驱动跟踪 WPS 全屏放映窗口：
//      锁定窗口后对其 SelectInput(StructureNotify)，可收到
//      ConfigureNotify / MapNotify / UnmapNotify / DestroyNotify 等结构事件，
//      几何变化即时刷新客户区（StructureNotify 已包含对本窗口自身的
//      ConfigureNotify 投递，无需另选 SubstructureNotify）。
//   2. 兜底 QTimer（自适应节拍：已锁定 200ms / 空闲扫描 600ms）：
//        - 窗口 id 未知时扫描根窗口树，查找 WM_CLASS 含 "wps"（不分大小写）
//          且带 _NET_WM_STATE_FULLSCREEN 的窗口 → emit wpsFullscreenWindowChanged(id)；
//        - 已锁定时兜底轮询客户区几何（防事件丢失）；
//        - 窗口丢失 → emit wpsFullscreenWindowChanged(0)。
//   3. 客户区几何（根坐标）：xcb_get_geometry + xcb_translate_coordinates
//      （返回的即客户区几何，天然排除 WM 边框/标题栏，不覆盖标题栏/任务栏）。
//   4. xcb 连接断开自动重连（≥2s 节流），全程容错不崩溃。
//
// 对外契约见 src/common/Contracts.h 的 lp::XcbTracker（禁止修改契约）。
// 仅在 xcb 库可用时构建，见 src/x11/CMakeLists.txt。
// 线程约束：所有 XCB 调用与信号发射均在 GUI 线程（自有 xcb 连接 + QSocketNotifier）。
// ============================================================================

#include <QObject>
#include <QRect>

#include <xcb/xcb.h>   // 直接引入：xcb.h 的 typedef 与前向声明混用会冲突

#include "common/Contracts.h"

class QTimer;
class QSocketNotifier;

namespace lp {

class XcbTrackerImpl : public XcbTracker
{
    Q_OBJECT
public:
    explicit XcbTrackerImpl(QObject* parent = nullptr);
    ~XcbTrackerImpl() override;

    void start() override;

private slots:
    void onXcbSocketReady();   // xcb fd 可读：排水事件队列
    void onPollTick();         // 200ms 兜底轮询
    void onReconnectTick();    // 断线后重连（2s 节流）

private:
    // ---- 连接管理 ----
    bool ensureConnection();
    void handleConnectionLost();
    quint32 internAtom(const char* name);
    void internAtoms();

    // ---- 事件泵 ----
    void pumpEvents();
    void handleEvent(xcb_generic_event_t* event);

    // ---- 窗口发现 / 跟踪 ----
    void pollOnce();
    void updatePollInterval();   // 按"已锁定/空闲扫描"切换兜底轮询节拍
    void scanRootForWpsWindow();
    void scanTreeForWpsWindow(xcb_window_t win, int depth); // 限深递归发现
    void trackWindow(quint32 windowId);
    void loseWindow(const char* reason);
    void revalidateTrackedWindow();
    void selectInputOn(quint32 windowId, bool enable);

    // ---- 判定与几何 ----
    bool isWpsFullscreenWindow(quint32 windowId);
    bool isWpsClass(quint32 windowId);
    bool hasFullscreenState(quint32 windowId);
    bool clientRectCoversRoot(quint32 windowId);
    QRect queryClientRect(quint32 windowId, bool* ok = nullptr); // 根坐标客户区
    void refreshGeometry();

    xcb_connection_t* m_conn = nullptr;    // 自有 xcb 连接（独立于 Qt 平台连接）
    xcb_screen_t* m_screen = nullptr;
    QSocketNotifier* m_notifier = nullptr; // xcb fd 事件就绪通知
    QTimer* m_pollTimer = nullptr;         // 200ms 兜底
    QTimer* m_reconnectTimer = nullptr;    // 断线重连节流（single-shot ≥2s）

    quint32 m_wpsWindow = 0;               // 当前锁定的 WPS 全屏放映窗口（0=未知）
    QRect m_lastClientRect;                // 上次上报的客户区（根坐标）
    int m_geomFailCount = 0;               // 连续几何查询失败计数（≥阈值按窗口丢失处理）

    // 已 intern 的 EWMH 原子（0 = 不可用，届时走几何回退判定）
    quint32 m_atomNetWmState = 0;
    quint32 m_atomNetWmStateFullscreen = 0;
    quint32 m_atomFrameExtents = 0;   // 几何回退的"无装饰"减法判据用
    quint32 m_decorRejectLoggedWin = 0;  // 已打过"装饰否决"日志的窗口（防每轮刷屏）
};

} // namespace lp
