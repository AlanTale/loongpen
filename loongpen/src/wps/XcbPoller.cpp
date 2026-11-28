// ============================================================================
// XcbPoller.cpp —— XCB 轮询数据源（Task2 内部组件）
//
// 实现要点：
//   1. 自持 xcb_connection_t（xcb_connect），连接断开自动重连，节流 ≥2s。
//   2. 遍历根窗口树（xcb_query_tree 递归，限深 12 层），按 WM_CLASS 含
//      "wps"（大小写不敏感）筛选候选窗口。
//   3. 全屏判定：_NET_WM_STATE 原子列表含 _NET_WM_STATE_FULLSCREEN，
//      且客户区与根屏幕交集面积 ≥95%。
//   4. 客户区几何：xcb_get_geometry + xcb_translate_coordinates 换算到根
//      坐标（返回的即客户区几何，天然排除 WM 边框/标题栏）。
//   5. 原子获取用 xcb_intern_atom 手工封装并缓存（不依赖 xcb-ewmh）。
//   6. 仅主线程调用（由 WpsMonitorImpl 定时器驱动，低频）。
// ============================================================================

#include "wps/XcbPoller.h"

#include "common/DebugLog.h"

#include <QDateTime>

#ifdef LOONGPEN_NO_XCB

// ---------------------------------------------------------------------------
// 空 xcb 实现：构建环境缺少 xcb 包时，poll 恒返回空结果
// （上层 WpsMonitorImpl 退化为纯 D-Bus 状态驱动）
// ---------------------------------------------------------------------------

namespace lp {

XcbPoller::XcbPoller(QObject* parent) : QObject(parent) {}

XcbPoller::~XcbPoller() = default;

XcbPoller::PollResult XcbPoller::poll()
{
    // 空实现标记 valid=true（结果可信但恒为空）：
    // 上层 WpsMonitorImpl 依赖 valid 判定跳过不可信轮询，
    // 若置 false 会连带切断纯 D-Bus 状态驱动路径
    PollResult r;
    r.valid = true;
    return r;
}

bool XcbPoller::connected() const
{
    return false;
}

} // namespace lp

#else // LOONGPEN_NO_XCB

#include <cstdlib>
#include <QByteArray>
#include <QGuiApplication>
#include <QList>
#include <QScreen>

namespace lp {

namespace {
constexpr int kMaxTreeDepth = 12;              // 窗口树最大递归深度
constexpr qint64 kReconnectThrottleMs = 2000;  // 重连节流 ≥2s
constexpr qreal kMinCoverage = 0.95;           // 客户区覆盖屏幕最低比例
constexpr quint32 kDecorMinPx = 8;             // "有 WM 装饰"的最小边厚（见 decorated）

// 物理像素 → Qt 逻辑像素：XCB 返回的几何为物理像素，而 Qt 在 DPR≠1 时
// QWidget/事件坐标均为逻辑像素。判定阶段保持物理（coversScreen 等），
// 仅对外输出前经此换算，避免叠加层/笔迹/穿透在 HiDPI 屏上错位。
// 取客户区中心所在屏的 DPR；屏查询失败时按 1.0 保守处理。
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
} // namespace

XcbPoller::XcbPoller(QObject* parent) : QObject(parent) {}

XcbPoller::~XcbPoller()
{
    closeConnection();
}

bool XcbPoller::connected() const
{
    return m_conn != nullptr && xcb_connection_has_error(m_conn) == 0;
}

XcbPoller::PollResult XcbPoller::poll()
{
    PollResult r;
    if (!ensureConnection())
        return r;                  // valid=false：连接不可用

    // 稳态快路径：上次命中的全屏窗口仍有效时直接返回，
    // 免去每轮对根窗口树的全量同步往返（窗口较多时开销显著）
    if (m_lastFullscreenWin != 0) {
        FullscreenEvidence ev = FullscreenEvidence::None;
        if (classContainsWps(m_lastFullscreenWin)
            && isFullscreen(m_lastFullscreenWin, &ev)) {
            QRect geo;
            if (clientGeometry(m_lastFullscreenWin, &geo) && coversScreen(geo)) {
                r.valid = true;
                r.hasFullscreenWps = r.hasWpsWindow = true;
                r.windowId = m_lastFullscreenWin;
                r.clientRect = physToLogical(geo);
                r.evidence = ev;
                return r;
            }
        }
        m_lastFullscreenWin = 0;   // 缓存失效：回落到全树扫描
    }

    walkTree(m_root, 0, &r);
    // 轮询中途连接失效（X 会话断开等）时后续 reply 全为 NULL，空结果
    // 会被误当作"确认无全屏窗口"，必须置 valid=false 交由上层保持现状
    r.valid = (xcb_connection_has_error(m_conn) == 0);
    if (r.valid && r.hasFullscreenWps) {
        m_lastFullscreenWin = r.windowId;
        r.clientRect = physToLogical(r.clientRect);
    }
    return r;
}

// ---------------------------------------------------------------------------
// 连接管理
// ---------------------------------------------------------------------------

bool XcbPoller::ensureConnection()
{
    if (connected())
        return true;
    closeConnection();

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_lastReconnectMs != 0 && now - m_lastReconnectMs < kReconnectThrottleMs)
        return false;  // 重连节流 ≥2s
    m_lastReconnectMs = now;

