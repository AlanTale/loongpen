// ============================================================================
// WpsMonitorImpl.cpp —— WPS 状态同步实现（Task2）
//
// 设计要点：
//   1. 全部逻辑运行在主线程（QTimer 节拍驱动；xcb/D-Bus 均为主线程低频调用）。
//   2. 放映判定**只认 WPS 加载项桥**（begin/end/show，见头文件"放映判定"）。
//      XCB 只供几何、D-Bus 只供页码兜底与翻页/退出指令，二者都不参与状态判定。
//   3. 模式：D-Bus 可用 → DBus 模式（300ms 节拍，只查页码属性）；
//      不可用/运行期失效 → 轮询模式（空闲 500ms / 放映期 150ms 自适应），
//      轮询模式下 ≥10s 节流回切 D-Bus。
//   4. 页码：本类不再自行推算。真页码来源（WPS 加载项桥 / D-Bus 属性）
//      统一汇入 PageTracker，由它判定"是否真的翻页"并对外发布；navigate()
//      只负责发出翻页指令，绝不改页码。
//   5. 全部 D-Bus 调用 300ms 超时并按错误回包判定失败（Qt6 无 D-Bus 异常
//      机制），WPS 退出不崩溃。
//   6. 退出放映（加载项 end 事件即时；show=0 需持续 kExitConfirmMs 确认；
//      或心跳中断超时）：emit slideshowExited 并复位 Idle、页码归零、清几何。
//      退场确认窗口用于吸收判定抖动，避免"侧边栏闪一下就自动消失"的循环。
// ============================================================================

#include "wps/WpsMonitorImpl.h"

#include "common/DebugLog.h"
#include "dbus/WpsDBusClient.h"
#include "wps/PageTracker.h"
#include "wps/XcbPoller.h"
#include "wps/XtestKeys.h"

#include <QDateTime>

#include <cstdlib>   // std::getenv（应急开关）；不得依赖其它头的传递包含

