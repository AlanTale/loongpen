#pragma once
// ============================================================================
// WpsMonitorImpl.h —— WPS 状态同步实现（Task2）
//
// 实现 lp::WpsMonitor 对外契约（类名/信号名与 Contracts.h 完全一致，
// 不新增对外信号）。
//
// 放映判定（**唯一来源：WPS 加载项桥**）
//   进入放映 = 加载项报告放映中：SlideShowBegin 事件，或任意事件的 show=1（即时）；
//   退出放映 = SlideShowEnd 事件（官方退场事实，即时生效），
//              或 show=0 **持续** kExitConfirmMs 无任何放映证据（确认窗口，见下），
//              抑或加载项心跳中断超过 kAddonExitMs
//              （WPS 崩溃/被强杀时不发 end，超时兜底防止 UI 永久残留）。
//
//   退场确认窗口（抖动抑制）：show=0 不再单条即时拆 UI，而是先登记"待确认退场"，
//   窗口内任何放映证据（begin / show=1 / 翻页）都会撤销它。原因：退出放映会立刻
//   销毁叠加层/双侧边栏并清空笔迹，而加载项的 show 判定在部分现场会交替（同机
//   多个 WPS 文档由不同加载项实例各按自己的 ActivePresentation 交替上报、退场
//   瞬间放映窗口半销毁导致探针抖动等）。不加窗口时判定抖动会被直接放大成
//   "侧边栏闪现一下就自动消失"的无限循环，且抖动源活在 WPS 进程/会话里，重启
//   本进程无效、重启整机才暂时消失（现场缺陷形态）。
//   加载项未给出判定（未安装 / show 恒为 -1）时一律视为未放映 —— 不弹 UI。
//   本版**不再**用 XCB 窗口特征（WM 声明 FULLSCREEN / 几何覆盖 ≥95%）或
//   D-Bus 状态属性作为放映判据：窗口特征在原理上区分不了"编辑窗口铺满整屏"
//   与"真放映"，D-Bus 状态属性各版本不稳定，二者正是误判/漏判的来源。
//
// XCB 的剩余职责：**只供几何**。XcbPoller 仍按放映窗口特征查找窗口，但结果
//   只用于取客户区矩形与窗口 id（叠加层/侧边栏贴合、XTEST 翻页兜底），
//   不参与放映状态判定。
//
// D-Bus 的剩余职责：页码兜底 + 翻页/结束放映指令。每 300ms 查询页码属性
//   （不再查询状态属性），方法调用按候选表逐个尝试；失败自动降级轮询。
//
// 页码：本类不推算页码。真页码来源（加载项桥 / D-Bus 属性）统一汇入
// PageTracker，由它判定"是否真的翻页"并对外发布；navigate() 只发指令。
// 应急：LOONGPEN_LEGACY_PAGE_INFER=1 时，仅当两个权威来源都不可用才按翻页
// 意图回灌推算页（来源标记 legacy-infer，默认关闭）。
//
// 线程安全：全部逻辑运行在主线程（QTimer 驱动），xcb/D-Bus 均为主线程低频调用。
// ============================================================================

#include <QObject>
#include <QRect>
#include <QTimer>
#include <QVariant>
#include <QDBusMessage>

#include "common/Contracts.h"
#include "wps/WpsBridge.h"   // BridgeEvent（放映判定的唯一输入类型）

namespace lp {

class WpsDBusClient;
class XcbPoller;
class PageTracker;

class WpsMonitorImpl : public WpsMonitor {
    Q_OBJECT
public:
    // poller ：可选的外部 XCB 轮询数据源；为空时内部自建并在析构时释放。
    //          注意：它只提供几何/窗口 id，不参与放映判定。
    // tracker：页码判定模块；为空时退化为"无页码来源"（不切页码）。
    // 需在主线程构造（QTimer/DBus 要求）。
    explicit WpsMonitorImpl(XcbPoller* poller = nullptr,
                            PageTracker* tracker = nullptr,
                            QObject* parent = nullptr);
    ~WpsMonitorImpl() override;

