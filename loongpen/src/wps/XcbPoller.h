#pragma once
// ============================================================================
// XcbPoller.h —— XCB 轮询数据源（Task2 内部组件，非对外契约）
//
// 职责：自持 xcb 连接，遍历根窗口树查找 WPS 放映窗口，输出客户区几何。
//   **注意（放映判定策略）：本组件只提供几何，不参与放映状态判定。**
//   放映状态唯一来源是 WPS 加载项桥（见 src/wps/WpsMonitorImpl.h）；
//   这里的"全屏窗口特征"仅用于定位要贴合的窗口，编辑态铺满整屏的窗口
//   即便被命中，也不会导致 UI 弹出。
//   - 窗口发现：WM_CLASS 含 "wps"/"wpp"/"kingsoft"（大小写不敏感）
//     + _NET_WM_STATE_FULLSCREEN + 客户区覆盖屏幕面积 ≥95%。
//   - 原子获取用 xcb_intern_atom 手工封装（不依赖 xcb-ewmh）。
//   - 连接断开自动重连（节流 ≥2s）。
//   - 仅主线程使用（由 WpsMonitorImpl 定时器驱动，500ms/150ms 低频轮询）。
//
// 构建期若无 xcb 依赖（LOONGPEN_NO_XCB），编译为空实现：poll() 恒返回空结果。
// ============================================================================

#include <QObject>
#include <QRect>
#include <QtGlobal>

#ifndef LOONGPEN_NO_XCB
#include <QByteArray>
#include <QHash>
#include <xcb/xcb.h>
#endif

namespace lp {

class XcbPoller : public QObject {
public:
    // 全屏判定的证据来源（诊断埋点：日志里区分"WM 声明"与"几何回退"）。
    // 排查"编辑窗口铺满整屏被当成放映"这类误判时，来源是第一现场信息。
    enum class FullscreenEvidence {
        None = 0,
        Property,   // _NET_WM_STATE 可读且含 _NET_WM_STATE_FULLSCREEN
        Geometry,   // 属性不可读时的几何回退（覆盖 ≥95% 且无 WM 装饰）
    };

    // 单次轮询结果
    struct PollResult {
        bool valid = false;             // 本次轮询可信（连接可用且未中途失效）
        bool hasFullscreenWps = false;  // 存在满足全屏判定的 WPS 放映窗口
        bool hasWpsWindow = false;      // 存在任意 WPS 窗口（诊断用；放映状态由
                                        // 加载项判定，本字段不参与任何状态迁移）
        QRect clientRect;               // 全屏窗口客户区（根窗口坐标）
        quint32 windowId = 0;           // 全屏窗口 id（xcb_window_t 本质为 quint32）
        FullscreenEvidence evidence = FullscreenEvidence::None;  // 命中的判据来源
    };

    explicit XcbPoller(QObject* parent = nullptr);
    ~XcbPoller() override;

    // 执行一次轮询（同步 xcb 调用；连接不可用时返回 valid=false 的结果，
    // 调用方应跳过状态迁移，避免把"连接不可用"误判为"没有全屏窗口"）
    PollResult poll();

    // xcb 连接是否可用
    bool connected() const;

private:
#ifndef LOONGPEN_NO_XCB
    bool ensureConnection();
    void closeConnection();
    xcb_atom_t internAtom(const QByteArray& name);
    bool readProperty(xcb_window_t win, xcb_atom_t prop, xcb_atom_t type,
                      quint32 longLen, int* format, QByteArray* data);
    bool classContainsWps(xcb_window_t win);
    bool isFullscreen(xcb_window_t win, FullscreenEvidence* evidence);
    bool decorated(xcb_window_t win);
    bool clientGeometry(xcb_window_t win, QRect* out);
    bool coversScreen(const QRect& r) const;
    void walkTree(xcb_window_t win, int depth, PollResult* out);

    xcb_connection_t* m_conn = nullptr;         // xcb 连接（自持）
    xcb_window_t m_root = 0;                    // 根窗口
    int m_rootW = 0;                            // 根屏幕宽
    int m_rootH = 0;                            // 根屏幕高
    quint32 m_lastFullscreenWin = 0;            // 上次命中的全屏窗口（稳态快路径，0=无）
    quint32 m_decorRejectLoggedWin = 0;         // 已打过"装饰否决"日志的窗口（防每轮刷屏）
    qint64 m_lastReconnectMs = 0;               // 最近重连尝试时刻（≥2s 节流）
    QHash<QByteArray, xcb_atom_t> m_atomCache;  // 原子名缓存
#endif
};

} // namespace lp
