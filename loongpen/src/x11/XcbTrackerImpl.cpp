// ============================================================================
// XcbTrackerImpl.cpp —— lp::XcbTracker 的 XCB 实现（Task3）
// 事件驱动（StructureNotify）+ 200ms 兜底轮询 + 断线自动重连（≥2s 节流）
// 全程容错：任何 XCB 请求失败均只忽略/降级，不崩溃。
// ============================================================================

#include "x11/XcbTrackerImpl.h"

#include "common/DebugLog.h"

#include <QByteArray>
#include <QGuiApplication>
#include <QList>
#include <QScreen>
#include <QSocketNotifier>
#include <QTimer>
#include <QtGlobal>

#include <xcb/xcb.h>

#include <cstdlib>
#include <cstring>

namespace lp {

namespace {

constexpr int kPollIntervalMs    = 200;  // 已锁定窗口时的兜底几何轮询间隔
// 未锁定窗口时的扫描间隔：每轮都要对根窗口树做同步递归往返（数十次 xcb
// round-trip），而放映开始前的绝大多数时间都处于"未锁定"状态；同时
// XcbPoller 也在做同样的全树扫描。放宽到 600ms 可把空载扫描开销降为 1/3，
// 放映检测本身由 XcbPoller/WpsMonitor 的节拍驱动，不受此影响。
constexpr int kPollScanMs        = 600;  // 未锁定窗口（空闲扫描）间隔
constexpr int kReconnectDelayMs  = 2000; // 断线重连最小间隔（≥2s 节流）
constexpr uint32_t kPropertyLongs = 256; // 属性一次读取长度（32bit 单位）
constexpr int kGeomFailMax       = 5;    // 连续几何失败阈值：视为窗口已丢失
constexpr int kMaxScanDepth      = 4;    // 窗口发现扫描最大递归深度（root→frame→client 足够）

// 物理像素 → Qt 逻辑像素（与 XcbPoller 同策略：判定保留物理，输出换算逻辑）。
// queryClientRect 保持物理供 clientRectCoversRoot 判定，refreshGeometry 在
// 对外发射前调用本函数，保证 HiDPI 屏上叠加层/笔迹/穿透坐标一致。
QRect physToLogical(const QRect& physical)
{
    if (physical.isNull())
        return physical;
    const QPoint center = physical.center();
    // screenAt 期望 Qt 逻辑坐标，而 XCB 几何为物理坐标；HiDPI 下会取错屏
    // 甚至返回空（DPR 回退 1.0，叠加层整体错位）。按"物理几何 = 逻辑
    // geometry × DPR"归属匹配，未命中再退回 screenAt。
    const QList<QScreen*> screens = QGuiApplication::screens();
    for (const QScreen* s : screens) {
        if (!s)
            continue;
        const qreal dpr = s->devicePixelRatio();
        const QRect geo = s->geometry();
        const QRect phys(qRound(geo.x() * dpr), qRound(geo.y() * dpr),
                         qRound(geo.width() * dpr), qRound(geo.height() * dpr));
        if (phys.contains(center)) {
            if (dpr <= 1.0)
                return physical;
            return QRect(qRound(physical.x() / dpr), qRound(physical.y() / dpr),
                         qRound(physical.width() / dpr), qRound(physical.height() / dpr));
        }
    }
    const QScreen* screen = QGuiApplication::screenAt(center);
    const qreal dpr = screen ? screen->devicePixelRatio() : 1.0;
    if (dpr <= 1.0)
        return physical;
    return QRect(qRound(physical.x() / dpr), qRound(physical.y() / dpr),
                 qRound(physical.width() / dpr), qRound(physical.height() / dpr));
}

// 读取窗口 8bit 字符串属性（如 WM_CLASS）；失败或类型不符返回空
QByteArray readByteProperty(xcb_connection_t* conn, xcb_window_t window,
                            xcb_atom_t property, xcb_atom_t type)
{
    const xcb_get_property_cookie_t ck =
        xcb_get_property_unchecked(conn, 0, window, property, type, 0, kPropertyLongs);
    xcb_get_property_reply_t* rep = xcb_get_property_reply(conn, ck, nullptr);
    if (!rep)
        return {};
    QByteArray out;
    if (rep->type == type && rep->format == 8) {
        out = QByteArray(static_cast<const char*>(xcb_get_property_value(rep)),
                         int(xcb_get_property_value_length(rep)));
    }
    std::free(rep);
    return out;
}

// 是否被 WM 装饰（有标题栏/边框）：仅当能读到 _NET_FRAME_EXTENTS 且**至少
// 一条边 ≥ kDecorMinPx** 时返回 true；属性缺失/不可读一律 false（不额外限制，
// 避免在非 EWMH 的 WM 上把真放映一并否掉）。
// 阈值不用 !=0 的理由见 XcbPoller::decorated；判据须与 XcbPoller 一致，
// 否则两源漂移（tracker 锁定编辑态窗口而 poller 不认）。
bool windowDecorated(xcb_connection_t* conn, xcb_window_t win, xcb_atom_t atom)
{
    if (!conn || atom == XCB_NONE)
        return false;
    const xcb_get_property_cookie_t ck =
        xcb_get_property_unchecked(conn, 0, win, atom, XCB_ATOM_ANY, 0, 4);
    xcb_get_property_reply_t* rep = xcb_get_property_reply(conn, ck, nullptr);
    if (!rep)
        return false;
    bool decorated = false;
    if (rep->format == 32 && xcb_get_property_value_length(rep) >= 16) {
        const quint32* v =
            static_cast<const quint32*>(xcb_get_property_value(rep));
        decorated = qMax(qMax(v[0], v[1]), qMax(v[2], v[3])) >= 8;
    }
    std::free(rep);
    return decorated;
}

} // namespace

XcbTrackerImpl::XcbTrackerImpl(QObject* parent)
    : XcbTracker(parent)
{
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(kPollIntervalMs);
    connect(m_pollTimer, &QTimer::timeout, this, &XcbTrackerImpl::onPollTick);

    m_reconnectTimer = new QTimer(this);
    m_reconnectTimer->setSingleShot(true);
    m_reconnectTimer->setInterval(kReconnectDelayMs);
    connect(m_reconnectTimer, &QTimer::timeout, this, &XcbTrackerImpl::onReconnectTick);
}

XcbTrackerImpl::~XcbTrackerImpl()
{
    if (m_notifier)
        m_notifier->setEnabled(false); // 防止析构期间再触发回调
    if (m_conn)
        xcb_disconnect(m_conn);
    m_conn = nullptr;
    m_screen = nullptr;
}

void XcbTrackerImpl::start()
{
    if (m_conn) // 幂等
        return;
    ensureConnection(); // 失败时内部已安排 ≥2s 后重连
}

// ---------------------------------------------------------------------------
// 连接管理
// ---------------------------------------------------------------------------
bool XcbTrackerImpl::ensureConnection()
{
    if (m_conn)
        return true;

    int screenIndex = 0;
    m_conn = xcb_connect(nullptr, &screenIndex);
    if (!m_conn || xcb_connection_has_error(m_conn)) {
        if (m_conn) {
            xcb_disconnect(m_conn);
            m_conn = nullptr;
        }
        m_screen = nullptr;
        LP_DEBUG("WIN", "xcb 连接失败，%d ms 后自动重试", kReconnectDelayMs);
        m_reconnectTimer->start(kReconnectDelayMs); // ≥2s 节流
        return false;
    }

    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(m_conn));
    for (int i = 0; i < screenIndex && it.rem > 0; ++i)
        xcb_screen_next(&it);
    m_screen = it.data;
    if (!m_screen) {
        handleConnectionLost();
        return false;
    }