    // ---- lp::WpsMonitor 契约 ----
    void start() override;
    SlideState state() const override { return m_state; }
    int currentPage() const override;                 // 取 PageTracker 已确认页码
    int totalPages() const override;                  // 取 PageTracker 已确认总页数
    bool gotoNextPage() override;                     // D-Bus → 降级 XTEST PageDown
    bool gotoPrevPage() override;                     // D-Bus → 降级 XTEST PageUp
    bool stopSlideshow() override;                    // D-Bus → 降级 XTEST Esc

public slots:
    // 加载项桥事件入口：本类放映判定的**唯一**输入（语义见 WpsBridge.h）。
    // 公开以便 AppController 以函数指针语法连接；仅主线程调用。
    void onBridgeEvent(const lp::BridgeEvent& ev);

public:
    // 几何轮询开关（主线程）：XcbTracker 锁定放映窗口后由装配层调用
    // setGeometryPollingEnabled(false)，避免两套 X 窗口查询在 GUI 线程重复执行；
    // Tracker 丢失窗口（win=0）时恢复 true，保证几何不中断。
    void setGeometryPollingEnabled(bool on) { m_geometryPollingEnabled = on; }
    // Tracker 锁定的放映窗口 id：轮询被停用后，XTEST 兜底翻页仍需该 id
    // 作为注入目标（否则只能依赖当前焦点窗口）。
    void setTrackedWindowId(quint32 win) { if (win != 0) m_windowId = win; }

private slots:
    void onTick();                                    // 主节拍（定时器驱动，主线程）
    void onDBusQueryFinished(int tag, bool ok, const QVariant& value);
    void onDBusServiceLost();                         // WPS 服务注销 → 降级
    void onDBusPageMessage(const QDBusMessage& msg);  // D-Bus 页码信号（任意签名）

private:
    enum class Mode { Unprobed, DBus, Polling };

    // 内部辅助（均为主线程调用）
    void onTickDBus();
    void onTickPolling();
    void pollGeometry();              // 只取放映窗口几何/窗口 id，不改状态
    void checkAddonStale();           // 加载项心跳中断超时 → 判定退场
    void requestExit(const char* source);      // show=0：登记待确认退场（抖动抑制）
    void confirmPendingExit(const char* source); // 确认窗口到期且无放映证据 → 真退场
    void enterFullscreen(bool on, const char* source);
    bool navigate(int dir);              // dir: +1 下一页 / -1 上一页
    void requestPageRefresh();           // 立即发起页码属性查询（记录发起时刻）
    bool legacyPageInferEnabled() const; // LOONGPEN_LEGACY_PAGE_INFER=1（应急）
    void degradeToPolling(const char* reason);
    bool maybeRetryDBus();               // 轮询模式下 ≥10s 节流回切 D-Bus
    void switchToDBusMode();
    void updateTimerInterval();

    Mode m_mode = Mode::Unprobed;
    SlideState m_state = SlideState::Idle;
    WpsDBusClient* m_dbus = nullptr;     // 本对象子对象（构造于主线程）
    XcbPoller* m_poller = nullptr;       // 外部注入或内部自建（仅几何）
    PageTracker* m_pageTracker = nullptr; // 页码判定模块（外部注入，不持有所有权）
    bool m_pollerOwned = false;          // 内部自建时析构负责释放
    QTimer m_timer;                      // 唯一节拍源（主线程）
    bool m_started = false;

    qint64 m_lastDBusAttemptMs = 0;      // 最近一次 D-Bus 探测尝试（≥10s 节流）
    qint64 m_lastDBusSuccessMs = 0;      // 最近一次 D-Bus 成功交互（≥5s 判失效）

    // D-Bus 真页码：只在**值发生变化**时打日志（避免每 300ms 节拍刷屏），
    // 页码本身一律交给 PageTracker 判定与发布。
    int m_lastDBusPageLogged = -1;
    // 应急推算页（仅 LOONGPEN_LEGACY_PAGE_INFER=1 且无权威来源时使用）
    int m_legacyPage = 0;

    // 页码新鲜度：属性查询是异步的（≤300ms），回包可能晚于更新的信号到达。
    // 记录"查询发起时刻"与"最近一次采纳时刻"，晚到的陈旧回包据此丢弃，
    // 避免旧值覆盖新值导致页码抖动/笔迹落错页。
    qint64 m_pageQueryIssuedMs = 0;
    qint64 m_lastPageUpdateMs = 0;

    // 放映窗口几何（仅供叠加层贴合/XTEST；**不是**放映判据）
    QRect m_clientRect;                  // 放映客户区（根窗口坐标）
    quint32 m_windowId = 0;              // 放映窗口 id（0=未知）
    bool m_geometryPollingEnabled = true; // 由装配层按 XcbTracker 锁定状态切换

    // ---- 加载项在线凭据（放映判定的唯一来源）----
    // 任何桥事件都会刷新它；放映中超过 kAddonExitMs 无事件即判退场。
    qint64 m_addonLastMs = 0;
    // 待确认退场的起始时刻（0 = 无待确认退场）。show=0 到达时登记，
    // 窗口内出现放映证据即清零；到期由节拍统一确认退场（见 requestExit）。
    qint64 m_exitPendingMs = 0;
};

} // namespace lp