    m_conn = xcb_connect(nullptr, nullptr);
    if (!m_conn || xcb_connection_has_error(m_conn) != 0) {
        LP_DEBUG("WIN", "xcb connect failed");
        closeConnection();
        return false;
    }
    xcb_screen_t* scr = xcb_setup_roots_iterator(xcb_get_setup(m_conn)).data;
    if (!scr) {
        closeConnection();
        return false;
    }
    m_root = scr->root;
    m_rootW = static_cast<int>(scr->width_in_pixels);
    m_rootH = static_cast<int>(scr->height_in_pixels);
    m_atomCache.clear();
    LP_DEBUG("WIN", "xcb connected, root %dx%d", m_rootW, m_rootH);
    return true;
}

void XcbPoller::closeConnection()
{
    if (m_conn) {
        xcb_disconnect(m_conn);
        m_conn = nullptr;
    }
    m_root = 0;
    m_rootW = 0;
    m_rootH = 0;
    m_lastFullscreenWin = 0;
}

// ---------------------------------------------------------------------------
// 原子获取（xcb_intern_atom 手工封装 + 缓存）
// ---------------------------------------------------------------------------

xcb_atom_t XcbPoller::internAtom(const QByteArray& name)
{
    if (name.isEmpty() || !m_conn)
        return XCB_ATOM_NONE;
    const auto it = m_atomCache.constFind(name);
    if (it != m_atomCache.constEnd())
        return it.value();

    xcb_intern_atom_cookie_t ck = xcb_intern_atom(
        m_conn, 1, static_cast<uint16_t>(name.size()), name.constData());
    xcb_intern_atom_reply_t* rp = xcb_intern_atom_reply(m_conn, ck, nullptr);
    xcb_atom_t atom = XCB_ATOM_NONE;
    if (rp) {
        atom = rp->atom;
        free(rp);
    }
    m_atomCache.insert(name, atom);
    return atom;
}

// ---------------------------------------------------------------------------
// 窗口属性读取（type 传 XCB_ATOM_ANY 时按 format 自行校验）
// ---------------------------------------------------------------------------