    internAtoms();

    if (m_notifier) {
        // 与 WpsBridge 一致：先停止通知，再重建连接/销毁旧 notifier，
        // 避免旧 fd 的残留可读事件回调到新连接状态。
        m_notifier->setEnabled(false);
        m_notifier->deleteLater();
    }
    m_notifier = new QSocketNotifier(xcb_get_file_descriptor(m_conn),
                                     QSocketNotifier::Type::Read, this);
    connect(m_notifier, &QSocketNotifier::activated, this, &XcbTrackerImpl::onXcbSocketReady);

    m_pollTimer->start(kPollScanMs);
    updatePollInterval();
    LP_DEBUG("WIN", "xcb 已连接（screen=%d）", screenIndex);

    // 重连场景：复核既有跟踪目标并立即补一轮发现
    revalidateTrackedWindow();
    return true;
}

void XcbTrackerImpl::handleConnectionLost()
{
    if (m_notifier) {
        m_notifier->setEnabled(false);
        m_notifier->deleteLater();
        m_notifier = nullptr;
    }
    if (m_conn)
        xcb_disconnect(m_conn);
    m_conn = nullptr;
    m_screen = nullptr;
    m_pollTimer->stop();
    // 保留 m_wpsWindow，重连成功后由 revalidateTrackedWindow 复核其是否仍有效
    LP_DEBUG("WIN", "xcb 连接断开，%d ms 后自动重连", kReconnectDelayMs);
    m_reconnectTimer->start(kReconnectDelayMs); // ≥2s 节流
}