namespace lp {
namespace {

// 时间常量（毫秒）
constexpr int kProbeTimeoutMs    = 300;   // D-Bus 探测总预算
constexpr int kNavTimeoutMs      = 300;   // 翻页/结束放映调用超时
constexpr int kDBusTickMs        = 300;   // D-Bus 模式节拍
constexpr int kPollIdleMs        = 500;   // 轮询模式空闲节拍
constexpr int kPollFullscreenMs  = 150;   // 轮询模式全屏期节拍
constexpr qint64 kDBusRetryMs    = 10000; // 降级后回切 D-Bus 的最小间隔
constexpr qint64 kDBusStaleMs    = 5000;  // D-Bus 无成功交互判定失效
constexpr int kMaxPageNo = 1000000;       // 页码合法性上限：D-Bus 服务可能被同会话
                                          // 进程抢注伪造，超界值一律丢弃
// 加载项心跳超时：心跳间隔 1s，容忍 10 次丢失（现场实测 Chromium 在窗口非焦点
// 时可能把定时器节流到秒级；阈值过小会在真放映中途误退场并清掉笔迹）。
// 只有"放映中"才计时：WPS 崩溃/被强杀时不会发 end，靠它兜底退场。
constexpr qint64 kAddonExitMs = 10000;

// 退场确认窗口：show=0 必须**持续**这么久、期间没有任何放映证据，才真正退场
// （见 requestExit 的抖动抑制说明）。取值依据：加载项心跳 1s 一条，两台/两个
// 加载项实例交错上报时相邻证据间隔 ≤1s，1.5s 足以吸收这种交替；同时把"旧环境
// 无 end 事件"的真退场延后限制在 1.5s 内（有 end 事件时仍然即时生效）。
constexpr qint64 kExitConfirmMs = 1500;

qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

} // namespace

// ---------------------------------------------------------------------------
// 构造 / 析构
// ---------------------------------------------------------------------------

WpsMonitorImpl::WpsMonitorImpl(XcbPoller* poller, PageTracker* tracker, QObject* parent)
    : WpsMonitor(parent)
    , m_dbus(new WpsDBusClient(this))  // 子对象，随本对象析构
    , m_pageTracker(tracker)           // 外部注入，所有权归 AppController
{
    if (poller) {
        m_poller = poller;        // 外部注入：所有权归调用方
        m_pollerOwned = false;
    } else {
        m_poller = new XcbPoller();  // 内部自建：析构时释放
        m_pollerOwned = true;
    }

    connect(&m_timer, &QTimer::timeout, this, &WpsMonitorImpl::onTick);
    connect(m_dbus, &WpsDBusClient::queryFinished,
            this, &WpsMonitorImpl::onDBusQueryFinished);
    connect(m_dbus, &WpsDBusClient::serviceOwnerLost,
            this, &WpsMonitorImpl::onDBusServiceLost);
}

WpsMonitorImpl::~WpsMonitorImpl()
{
    m_timer.stop();
    if (m_pollerOwned && m_poller) {
        delete m_poller;
        m_poller = nullptr;
    }
}

// ---------------------------------------------------------------------------
// lp::WpsMonitor 契约
// ---------------------------------------------------------------------------

void WpsMonitorImpl::start()
{
    if (m_started)
        return;
    m_started = true;

    // 1. D-Bus 探测（300ms 预算）：成功 → D-Bus 模式；失败/超时 → 轮询模式
    if (m_dbus->probe(kProbeTimeoutMs)) {
        switchToDBusMode();
    } else {
        m_mode = Mode::Polling;
        m_lastDBusAttemptMs = nowMs();  // 首次回切至少 10s 后
        m_timer.setInterval(kPollIdleMs);
        LP_DEBUG("WPS", "start: dbus probe failed -> polling mode");
    }
    m_timer.start();
}

int WpsMonitorImpl::currentPage() const
{
    // 页身份的单一事实来源：PageTracker 已确认的页码（无来源时为 0）
    return m_pageTracker ? m_pageTracker->currentPage() : 0;
}

int WpsMonitorImpl::totalPages() const
{
    // 总页数同样以 PageTracker 为准（来源：加载项桥读 Slides.Count；未知为 0）
    return m_pageTracker ? m_pageTracker->totalPages() : 0;
}

bool WpsMonitorImpl::gotoNextPage()
{
    return navigate(+1);
}

bool WpsMonitorImpl::gotoPrevPage()
{
    return navigate(-1);
}

bool WpsMonitorImpl::stopSlideshow()
{
    bool ok = false;
    if (m_dbus && m_dbus->isValid()) {
        // D-Bus 结束放映方法候选表（ExitSlideshow/EndShow/Close 等），300ms 超时
        ok = m_dbus->callAnyMethod(WpsDBusClient::exitSlideshowMethods(),
                                   QVariantList(), kNavTimeoutMs);
        if (ok) {
            m_lastDBusSuccessMs = nowMs();
            LP_DEBUG("WPS", "stopSlideshow via dbus");
        }
    }
    if (!ok) {
        // 兜底：XTEST 发 Esc（发往放映窗口，避免焦点被其他窗口持有使退出静默失效）
        ok = XtestKeys::escape(m_windowId);
        if (ok)
            LP_DEBUG("WPS", "stopSlideshow via xtest Esc");
    }
    // 放映状态只由加载项判定：此处只发指令，不本地改状态。WPS 真正结束后
    // 加载项会推送 end/show=0，状态机随之下线；若 WPS 未结束（Esc 被忽略），
    // 状态也应保持放映中，而不是先掉线再被下一次心跳拉回来（避免 UI 闪烁）。
    return ok;
}

// ---------------------------------------------------------------------------
// 翻页（D-Bus → XTEST 兜底）
//
// 重构要点：本函数**只发出翻页指令，绝不改变页码**。
//   旧实现发完指令后无条件 `m_inferredPage += dir` 并发射 pageChanged，
//   完全不看 WPS 是否真的翻页 —— 于是"点下一页但 WPS 只是播放页内动画"
//   也会被判成翻页，批注跟着切到空页（现象：当前页批注整片消失）。
//   现在页码一律由 PageTracker 从权威来源（加载项桥 / D-Bus）确认，
//   动画步进不改变真实页码，因此不会触发任何批注状态变更。
// ---------------------------------------------------------------------------

bool WpsMonitorImpl::legacyPageInferEnabled() const
{
    // 现场应急开关：仅用于"加载项与 D-Bus 都不可用"的老旧环境。
    // 默认关闭 —— 开启后动画仍可能被误判为翻页，属于已知取舍。
    static const bool on = []() {
        const char* v = std::getenv("LOONGPEN_LEGACY_PAGE_INFER");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    return on;
}

void WpsMonitorImpl::onBridgeEvent(const lp::BridgeEvent& ev)
{
    // 任何桥事件都是"加载项在线"的凭据（放映中心跳超时判定用）
    m_addonLastMs = nowMs();

    // -----------------------------------------------------------------------
    // 放映判定：只认加载项。
    //   ① 官方事件优先：SlideShowBegin 立即进场；SlideShowEnd 立即退场
    //      （"放映结束"是权威事实，无需再观察）；
    //   ② 其它事件（心跳/翻页/页内动画）只在携带明确 show=1/0 时采用：
    //      show=1 立即进场并撤销待确认退场；
    //      show=0 只**登记**待确认退场，由 kExitConfirmMs 窗口吸收抖动（见 requestExit）；
    //   ③ show=-1（探针未给结论）只刷新新鲜度，沿用既有判定 —— 不能把
    //      "读不到"当成"不在放映"，否则一次探针失败就会误退场清笔迹。
    // -----------------------------------------------------------------------
    if (ev.type == BridgeEventType::SlideshowBegin) {
        m_exitPendingMs = 0;
        if (m_started)
            enterFullscreen(true, "addon-begin");
        return;
    }
    if (ev.type == BridgeEventType::SlideshowEnd) {
        m_exitPendingMs = 0;
        if (m_started)
            enterFullscreen(false, "addon-end");
        return;
    }
    if (ev.showVerdict == 1) {
        m_exitPendingMs = 0;   // 仍在放映的直接证据 → 撤销待确认退场
        if (m_started)
            enterFullscreen(true, "addon-show");
    } else if (ev.showVerdict == 0) {
        requestExit("addon-show");
    }
}

// ---------------------------------------------------------------------------
// 退场确认（抖动抑制）
//
// 现场缺陷：全屏放映后侧边栏"闪现一下就自动消失"并无限循环。
// 根因：放映判定把**每一条**上报的 show 当成立即生效的全局仲裁，退场又立刻
//   销毁叠加层/双侧边栏并清空笔迹。只要加载项侧的判定交替出现（同机多个 WPS
//   文档、各自加载项实例按自己的 ActivePresentation 交替心跳；退场瞬间放映窗口
//   半销毁导致探针抖动；加载项页面重载后的新旧实例并存等），侧边栏就会
//   "建起来 → 拆掉 → 再建起来"地连续闪烁。这类抖动源活在 WPS 进程/会话里，
//   重启本进程无效、重启整机才暂时消失 —— 与现场描述一致。
// 对策：show=0 先登记"待确认退场"，窗口期内任何放映证据都会撤销它；
//   到期仍无证据才真正退场。两条来源交错（间隔 ≤1s）时永远不会退场。
// ---------------------------------------------------------------------------
void WpsMonitorImpl::requestExit([[maybe_unused]] const char* source)
{
    if (!m_started || m_state != SlideState::FullscreenPlaying)
        return;
    if (m_exitPendingMs == 0) {
        m_exitPendingMs = nowMs();
        LP_DEBUG("WPS", "收到退场判定（判据=%s）→ 挂起确认 %lld ms：期内出现放映证据即撤销"
                        "（抑制判定抖动导致的侧边栏闪烁）",
                 source ? source : "?", static_cast<long long>(kExitConfirmMs));
        return;
    }
    confirmPendingExit(source);
}

void WpsMonitorImpl::confirmPendingExit([[maybe_unused]] const char* source)
{
    if (!m_started || m_state != SlideState::FullscreenPlaying || m_exitPendingMs == 0)
        return;
    const qint64 pending = nowMs() - m_exitPendingMs;
    if (pending < kExitConfirmMs)
        return;   // 确认窗口未到期：继续放映，等下一次证据或下一次节拍
    m_exitPendingMs = 0;
    LP_DEBUG("WPS", "退场判定持续 %lld ms 且无放映证据 → 确认退场",
             static_cast<long long>(pending));
    enterFullscreen(false, source);
}

bool WpsMonitorImpl::navigate(int dir)
{
    bool ok = false;
    if (m_dbus && m_dbus->isValid()) {
        const QStringList& methods = (dir > 0)
                                         ? WpsDBusClient::nextPageMethods()
                                         : WpsDBusClient::prevPageMethods();
        ok = m_dbus->callAnyMethod(methods, QVariantList(), kNavTimeoutMs);
        if (ok) {
            m_lastDBusSuccessMs = nowMs();
            LP_DEBUG("PAGE", "navigate %s via dbus",
                     dir > 0 ? "next" : "prev");
        }
    }
    if (!ok) {
        // D-Bus 失败/不可用 → XTEST 兜底（发往放映窗口，规避焦点被其他窗口持有）
        ok = (dir > 0) ? XtestKeys::pageDown(m_windowId)
                       : XtestKeys::pageUp(m_windowId);
        if (ok)
            LP_DEBUG("PAGE", "navigate %s via xtest",
                     dir > 0 ? "next" : "prev");
    }
    if (!ok)
        return false;

    if (m_pageTracker && m_pageTracker->hasAuthoritativeSource()) {
        // 有权威来源：等它确认"真实页码变化"后才切批注。
        // D-Bus 来源时立即复查一次，缩小确认延迟；加载项桥会在下一次
        // 事件（≤300ms）里带上新的 SlideIndex。
        requestPageRefresh();
        LP_DEBUG("PAGE", "翻页指令已发出（%s），等待权威页码确认（来源：%s）",
                 dir > 0 ? "next" : "prev",
                 m_pageTracker->sourceDescription().toUtf8().constData());
        return true;
    }

    // 无任何权威来源
    if (legacyPageInferEnabled()) {
        // 应急路径：按意图推算（下限钳到 0，防止首页"上一页"把页码推成负数
        // 导致该期间笔迹落到页 -1、翻回后整笔不可见）
        m_legacyPage = qMax(0, m_legacyPage + dir);
        LP_DEBUG("PAGE", "无权威页码来源：应急推算 → %d（LOONGPEN_LEGACY_PAGE_INFER=1）",
                 m_legacyPage);
        if (m_pageTracker)
            m_pageTracker->submitAuthoritativePage(m_legacyPage,
                                                   QStringLiteral("legacy-infer"));
    } else {
        // 严格模式（默认）：无法确认就不切换批注页 —— 宁可停住，不乱切页，
        // 避免动画被误判为翻页。日志留痕便于现场定位缺失的页码来源。
        LP_DEBUG("PAGE", "无权威页码来源：翻页指令已发出，但批注页保持不变"
                         "（未确认真实翻页；请检查 WPS 加载项桥或 D-Bus 页码属性）");
    }
    return true;
}

void WpsMonitorImpl::requestPageRefresh()
{
    if (!m_dbus || !m_dbus->isValid())
        return;
    // 只在**确实发出查询**后才推进发起时刻。若上一轮查询仍在途（busy）而本次
    // 被忽略，仍推进时刻会让"陈旧回包"校验失效：上一轮在途的旧回包（其时刻
    // 早于此刻）会被判为新鲜并被采纳，页码回退到旧页、笔迹落到错页。
    if (m_dbus->asyncQueryProperty(WpsDBusClient::TagPage))
        m_pageQueryIssuedMs = nowMs();
}

// ---------------------------------------------------------------------------
// 主节拍
// ---------------------------------------------------------------------------

void WpsMonitorImpl::onTick()
{
    // 心跳中断兜底先判定：几何轮询在弱机/窗口多时可能占用数十毫秒，放在后面
    // 会推迟"WPS 崩溃后自动退场"的时点（回归 S8 曾在高负载下卡在阈值边缘）。
    checkAddonStale();
    // 待确认退场到期判定：退场不再由单条 show=0 即时生效，必须由节拍在确认
    // 窗口到期后统一确认（事件侧只负责登记/撤销，见 requestExit）。
    confirmPendingExit("addon-show-sustained");
    switch (m_mode) {
    case Mode::DBus:
        onTickDBus();
        break;
    case Mode::Polling:
        onTickPolling();
        break;
    case Mode::Unprobed:
        break;  // start() 未调用，定时器不会启动；保险忽略
    }
}

void WpsMonitorImpl::onTickDBus()
{
    // 每 300ms 异步查询**页码**属性（状态属性已不再使用：放映判定只认加载项）
    if (m_dbus->isValid())
        requestPageRefresh();
    // 放映窗口几何（仅供叠加层/侧边栏贴合与 XTEST 定位）
    pollGeometry();

    // D-Bus 持续无成功交互（≥5s）→ 降级 XCB 轮询模式
    if (m_lastDBusSuccessMs != 0
        && nowMs() - m_lastDBusSuccessMs >= kDBusStaleMs) {
        degradeToPolling("dbus stale > 5s");
    }
}

void WpsMonitorImpl::onTickPolling()
{
    maybeRetryDBus();  // ≥10s 节流回切 D-Bus
    pollGeometry();
}

void WpsMonitorImpl::checkAddonStale()
{
    if (m_state != SlideState::FullscreenPlaying || m_addonLastMs == 0)
        return;
    const qint64 silence = nowMs() - m_addonLastMs;
    if (silence <= kAddonExitMs)
        return;
    LP_DEBUG("WPS", "加载项心跳中断 %lld ms（> %lld）→ 判定放映结束",
             static_cast<long long>(silence), static_cast<long long>(kAddonExitMs));
    enterFullscreen(false, "addon-silent");
}

// ---------------------------------------------------------------------------
// 放映窗口几何（XCB）
//
// 只做几何：即使这里发现了"看起来像放映"的窗口，也**不会**据此进入放映 ——
// 状态唯一来源是加载项。反之，加载项报放映但此处暂时找不到窗口时，状态也
// 保持放映中，UI 等几何到达后再布局（AppController 有 null 几何保护）。
// ---------------------------------------------------------------------------

void WpsMonitorImpl::pollGeometry()
{
    if (!m_poller || m_state != SlideState::FullscreenPlaying)
        return;   // 非放映期不扫描（进入放映时会立即扫一次，见 enterFullscreen）
    // XcbTracker 一旦锁定放映窗口，几何由其事件 + 200ms 轮询唯一维护
    // （见 AppController::setGeometryPollingEnabled 的联动）。此处再轮询
    // 只是同一份 X 往返在 GUI 线程上重复执行，弱机上表现为周期性抖动。
    if (!m_geometryPollingEnabled)
        return;

    const XcbPoller::PollResult r = m_poller->poll();
    // 轮询不可信（XCB 连接不可用/中途失效）：空结果无法区分"窗口不存在"与
    // "连接故障"，保持既有几何避免瞬断清掉 UI
    if (!r.valid || !r.hasFullscreenWps)
        return;

    if (r.clientRect == m_clientRect && r.windowId == m_windowId)
        return;
    m_clientRect = r.clientRect;
    m_windowId = r.windowId;
    LP_DEBUG("WIN", "client geometry %dx%d+%d+%d (win 0x%u 判据=%s)",
             m_clientRect.width(), m_clientRect.height(),
             m_clientRect.x(), m_clientRect.y(),
             static_cast<unsigned>(m_windowId),
             r.evidence == XcbPoller::FullscreenEvidence::Property ? "WM声明"
                                                                  : "几何回退");
    emit clientGeometryChanged(m_clientRect);
}

// source 仅用于调试日志：剥离构建（LOONGPEN_ENABLE_DEBUG_LOG=OFF）下
// LP_DEBUG 不求值参数，用 [[maybe_unused]] 消除 -Wunused-parameter 告警
void WpsMonitorImpl::enterFullscreen(bool on, [[maybe_unused]] const char* source)
{
    // 状态切换即作废待确认退场：避免"已进场还带着上一次的退场计时"在下一拍把
    // 刚建好的 UI 立刻拆掉（闪烁循环的另一种成因）。
    m_exitPendingMs = 0;
    if (on) {
        if (m_state == SlideState::FullscreenPlaying)
            return;
        // 进入前先扫一次窗口几何：加载项 begin 与 WPS 放映窗口的创建几乎同时，
        // 这里通常能直接拿到客户区，避免"UI 已创建但等几何"的空窗。
        // 不复用 pollGeometry()：后者带"必须已在放映中"的状态守卫，此刻尚未置位。
        if (m_poller) {
            const XcbPoller::PollResult r = m_poller->poll();
            if (r.valid && r.hasFullscreenWps) {
                m_clientRect = r.clientRect;
                m_windowId = r.windowId;
            }
        }
        m_state = SlideState::FullscreenPlaying;
        // 进入放映：页码复位为 0，等待权威来源（加载项桥 / D-Bus）覆盖。
        // PageTracker 在会话边界强制发布一次页 0（不受去抖影响），
        // 保证 AppController 侧页状态被显式同步。
        m_lastDBusPageLogged = -1;
        m_legacyPage = 0;
        LP_DEBUG("WPS", "state -> FullscreenPlaying (win 0x%u, rect %dx%d+%d+%d) 判据=%s",
                 static_cast<unsigned>(m_windowId),
                 m_clientRect.width(), m_clientRect.height(),
                 m_clientRect.x(), m_clientRect.y(),
                 source ? source : "?");
        emit slideshowEntered();
        if (!m_clientRect.isEmpty())
            emit clientGeometryChanged(m_clientRect);
        // 会话起点：桥已先确认过真实页码时保留（不回落页 0），见 PageTracker.h。
        // 旧实现无条件 resetSession（强制发布页 0），会把"从第 N>1 页进入放映"
        // 的起始页改成 0 —— 用户随后立刻书写的笔迹落到页 0，下次心跳才纠正。
        if (m_pageTracker)
            m_pageTracker->beginSession();
        // D-Bus 模式下立即异步查询真实页码，缩小"从当前页放映（第 N>1 页）"
        // 时笔迹暂落到页 0 的窗口（否则要等下一 300ms 节拍）
        if (m_mode == Mode::DBus && m_dbus && m_dbus->isValid())
            requestPageRefresh();
        updateTimerInterval();
    } else {
        if (m_state != SlideState::FullscreenPlaying)
            return;
        m_state = SlideState::Idle;
        // 退出放映：复位 Idle、页码归零、清几何
        m_lastDBusPageLogged = -1;
        m_legacyPage = 0;
        m_clientRect = QRect();
        m_windowId = 0;
        LP_DEBUG("WPS", "state FullscreenPlaying -> Idle, page reset (判据=%s)",
                 source ? source : "?");
        emit slideshowExited();
        if (m_pageTracker)
            m_pageTracker->resetSession();
        updateTimerInterval();
    }
}

// ---------------------------------------------------------------------------
// 模式切换 / 降级 / 回切
// ---------------------------------------------------------------------------

void WpsMonitorImpl::degradeToPolling([[maybe_unused]] const char* reason)
{
    if (m_pageTracker)
        m_pageTracker->markDBusLost();   // D-Bus 页码来源失效
    if (m_mode == Mode::Polling)
        return;
    m_mode = Mode::Polling;
    m_lastDBusAttemptMs = nowMs();  // 回切至少 10s 后
    LP_DEBUG("WPS", "degrade to polling mode: %s", reason);
    updateTimerInterval();
}

bool WpsMonitorImpl::maybeRetryDBus()
{
    const qint64 now = nowMs();
    if (m_lastDBusAttemptMs != 0 && now - m_lastDBusAttemptMs < kDBusRetryMs)
        return false;  // 回切节流 ≥10s
    if (m_dbus->probePending())
        return false;  // 上一轮异步探测尚未结束（dbus-daemon 极慢）
    m_lastDBusAttemptMs = now;
    // 异步探测：绝不在 GUI 线程同步等待。旧实现 probe(300ms) 内部是
    // QDBus::Block —— dbus-daemon 卡顿时 GUI（笔迹输入、渲染 damage 重绘）
    // 会被整体阻塞最长 300ms，且每 10s 一次，现场表现为"书写中突然顿一下"。
    m_dbus->probeAsync(kProbeTimeoutMs, [this](bool ok) {
        if (ok)
            switchToDBusMode();
        // 失败：m_lastDBusAttemptMs 已在发起时推进，10s 后自动重试
    });
    return false;   // 结果异步返回，本轮不立即切模式
}

void WpsMonitorImpl::switchToDBusMode()
{
    m_mode = Mode::DBus;
    m_lastDBusSuccessMs = nowMs();
    // 只连接页码信号：放映状态已不再使用 D-Bus（唯一来源是加载项桥）。
    // stateSlot 传 nullptr 表示"不连接状态类信号"。
    m_dbus->connectCandidateSignals(this,
                                    SLOT(onDBusPageMessage(QDBusMessage)),
                                    nullptr);
    m_timer.setInterval(kDBusTickMs);
    LP_DEBUG("WPS", "mode -> DBus (service=%s)",
             m_dbus->serviceName().toUtf8().constData());
}

void WpsMonitorImpl::updateTimerInterval()
{
    if (m_mode != Mode::Polling)
        return;  // D-Bus 模式固定 300ms 节拍（切换时设置）
    m_timer.setInterval(m_state == SlideState::FullscreenPlaying
                            ? kPollFullscreenMs
                            : kPollIdleMs);
}

// ---------------------------------------------------------------------------
// D-Bus 异步查询结果
// ---------------------------------------------------------------------------

void WpsMonitorImpl::onDBusQueryFinished(int tag, bool ok, const QVariant& value)
{
    if (!ok)
        return;
    // 已降级轮询模式：忽略降级前在途查询，避免陈旧数据干预页码
    if (m_mode != Mode::DBus)
        return;
    m_lastDBusSuccessMs = nowMs();

    if (tag != WpsDBusClient::TagPage)
        return;   // 状态属性已不再查询（放映判定只认加载项）

    // 新鲜度校验：查询是异步的，本回包可能晚于更新的值到达。
    // 若在本次查询发起之后已有更新的页码被采纳，则丢弃这个陈旧值，
    // 否则会用旧值覆盖新值（页码抖动、笔迹落到错页）。
    if (m_lastPageUpdateMs > m_pageQueryIssuedMs) {
        LP_DEBUG("PAGE", "丢弃陈旧页码回包（已有更新值）");
        return;
    }
    bool convOk = false;
    const int page = value.toInt(&convOk);
    // 合法性钳位：负值/超大值（伪造回包、异常属性）直接丢弃
    if (convOk && page >= 0 && page <= kMaxPageNo) {
        // 语义闸门：只有物理页语义的属性才可作权威页码。若 WPS 只暴露
        // 步进语义属性（PageIndex 之类，播一次动画就 +1），采纳它等于
        // 又把动画当成翻页 —— 宁可判为"无 D-Bus 页码来源"（严格模式）。
        const QString prop = m_dbus ? m_dbus->pagePropertyName() : QString();
        if (!WpsDBusClient::isPhysicalPageSource(prop)) {
            if (page != m_lastDBusPageLogged) {
                m_lastDBusPageLogged = page;
                LP_DEBUG("PAGE",
                         "拒绝非物理页语义页码来源 '%s' -> %d"
                         "（动画会使其递增，不作为真实翻页）",
                         prop.toUtf8().constData(), page);
            }
            return;
        }
        // 只记录"真正可采纳"的回包时刻：先记时间会让一个随后被语义闸门
        // 拒绝的回包把 m_lastPageUpdateMs 推新，导致下一次合法回包被误判为
        // 陈旧而丢弃（页码短暂停住）。
        m_lastPageUpdateMs = nowMs();
        // 日志只在值变化时打，避免 300ms 节拍刷屏
        if (page != m_lastDBusPageLogged) {
            m_lastDBusPageLogged = page;
            LP_DEBUG("PAGE", "dbus real page -> %d", page);
        }
        // 交给 PageTracker 判定：页码没变（=页内动画步进）则不发任何信号
        if (m_pageTracker)
            m_pageTracker->submitAuthoritativePage(
                page, QStringLiteral("dbus"));
    }
}

// ---------------------------------------------------------------------------
// D-Bus 信号（不指定签名连接，槽内解析任意参数）
// ---------------------------------------------------------------------------

void WpsMonitorImpl::onDBusPageMessage(const QDBusMessage& msg)
{
    // 已降级轮询模式：候选信号未断开，屏蔽陈旧页码信号
    if (m_mode != Mode::DBus)
        return;
    m_lastDBusSuccessMs = nowMs();

    // 页码属性源可用时：信号只作"立即刷新"的触发，取值一律走属性查询。
    // 属性值已按物理页语义择优（SlideIndex 优先于 PageIndex），而候选信号名
    // 里混有页内步进语义（如 PageIndexChanged），直接采用信号值会把页码带偏。
    if (m_dbus && !m_dbus->pagePropertyName().isEmpty()) {
        requestPageRefresh();
        return;
    }

    // 无属性源：退化为采用信号值（尽力从任意签名参数中解析页码）
    int page = -1;
    const QVariantList args = msg.arguments();
    for (const QVariant& a : args) {
        bool convOk = false;
        const int p = a.toInt(&convOk);
        if (convOk) {
            page = p;
            break;
        }
    }
    if (page < 0 || page > kMaxPageNo)   // 合法性钳位（信号参数同样可能被伪造）
        return;
    // 语义闸门：候选信号里混有页内步进语义（如 PageIndexChanged），
    // 直接采纳会把页码跟着动效带偏 —— 只有物理页语义信号才作权威来源
    const QString sig = msg.member();
    if (!WpsDBusClient::isPhysicalPageSource(sig)) {
        LP_DEBUG("PAGE",
                 "拒绝非物理页语义页码信号 '%s'（不作为真实翻页）",
                 sig.toUtf8().constData());
        return;
    }
    m_lastPageUpdateMs = nowMs();
    if (page != m_lastDBusPageLogged) {
        m_lastDBusPageLogged = page;
        LP_DEBUG("PAGE", "dbus real page -> %d", page);
    }
    if (m_pageTracker)
        m_pageTracker->submitAuthoritativePage(page, QStringLiteral("dbus"));
}

void WpsMonitorImpl::onDBusServiceLost()
{
    // WPS 服务注销：D-Bus 页码来源失效 → 降级轮询（放映状态不受影响，
    // 它只由加载项桥判定）
    LP_DEBUG("WPS", "dbus service vanished -> degrade");
    m_lastDBusSuccessMs = 0;
    degradeToPolling("service unregistered");
}

} // namespace lp