bool XcbPoller::readProperty(xcb_window_t win, xcb_atom_t prop, xcb_atom_t type,
                             quint32 longLen, int* format, QByteArray* data)
{
    data->clear();
    if (format)
        *format = 0;
    if (prop == XCB_ATOM_NONE || !m_conn)
        return false;

    xcb_get_property_cookie_t ck =
        xcb_get_property(m_conn, 0, win, prop, type, 0, longLen);
    xcb_get_property_reply_t* rp = xcb_get_property_reply(m_conn, ck, nullptr);
    if (!rp)
        return false;
    if (rp->type == XCB_ATOM_NONE
        || (type != XCB_ATOM_ANY && rp->type != type)) {
        free(rp);
        return false;
    }
    const int len = xcb_get_property_value_length(rp);
    *data = QByteArray(static_cast<const char*>(xcb_get_property_value(rp)),
                       len);
    if (format)
        *format = rp->format;
    free(rp);
    return true;
}

// ---------------------------------------------------------------------------
// WM_CLASS 是否为 WPS 组件（大小写不敏感；实例名与类名都检查）。
// WPS 各组件 WM_CLASS 变体：文字="wps"，演示="wpp"，新版统一入口
// "wpsoffice"，部分版本带 "kingsoft"。只匹配 "wps" 会漏掉演示（wpp）
// 窗口——麒麟/UOS 上放映不弹侧边栏即源于此。
bool XcbPoller::classContainsWps(xcb_window_t win)
{
    const xcb_atom_t wmClass = internAtom("WM_CLASS");
    int fmt = 0;
    QByteArray data;
    if (!readProperty(win, wmClass, XCB_ATOM_ANY, 256, &fmt, &data) || fmt != 8)
        return false;

    // WM_CLASS 内容："实例名\0类名\0"；直接对原始字节做小写包含匹配，
    // 避免 fromLocal8Bit 在非 UTF-8 locale 下转码失败导致漏判
    static const char* kTokens[] = { "wps", "wpp", "kingsoft" };
    const QList<QByteArray> parts = data.split('\0');
    for (const QByteArray& p : parts) {
        const QByteArray lower = p.toLower();
        for (const char* t : kTokens) {
            if (lower.contains(t))
                return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// _NET_WM_STATE 是否含 _NET_WM_STATE_FULLSCREEN
//
// 判据优先级（与 XcbTrackerImpl::hasFullscreenState 必须保持一致，否则两源
// 会漂移：tracker 锁定了编辑态窗口而 poller 不认）：
//   1) 属性可读 → 以属性为准。含 FULLSCREEN 即全屏；不含则直接判非全屏 ——
//      若继续落入几何回退，最大化编辑窗口（客户区覆盖 root ≥95%，任务栏较矮
//      或已隐藏时）会被误判为放映中。
//   2) 属性缺失/不可读 → 几何回退：覆盖 ≥95% **且** 无 WM 装饰。
//      装饰判据取"至少一条边 ≥8px"（见 decorated）：编辑态窗口必有十几像素
//      以上的标题栏/边框，而全屏窗口即使有残留边框也只有 1~2px。阈值刻意
//      偏向"不误伤真放映"——伪装成放映的编辑窗口会被拦下，而真放映即使带
//      细边框也能通过；帧边距完全读不到时不做任何限制。
// ---------------------------------------------------------------------------

namespace {
// 仅用于调试日志：剥离构建下无调用点，[[maybe_unused]] 消除 -Wunused-function
[[maybe_unused]] const char* evidenceName(lp::XcbPoller::FullscreenEvidence e)
{
    switch (e) {
    case lp::XcbPoller::FullscreenEvidence::Property: return "WM声明";
    case lp::XcbPoller::FullscreenEvidence::Geometry: return "几何回退";
    default:                                          return "无";
    }
}
} // namespace

bool XcbPoller::decorated(xcb_window_t win)
{
    // 仅当能读到 _NET_FRAME_EXTENTS 且**至少一条边 ≥ kDecorMinPx** 时判为
    // "有装饰"；属性缺失/不可读/类型不符一律返回 false（不额外限制）。
    // 不用 != 0：全屏窗口常残留 1~2px 细边框（用 !=0 会把真放映误否 = 漏判），
    // 而编辑态窗口的标题栏/边框是十几到几十像素量级（openbox 实测 1,1,20,5）。
    const xcb_atom_t extents = internAtom("_NET_FRAME_EXTENTS");
    if (extents == XCB_ATOM_NONE)
        return false;
    int fmt = 0;
    QByteArray data;
    // 类型传 XCB_ATOM_ANY：部分 WM 以 CARDINAL 之外的等价类型写入
    if (!readProperty(win, extents, XCB_ATOM_ANY, 4, &fmt, &data) || fmt != 32)
        return false;
    if (data.size() < 4 * int(sizeof(quint32)))
        return false;
    const quint32* v = reinterpret_cast<const quint32*>(data.constData());
    return qMax(qMax(v[0], v[1]), qMax(v[2], v[3])) >= kDecorMinPx;
}

bool XcbPoller::isFullscreen(xcb_window_t win, FullscreenEvidence* evidence)
{
    if (evidence)
        *evidence = FullscreenEvidence::None;

    const xcb_atom_t netState = internAtom("_NET_WM_STATE");
    const xcb_atom_t fullscreen = internAtom("_NET_WM_STATE_FULLSCREEN");
    if (netState != XCB_ATOM_NONE && fullscreen != XCB_ATOM_NONE) {
        int fmt = 0;
        QByteArray data;
        if (readProperty(win, netState, XCB_ATOM_ATOM, 64, &fmt, &data)
            && fmt == 32) {
            const xcb_atom_t* atoms =
                reinterpret_cast<const xcb_atom_t*>(data.constData());
            const int count =
                data.size() / static_cast<int>(sizeof(xcb_atom_t));
            for (int i = 0; i < count; ++i) {
                if (atoms[i] == fullscreen) {
                    if (evidence)
                        *evidence = FullscreenEvidence::Property;
                    return true;
                }
            }
            return false;
        }
    }
    // 几何回退（仅属性缺失/不可读时）：覆盖 ≥95% 且无 WM 装饰
    QRect geo;
    if (!clientGeometry(win, &geo) || !coversScreen(geo))
        return false;
    if (decorated(win)) {
        // 诊断日志按窗口去重：编辑窗口铺满整屏时本分支每轮都会命中，
        // 若不去重会以轮询频率刷屏（500ms/200ms 两源合计约 7 行/秒）
        if (m_decorRejectLoggedWin != static_cast<quint32>(win)) {
            m_decorRejectLoggedWin = static_cast<quint32>(win);
            LP_DEBUG("WIN", "几何回退命中但窗口有 WM 装饰（编辑态铺满屏）：0x%x",
                     static_cast<unsigned>(win));
        }
        return false;
    }
    if (evidence)
        *evidence = FullscreenEvidence::Geometry;
    return true;
}

// ---------------------------------------------------------------------------
// 客户区几何（根窗口坐标）
// ---------------------------------------------------------------------------

bool XcbPoller::clientGeometry(xcb_window_t win, QRect* out)
{
    if (!m_conn)
        return false;

    // xcb_get_geometry 返回的即窗口自身（客户区）尺寸，不含 WM 边框
    xcb_get_geometry_cookie_t gk = xcb_get_geometry(m_conn, win);
    xcb_get_geometry_reply_t* gr = xcb_get_geometry_reply(m_conn, gk, nullptr);
    if (!gr)
        return false;
    quint16 w = gr->width;
    quint16 h = gr->height;
    free(gr);

    // 换算到根窗口坐标（客户区左上角，已排除 WM 边框/标题栏）
    xcb_translate_coordinates_cookie_t tk =
        xcb_translate_coordinates(m_conn, win, m_root, 0, 0);
    xcb_translate_coordinates_reply_t* tr =
        xcb_translate_coordinates_reply(m_conn, tk, nullptr);
    if (!tr)
        return false;
    int x = tr->dst_x;
    int y = tr->dst_y;
    free(tr);

    // 说明：_NET_FRAME_EXTENTS 描述的是 WM 边框"包围"客户区的宽度，
    // 而 get_geometry+translate 得到的已是客户区几何，无需再做边框修正。

    *out = QRect(x, y, static_cast<int>(w), static_cast<int>(h));
    return true;
}

// ---------------------------------------------------------------------------
// 客户区是否覆盖屏幕 ≥95%
// ---------------------------------------------------------------------------

bool XcbPoller::coversScreen(const QRect& r) const
{
    if (m_rootW <= 0 || m_rootH <= 0)
        return false;

    const auto coverageOk = [](const QRect& screen, const QRect& rect) {
        const QRect inter = rect.intersected(screen);
        const qreal total = qreal(screen.width()) * qreal(screen.height());
        return total > 0.0
            && qreal(inter.width()) * qreal(inter.height()) / total >= kMinCoverage;
    };

    // 单屏：客户区覆盖根屏幕即可
    const QRect root(0, 0, m_rootW, m_rootH);
    if (coverageOk(root, r))
        return true;

    // 多屏：root 是所有屏幕的并集，单屏放映窗口仅占并集的一部分
    //（双屏约 50%），按 root 覆盖率会永久漏判。改为"覆盖任一物理屏幕
    // ≥95%"。QScreen::geometry 为逻辑坐标，× DPR 换算到物理坐标匹配
    //（均匀 DPI 下精确，混合 DPI 为近似）。
    const QList<QScreen*> screens = QGuiApplication::screens();
    for (const QScreen* s : screens) {
        if (!s)
            continue;
        const qreal dpr = s->devicePixelRatio();
        const QRect geo = s->geometry();
        const QRect phys(qRound(geo.x() * dpr), qRound(geo.y() * dpr),
                         qRound(geo.width() * dpr), qRound(geo.height() * dpr));
        if (coverageOk(phys, r))
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// 窗口树递归遍历
// ---------------------------------------------------------------------------

void XcbPoller::walkTree(xcb_window_t win, int depth, PollResult* out)
{
    if (depth > kMaxTreeDepth || out->hasFullscreenWps)
        return;

    xcb_query_tree_cookie_t ck = xcb_query_tree(m_conn, win);
    xcb_query_tree_reply_t* tr = xcb_query_tree_reply(m_conn, ck, nullptr);
    if (!tr)
        return;
    const int n = xcb_query_tree_children_length(tr);
    const xcb_window_t* kids = xcb_query_tree_children(tr);

    // 先按栈顶→栈底顺序评估直接子窗口（children 顺序为自底向上）
    for (int i = n - 1; i >= 0 && !out->hasFullscreenWps; --i) {
        const xcb_window_t c = kids[i];
        if (!classContainsWps(c))
            continue;
        out->hasWpsWindow = true;
        FullscreenEvidence ev = FullscreenEvidence::None;
        if (isFullscreen(c, &ev)) {
            QRect geo;
            if (clientGeometry(c, &geo) && coversScreen(geo)) {
                out->hasFullscreenWps = true;
                out->windowId = static_cast<quint32>(c);
                out->clientRect = geo;
                out->evidence = ev;
                LP_DEBUG("WIN", "fullscreen wps win=0x%u rect=%dx%d+%d+%d 判据=%s",
                         static_cast<unsigned>(out->windowId),
                         geo.width(), geo.height(), geo.x(), geo.y(),
                         evidenceName(ev));
            }
        }
    }
    // 再递归子树（WPS 窗口可能嵌套在非 WPS 容器内）
    for (int i = n - 1; i >= 0 && !out->hasFullscreenWps; --i)
        walkTree(kids[i], depth + 1, out);

    free(tr);
}

} // namespace lp

#endif // LOONGPEN_NO_XCB