quint32 XcbTrackerImpl::internAtom(const char* name)
{
    const xcb_intern_atom_cookie_t ck =
        xcb_intern_atom(m_conn, 1, uint16_t(std::strlen(name)), name);
    xcb_intern_atom_reply_t* rep = xcb_intern_atom_reply(m_conn, ck, nullptr);
    if (!rep)
        return 0; // 0 == XCB_NONE，视为不可用
    const quint32 atom = rep->atom;
    std::free(rep);
    return atom;
}

void XcbTrackerImpl::internAtoms()
{
    m_atomNetWmState = internAtom("_NET_WM_STATE");
    m_atomNetWmStateFullscreen = internAtom("_NET_WM_STATE_FULLSCREEN");
    m_atomFrameExtents = internAtom("_NET_FRAME_EXTENTS");
}

// ---------------------------------------------------------------------------
// 事件泵
// ---------------------------------------------------------------------------
void XcbTrackerImpl::onXcbSocketReady()
{
    pumpEvents();
}

void XcbTrackerImpl::onReconnectTick()
{
    ensureConnection();
}

void XcbTrackerImpl::onPollTick()
{
    if (!m_conn)
        return;
    pumpEvents(); // 兜底排水，防 QSocketNotifier 漏报
    pollOnce();
}

void XcbTrackerImpl::updatePollInterval()
{
    // 锁定前每轮都是全树扫描，锁定时只查单窗口几何 —— 两者代价差一个量级
    const int want = (m_wpsWindow != 0) ? kPollIntervalMs : kPollScanMs;
    if (m_pollTimer->interval() != want)
        m_pollTimer->setInterval(want);
}

void XcbTrackerImpl::pumpEvents()
{
    if (!m_conn)
        return;
    while (xcb_generic_event_t* event = xcb_poll_for_event(m_conn)) {
        handleEvent(event);
        std::free(event);
    }
    if (xcb_connection_has_error(m_conn)) {
        handleConnectionLost();
        return;
    }
    // 事件泵在 socket 就绪与 200ms 兜底轮询两条路径都调用（pumpEvents 负责排水）
    if (m_notifier && !m_notifier->isEnabled())
        m_notifier->setEnabled(true);
}

void XcbTrackerImpl::handleEvent(xcb_generic_event_t* event)
{
    const uint8_t type = event->response_type & 0x7f;
    switch (type) {
    case XCB_CONFIGURE_NOTIFY: {
        // event 字段 = 我们 SelectInput 的窗口（本窗口自身的 ConfigureNotify）
        auto* e = reinterpret_cast<xcb_configure_notify_event_t*>(event);
        if (e->event == m_wpsWindow)
            refreshGeometry();
        break;
    }
    case XCB_MAP_NOTIFY: {
        auto* e = reinterpret_cast<xcb_map_notify_event_t*>(event);
        if (e->event == m_wpsWindow)
            refreshGeometry();
        break;
    }
    case XCB_REPARENT_NOTIFY: {
        // 与 map_notify 分开 cast：两者仅首字段 event 布局一致，
        // 复用同一结构读取后续字段会错位
        auto* e = reinterpret_cast<xcb_reparent_notify_event_t*>(event);
        if (e->event == m_wpsWindow)
            refreshGeometry();
        break;
    }
    case XCB_UNMAP_NOTIFY: {
        auto* e = reinterpret_cast<xcb_unmap_notify_event_t*>(event);
        if (e->event == m_wpsWindow)
            loseWindow("unmap");
        break;
    }
    case XCB_DESTROY_NOTIFY: {
        auto* e = reinterpret_cast<xcb_destroy_notify_event_t*>(event);
        if (e->event == m_wpsWindow)
            loseWindow("destroy");
        break;
    }
    default:
        break;
    }
}

// ---------------------------------------------------------------------------
// 窗口发现 / 跟踪
// ---------------------------------------------------------------------------
void XcbTrackerImpl::pollOnce()
{
    if (!m_conn || !m_screen)
        return;
    if (m_wpsWindow != 0) {
        // 已锁定：周期性复核全屏状态。WPS 退出放映回到编辑态（窗口未销毁、
        // 仅缩放、无 unmap）时若只刷新几何，编辑窗口几何会被当作放映客户区
        // 持续上报，污染 AppController 的 m_clientRect（重入放映首帧错位）
        if (!isWpsFullscreenWindow(m_wpsWindow)) {
            loseWindow("no longer fullscreen");
            return;
        }
        refreshGeometry();      // 已锁定：兜底轮询几何（防事件丢失）
    } else {
        scanRootForWpsWindow(); // 未锁定：扫描根树发现放映窗口
    }
}

void XcbTrackerImpl::scanRootForWpsWindow()
{
    if (!m_conn || !m_screen)
        return;
    // 递归扫描（限深）：部分 WM 会给全屏窗口套 frame 容器，WPS 客户窗口
    // 是 frame 的子窗口而非 root 直接子窗口，只扫一层会漏检。
    scanTreeForWpsWindow(m_screen->root, 0);
}

void XcbTrackerImpl::scanTreeForWpsWindow(xcb_window_t win, int depth)
{
    if (!m_conn || !m_screen || m_wpsWindow != 0 || depth > kMaxScanDepth)
        return;
    const xcb_query_tree_cookie_t ck = xcb_query_tree_unchecked(m_conn, win);
    xcb_query_tree_reply_t* rep = xcb_query_tree_reply(m_conn, ck, nullptr);
    if (!rep)
        return; // 出错忽略，下轮重试

    xcb_window_t* children = xcb_query_tree_children(rep);
    const int count = xcb_query_tree_children_length(rep);
    // children 自底向上堆叠排列，自顶向下扫描优先命中放映窗口
    for (int i = count - 1; i >= 0 && m_wpsWindow == 0; --i) {
        const xcb_window_t c = children[i];
        if (isWpsFullscreenWindow(c)) {
            std::free(rep);
            trackWindow(c);
            return;
        }
#ifdef LOONGPEN_DEBUG_LOG
        // 现场诊断：全屏但 WM_CLASS 不匹配的窗口（麒麟/UOS 上 WPS 各版本
        // 类名存在差异，此日志可直接暴露漏判原因）
        if (hasFullscreenState(c)) {
            const QByteArray raw = readByteProperty(
                m_conn, xcb_window_t(c), XCB_ATOM_WM_CLASS, XCB_ATOM_STRING);
            LP_DEBUG("WIN", "全屏窗口类名不匹配: 0x%x class=%s",
                     static_cast<unsigned>(c), raw.constData());
        }
#endif
    }
    for (int i = count - 1; i >= 0 && m_wpsWindow == 0; --i)
        scanTreeForWpsWindow(children[i], depth + 1);
    std::free(rep);
}

void XcbTrackerImpl::trackWindow(quint32 windowId)
{
    m_wpsWindow = windowId;
    updatePollInterval();             // 已锁定：回到 200ms 几何兜底
    selectInputOn(m_wpsWindow, true); // 事件驱动：StructureNotify（含 ConfigureNotify）
    xcb_flush(m_conn);
    LP_DEBUG("WIN", "锁定 WPS 全屏放映窗口 0x%x", m_wpsWindow);
    emit wpsFullscreenWindowChanged(m_wpsWindow);
    refreshGeometry();
}

void XcbTrackerImpl::loseWindow([[maybe_unused]] const char* reason)
{
    if (m_wpsWindow == 0)
        return;
    selectInputOn(m_wpsWindow, false); // 取消订阅（窗口可能已销毁，错误被忽略）
    xcb_flush(m_conn);
    LP_DEBUG("WIN", "丢失 WPS 全屏放映窗口 0x%x（%s）", m_wpsWindow, reason);
    m_wpsWindow = 0;
    updatePollInterval();             // 回到空闲扫描节拍
    m_lastClientRect = QRect();
    // 连续失败计数随窗口一起作废：否则阈值被"永久用光"——重新锁定后只要第一次
    // 几何查询失败（计数已达 kGeomFailMax）就立刻再次判定窗口丢失，退化成
    // 200ms 一轮的"扫描→锁定→丢失"空转，直到几何查询恢复正常。
    m_geomFailCount = 0;
    emit wpsFullscreenWindowChanged(0);
}

void XcbTrackerImpl::revalidateTrackedWindow()
{
    if (m_wpsWindow != 0) {
        if (isWpsFullscreenWindow(m_wpsWindow)) {
            selectInputOn(m_wpsWindow, true); // 新连接需重新 SelectInput
            refreshGeometry();
            return;
        }
        loseWindow("重连后复核失效");
        return; // 下轮 pollTick 立即重新扫描
    }
    scanRootForWpsWindow(); // 新连接：立即尝试发现
}

void XcbTrackerImpl::selectInputOn(quint32 windowId, bool enable)
{
    if (!m_conn || windowId == 0)
        return;
    // SelectInput 按客户端生效，不会影响其他客户端的事件订阅
    const uint32_t mask = enable ? uint32_t(XCB_EVENT_MASK_STRUCTURE_NOTIFY) : 0;
    xcb_change_window_attributes(m_conn, static_cast<xcb_window_t>(windowId),
                                 XCB_CW_EVENT_MASK, &mask);
}

// ---------------------------------------------------------------------------
// 判定
// ---------------------------------------------------------------------------
bool XcbTrackerImpl::isWpsFullscreenWindow(quint32 windowId)
{
    if (windowId == 0 || !m_conn)
        return false;
    if (!isWpsClass(windowId))
        return false;
    return hasFullscreenState(windowId);
}

bool XcbTrackerImpl::isWpsClass(quint32 windowId)
{
    // WM_CLASS 内容为 "instance\0class\0"；实例名/类名任一命中即认。
    // WPS 演示组件的 WM_CLASS 是 "wpp"（不含 "wps" 子串），只匹配 "wps"
    // 会在麒麟/UOS 上漏掉放映窗口（侧边栏不弹出），故同时匹配
    // "wpp" 与 "kingsoft"（兼容各版本 WPS 变体）。
    const QByteArray raw = readByteProperty(m_conn, xcb_window_t(windowId),
                                            XCB_ATOM_WM_CLASS, XCB_ATOM_STRING);
    if (raw.isEmpty())
        return false;
    static const char* kTokens[] = { "wps", "wpp", "kingsoft" };
    const QList<QByteArray> parts = raw.split('\0');
    for (const QByteArray& part : parts) {
        const QByteArray lower = part.toLower();
        for (const char* t : kTokens) {
            if (lower.contains(t))
                return true;
        }
    }
    return false;
}

bool XcbTrackerImpl::hasFullscreenState(quint32 windowId)
{
    if (m_conn && m_atomNetWmState != 0 && m_atomNetWmStateFullscreen != 0) {
        const xcb_get_property_cookie_t ck = xcb_get_property_unchecked(
            m_conn, 0, xcb_window_t(windowId), m_atomNetWmState,
            XCB_ATOM_ATOM, 0, kPropertyLongs);
        xcb_get_property_reply_t* rep = xcb_get_property_reply(m_conn, ck, nullptr);
        if (rep && rep->type == XCB_ATOM_ATOM && rep->format == 32) {
            const auto* atoms = static_cast<const xcb_atom_t*>(xcb_get_property_value(rep));
            const int count = int(xcb_get_property_value_length(rep)) / int(sizeof(xcb_atom_t));
            bool found = false;
            for (int i = 0; i < count; ++i) {
                if (atoms[i] == m_atomNetWmStateFullscreen) {
                    found = true;
                    break;
                }
            }
            std::free(rep);
            return found; // 属性可读：以 _NET_WM_STATE 为准
        }
        if (rep)
            std::free(rep);
        // 属性缺失/异常 → 走几何回退
    }
    // 几何回退的"无 WM 装饰"减法判据（与 XcbPoller::isFullscreen 一致）：
    // 编辑态窗口由 WM 管理、必有标题栏/边框；缺此判据时，任务栏隐藏后
    // 铺满整屏的编辑窗口会被 tracker 锁定并持续冒充放映客户区，
    // 既污染 AppController 的几何，也让"锁定→复核"逻辑误判。
    if (windowDecorated(m_conn, xcb_window_t(windowId), m_atomFrameExtents)) {
        // 日志按窗口去重：铺满整屏的编辑窗口每轮都会命中本分支，不去重会刷屏
        if (m_decorRejectLoggedWin != windowId) {
            m_decorRejectLoggedWin = windowId;
            LP_DEBUG("WIN", "几何回退命中但窗口有 WM 装饰（编辑态铺满屏）：0x%x",
                     static_cast<unsigned>(windowId));
        }
        return false;
    }
    return clientRectCoversRoot(windowId);
}

// ---------------------------------------------------------------------------
// 几何
// ---------------------------------------------------------------------------
bool XcbTrackerImpl::clientRectCoversRoot(quint32 windowId)
{
    if (!m_screen)
        return false;
    bool ok = false;
    const QRect rect = queryClientRect(windowId, &ok);
    if (!ok)
        return false;

    // 与 XcbPoller::coversScreen 同策略（两源判定一致，避免漂移）：
    // 1) 覆盖根屏幕 ≥95%（单屏）；
    // 2) 或覆盖任一 QScreen 物理 geometry（多屏 root 为并集，单屏放映
    //    窗口仅占并集一部分；× DPR 换算物理坐标，均匀 DPI 精确）。
    // 麒麟部分 WM 不给放映窗口设置 _NET_WM_STATE，此几何回退是唯一路径，
    // 原 100% 覆盖判定在任务栏残留/多屏下永久漏判。
    const auto coverageOk = [](const QRect& screen, const QRect& r) {
        const QRect inter = r.intersected(screen);
        const qreal total = qreal(screen.width()) * qreal(screen.height());
        return total > 0.0
            && qreal(inter.width()) * qreal(inter.height()) / total >= 0.95;
    };

    const QRect root(0, 0, int(m_screen->width_in_pixels),
                     int(m_screen->height_in_pixels));
    if (coverageOk(root, rect))
        return true;

    const QList<QScreen*> screens = QGuiApplication::screens();
    for (const QScreen* s : screens) {
        if (!s)
            continue;
        const qreal dpr = s->devicePixelRatio();
        const QRect geo = s->geometry();
        const QRect phys(qRound(geo.x() * dpr), qRound(geo.y() * dpr),
                         qRound(geo.width() * dpr), qRound(geo.height() * dpr));
        if (coverageOk(phys, rect))
            return true;
    }
    return false;
}

QRect XcbTrackerImpl::queryClientRect(quint32 windowId, bool* ok)
{
    if (ok)
        *ok = false;
    if (!m_conn || !m_screen || windowId == 0)
        return QRect();

    // 窗口自身尺寸（不含边框）
    const xcb_get_geometry_cookie_t gck =
        xcb_get_geometry_unchecked(m_conn, xcb_drawable_t(windowId));
    xcb_get_geometry_reply_t* g = xcb_get_geometry_reply(m_conn, gck, nullptr);
    if (!g)
        return QRect();
    const uint16_t w = g->width;
    const uint16_t h = g->height;
    std::free(g);
    if (w == 0 || h == 0)
        return QRect();

    // 映射到根坐标
    const xcb_translate_coordinates_cookie_t tck =
        xcb_translate_coordinates_unchecked(m_conn, xcb_window_t(windowId),
                                            m_screen->root, 0, 0);
    xcb_translate_coordinates_reply_t* t = xcb_translate_coordinates_reply(m_conn, tck, nullptr);
    if (!t)
        return QRect();
    const int rootX = t->dst_x;
    const int rootY = t->dst_y;
    std::free(t);

    QRect rect(rootX, rootY, int(w), int(h));

    // 说明：xcb_get_geometry 返回的已是客户区（不含 WM 边框），
    // translate_coordinates 给出的也是客户区左上角，故无需按
    // _NET_FRAME_EXTENTS 修正 —— 叠加层天然不覆盖标题栏/任务栏。

    if (rect.width() <= 0 || rect.height() <= 0)
        return QRect();
    if (ok)
        *ok = true;
    return rect;
}

void XcbTrackerImpl::refreshGeometry()
{
    if (!m_conn || m_wpsWindow == 0)
        return;
    bool ok = false;
    const QRect rect = queryClientRect(m_wpsWindow, &ok);
    if (!ok) {
        // 几何查询失败：多为瞬时错误，但也可能是窗口已销毁而 DestroyNotify
        // 丢失（SelectInput 晚于销毁或错误被吞）。连续失败达到阈值时按窗口
        // 丢失处理，避免永久卡在"已锁定"态、不再扫描新窗口。
        ++m_geomFailCount;
        if (m_geomFailCount >= kGeomFailMax)
            loseWindow("几何查询连续失败");
        return;
    }
    m_geomFailCount = 0; // 查询成功：清零连续失败计数
    // 对外发射统一用 Qt 逻辑坐标（HiDPI 下 XCB 几何为物理像素）
    const QRect logical = physToLogical(rect);
    if (logical == m_lastClientRect)
        return;
    m_lastClientRect = logical;
    LP_DEBUG("WIN", "放映客户区变化: %d,%d %dx%d",
             logical.x(), logical.y(), logical.width(), logical.height());
    emit clientGeometryChanged(logical);
}

} // namespace lp
