// ============================================================================
// AppController.cpp —— 模块装配与生命周期控制器实现
// ============================================================================

#include "core/AppController.h"
#include "common/DebugLog.h"

#include "wps/WpsMonitorImpl.h"
#include "wps/WpsBridge.h"
#include "wps/PageTracker.h"
#include "ink/InkStoreImpl.h"
#include "ink/RenderWorkerImpl.h"
#include "ink/InkInputHandler.h"
#include "ink/PenSettingsImpl.h"
#include "ink/DefaultPreset.h"
#include "ui/SidebarWidget.h"
#include "ui/SidebarState.h"
#include "collab/CollabReceiver.h"
#include "collab/CollabProtocol.h"
#include "x11/OverlayWindow.h"
#include "x11/InputRegionController.h"
#include "x11/XcbTrackerImpl.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QPointF>
#include <QScreen>
#include <QTimer>

namespace lp {

namespace {
// 客户区所在屏的设备像素比（多显示器下放映屏 DPI 可能不同于主屏）；
// rect 为空时回退主屏
qreal screenDpr(const QRect& clientRect)
{
    const QScreen* screen = clientRect.isNull()
                                ? QGuiApplication::primaryScreen()
                                : QGuiApplication::screenAt(clientRect.center());
    return screen ? screen->devicePixelRatio() : 1.0;
}
} // namespace

AppController::AppController(QObject* parent)
    : QObject(parent)
{
    m_uptime.start();
    m_addonView.badge = QStringLiteral("检测中");
    m_collabView.badge = QStringLiteral("检测中");

    // —— 常驻对象（进程生命周期）——
    m_store = new InkStoreImpl(this);
    m_renderThread = new RenderThread(m_store, PenSettingsImpl::instance(), this);
    m_input = new InkInputHandlerImpl(m_store, m_renderThread->worker(),
                                      PenSettingsImpl::instance());
    // 教师开始批注或擦除（笔迹真正建立，Pen/Eraser 同一回调）→ 已展开的二级参数
    // 面板自动收起：颜色/粗细/档位选完即落笔，只让二级菜单让开画面；
    // 主侧边栏保持展开，激活工具与箭头不变，再点箭头即可重新弹出面板。
    m_input->setStrokeBeginHandler([this]() {
        if (m_uiAlive && m_sidebarState)
            m_sidebarState->closePanelForAnnotating();
    });
    // 橡皮光标预览：擦除中输入侧把圆心/直径/显隐同步给叠加层，由叠加层绘制
    // 半透明圆（圆径 = 当前档位 = 实际擦除直径）。叠加层仅在放映期存在，
    // 退出放映后回调仍可能因收尾逻辑触发一次，必须判空。
    m_input->setEraserCursorHandler(
        [this](const QPointF& globalPos, qreal diameter, bool visible) {
            if (m_overlay)
                m_overlay->setEraserCursor(globalPos, diameter, visible);
        });
    m_inputRegion = new InputRegionController();

    // —— 双侧边栏共享状态（单一数据源）——
    // 左右两侧边栏写入同一对象、据同一对象渲染：任一侧点批注/橡皮/箭头，
    // 两侧的激活高亮、箭头、面板同步变化；全局批注模式由该状态唯一推导，
    // 不再由两侧各自上报的 toggled 信号做"最近激活者生效"式重算（消除错位）。
    m_sidebarState = new SidebarState(this);
    connect(m_sidebarState, &SidebarState::changed,
            this, &AppController::onSidebarStateChanged);
    // 收起/展开改变栏高：需重新执行布局，让双侧边栏按新高度垂直居中
    connect(m_sidebarState, &SidebarState::collapsedChanged, this, [this]() {
        if (m_uiAlive && !m_clientRect.isNull())
            layoutUi();
    });

    // —— ClassIsland 课程批注协作接收器 ——
    // 只接收并缓存"待用预设"，收到消息时绝不触碰 UI/侧边栏/笔参数/笔迹：
    // 新预设仅在下次进入放映（createUi）时应用，避免打断当前课堂。
    m_collab = new CollabReceiver(this);
    connect(m_collab, &CollabReceiver::snapshotReceived, this,
            [this]([[maybe_unused]] const CollabSnapshot& snapshot) {
                LP_DEBUG("COLLAB", "收到课程快照（仅更新待用预设，不触碰当前界面）");
                if (m_uiAlive || slideshowActive())
                    LP_DEBUG("COLLAB", "放映中：仅更新待用预设，不应用");
            });

    // —— 页码链路（重构后唯一的翻页判定路径）——
    //   WPS 加载项桥（WPS 官方演示事件，见 src/wps/WpsBridge.h）
    //     → PageTracker（独立判定：只在真实页码变化时发布）
    //     → AppController::onPageChanged（切批注页）
    // 侧边栏按钮 / 画面点击只负责"发出翻页指令"，不再充当页码来源。
    m_pageTracker = new PageTracker(this);
    m_bridge = new WpsBridgeImpl(this);
    connect(m_bridge, &WpsBridgeImpl::eventReceived,
            m_pageTracker, &PageTracker::onBridgeEvent);
    connect(m_bridge, &WpsBridgeImpl::onlineChanged,
            m_pageTracker, &PageTracker::setBridgeOnline);
    // 命令通道回执超时（加载项页面被卸载/JS 卡死）：回退旧通道，避免按钮
    // 永久"点了没反应"
    connect(m_bridge, &WpsBridgeImpl::commandTimedOut,
            this, &AppController::onBridgeCommandTimedOut);

    // D-Bus 真页码作为兜底来源，同样汇入 PageTracker
    m_monitor = new WpsMonitorImpl(nullptr, m_pageTracker, this);
    // 放映判定的唯一来源：加载项桥事件（begin/end/show）。
    // 窗口特征（WM 声明 FULLSCREEN / 几何覆盖 ≥95%）与 D-Bus 状态都不参与，
    // 它们区分不了"编辑窗口铺满整屏"与"真放映"；XCB 只用于取放映窗口几何。
    connect(m_bridge, &WpsBridgeImpl::eventReceived,
            m_monitor, &WpsMonitorImpl::onBridgeEvent);
    m_tracker = new XcbTrackerImpl(this);

    // —— WPS 状态联动 ——
    connect(m_monitor, &WpsMonitorImpl::slideshowEntered,
            this, &AppController::onSlideshowEntered);
    connect(m_monitor, &WpsMonitorImpl::slideshowExited,
            this, &AppController::onSlideshowExited);
    // 翻页：只订阅"确认真实翻页"。页内动画步进不产生该信号，
    // 因此动画切换过程中批注状态零变更（原缺陷的修复点）。
    connect(m_pageTracker, &PageTracker::pageConfirmed,
            this, &AppController::onPageChanged);
    // 总页数（WPS 官方 Slides.Count）：值变化时留痕，供现场核对"页数与放映
    // 进度同步"；对外查询走 totalPages()。
    connect(m_pageTracker, &PageTracker::totalPagesConfirmed,
            this, []([[maybe_unused]] int total) {
                LP_DEBUG("PAGE", "放映总页数 → %d", total);
            });
    connect(m_monitor, &WpsMonitorImpl::clientGeometryChanged,
            this, &AppController::onClientGeometryChanged);

    // XcbTracker 作为几何补充来源（去重后同一路径处理）
    connect(m_tracker, &XcbTrackerImpl::clientGeometryChanged,
            this, &AppController::onClientGeometryChanged);
    connect(m_tracker, &XcbTrackerImpl::wpsFullscreenWindowChanged,
            this, [this](quint32 win) {
                LP_DEBUG("WIN", "XcbTracker 放映窗口=%u", static_cast<unsigned>(win));
                // 几何来源去重：Tracker 锁定放映窗口后，几何由它的事件 +
                // 200ms 兜底轮询唯一维护，WpsMonitor 的几何轮询同步停用
                //（两套 X 窗口查询跑在同一 GUI 线程上纯属重复开销）；
                // Tracker 丢失窗口（win=0）时恢复，保证几何不中断。
                if (m_monitor) {
                    m_monitor->setGeometryPollingEnabled(win == 0);
                    // 轮询停用后仍要让 XTEST 兜底知道注入目标窗口
                    m_monitor->setTrackedWindowId(win);
                }
            });

    // 放映期周期维护（2s）：重下发输入穿透区域 + 重申栈序。
    // 穿透：XShape 请求可能被静默错误处理器吞掉或窗口重建后失效，周期重发
    // 可自愈，保证"未批注时点画面穿透给 WPS 翻页"；
    // 栈序：麒麟等 WM 在用户点击画面/WPS 自举时会重新抬升放映窗口，
    // 把 bypass 的叠加层/侧边栏压到下面（症状：边框"消失"）。
    m_keepTopTimer = new QTimer(this);
    m_keepTopTimer->setInterval(2000);
    connect(m_keepTopTimer, &QTimer::timeout, this, &AppController::maintainUiState);
}

AppController::~AppController()
{
    // 析构期事件循环已退出，destroyUi 的 deleteLater 不会再被处理：
    // 先留存指针，走运行期清理逻辑，再直接 delete 兜底，杜绝泄漏
    OverlayWindow* overlay = m_overlay;
    SidebarWidget* left = m_left;
    SidebarWidget* right = m_right;
    destroyUi();
    delete overlay;         // QObject 析构会移除未处理的 DeferredDelete 事件，不会二次释放
    delete left;
    delete right;
    // 先停渲染线程再释放持有 worker 裸指针的非 QObject 成员（m_input 等），
    // 避免其析构与渲染线程仍在处理的排队任务产生交叉引用
    m_renderThread->quit();
    m_renderThread->wait();
    delete m_input;         // 非 QObject，须手动释放
    delete m_inputRegion;   // 非 QObject
}

void AppController::start()
{
    // 启动渲染线程事件循环：submit/setGeometry 均排队到此线程执行，
    // 缺此调用则所有渲染任务永不被处理（叠加层恒空白）
    m_renderThread->start();
    m_input->setDevicePixelRatio(screenDpr(QRect()));
    m_tracker->start();
    // WPS 加载项桥：先开监听再启动状态机，避免首个放映事件落在窗口外
    if (!m_bridge->start())
        LP_DEBUG("WPS", "WPS 加载项桥启动失败（端口占用？），页码将只依赖 D-Bus 兜底");
    m_monitor->start();   // D-Bus 探测优先，失败自动降级 XCB 轮询
    // 课程预设接收器：失败（路径不可写/已有存活实例等）只记日志，不影响主流程
    if (m_collab && !m_collab->start())
        LP_DEBUG("COLLAB", "课程预设接收器启动失败（不影响 WPS/批注主流程）");
    LP_DEBUG("WPS", "AppController 已启动，后台监听 WPS 全屏放映");
}

int AppController::currentPage() const
{
    return m_monitor ? m_monitor->currentPage() : 0;
}

int AppController::totalPages() const
{
    return m_monitor ? m_monitor->totalPages() : 0;
}

void AppController::setStartupAddonResult(const AddonInstallResult& result)
{
    m_addonView = mapAddonStatus(result);
    m_addonResultReady = true;
}

AddonStatusView AppController::recheckAddon()
{
    setStartupAddonResult(ensureWpsAddonInstalled());
    return m_addonView;
}

AddonStatusView AppController::reinstallAddon()
{
    setStartupAddonResult(reinstallWpsAddon());
    return m_addonView;
}

AddonStatusView AppController::uninstallAddon()
{
    setStartupAddonResult(uninstallWpsAddon());
    return m_addonView;
}

void AppController::setStartupCollabResult(const CollabPluginInstallResult& result)
{
    m_collabView = mapCollabInstallStatus(result);
    m_collabResultReady = true;
}

CollabInstallView AppController::recheckCollab()
{
    // 自动检测：清空用户手选路径后按解析链重新探测并安装/更新
    clearManualClassIslandDataDir();
    setStartupCollabResult(ensureClassIslandPluginInstalled());
    return m_collabView;
}

CollabInstallView AppController::reinstallCollab()
{
    setStartupCollabResult(reinstallClassIslandPlugin());
    return m_collabView;
}

CollabInstallView AppController::uninstallCollab()
{
    setStartupCollabResult(uninstallClassIslandPlugin());
    return m_collabView;
}

CollabInstallView AppController::setCollabDataDir(const QString& dir)
{
    // 保存手选目录（classisland.ini 的 install/dataDir）后按当前解析链安装
    setManualClassIslandDataDir(dir);
    setStartupCollabResult(ensureClassIslandPluginInstalled());
    return m_collabView;
}

bool AppController::slideshowActive() const
{
    return m_monitor && m_monitor->state() == SlideState::FullscreenPlaying;
}

bool AppController::hasActiveStrokes() const
{
    return m_input && m_input->hasActiveStrokes();
}

bool AppController::setServiceEnabled(bool enabled){
    if (m_serviceEnabled == enabled)
        return m_serviceEnabled;
    m_serviceEnabled = enabled;
    LP_DEBUG("WPS", "服务开关 → %s", enabled ? "开启" : "关闭");

    if (!enabled) {
        // 关闭服务：立即收起侧边栏/叠加层，但不向 WPS 发送退出放映命令
        // （用户可能仍在放映，只是不想看到批注 UI）
        if (m_uiAlive) {
            m_keepTopTimer->stop();
            destroyUi();
            emit uiActiveChanged(false);
        }
        return m_serviceEnabled;
    }

    // 重新开启且当前正在放映：立即补建 UI，无需等待下一次放映事件
    if (m_monitor && m_monitor->state() == SlideState::FullscreenPlaying && !m_uiAlive)
        onSlideshowEntered();
    return m_serviceEnabled;
}

SettingsStatus AppController::statusSnapshot() const
{
    SettingsStatus status;
    status.slideshowActive =
        m_monitor && m_monitor->state() == SlideState::FullscreenPlaying;
    status.serviceEnabled = m_serviceEnabled;
    status.uptimeSec = m_uptime.isValid() ? m_uptime.elapsed() / 1000 : 0;
    status.platformName = QGuiApplication::platformName();
    status.wayland = status.platformName.contains(QStringLiteral("wayland"),
                                                  Qt::CaseInsensitive);
    status.version = QCoreApplication::applicationVersion();

    if (m_addonResultReady) {
        status.addon = m_addonView;
    } else {
        status.addon.badge = QStringLiteral("检测中");
        status.addon.level = AddonStatusView::Level::Warning;
    }
    if (m_collabResultReady) {
        status.collab = m_collabView;
    } else {
        status.collab.badge = QStringLiteral("检测中");
        status.collab.level = AddonStatusView::Level::Warning;
    }

    if (m_bridge) {
        status.bridgeOnline = m_bridge->online();
        status.commandChannelSeen = m_bridge->commandChannelSeen();
        status.bridgePort = m_bridge->port();
    }
    status.pageSource = m_pageTracker ? m_pageTracker->sourceShortName()
                                      : QStringLiteral("无");
    status.page = currentPage();
    status.totalPages = totalPages();
    return status;
}

// ============================================================================
// UI 生命周期
// ============================================================================

void AppController::onSlideshowEntered()
{
    // 服务已关闭：进程继续驻留，但不创建任何 UI（用户主动选择的静默态）。
    // 仍要上报"放映中"：设置页入口用它判断是否禁止弹窗 —— 放映期间弹普通窗口
    // 会把键盘焦点从 WPS 放映窗口夺走，导致放映快捷键/翻页命令一起失效。
    if (!m_serviceEnabled) {
        emit uiActiveChanged(true);
        return;
    }
    LP_DEBUG("WPS", "进入全屏放映，创建 UI");
    if (m_uiAlive) return;   // 幂等

    createUi();
    if (!m_clientRect.isNull())
        layoutUi();
    m_keepTopTimer->start();
    emit uiActiveChanged(true);
}

void AppController::onSlideshowExited()
{
    LP_DEBUG("WPS", "退出全屏放映，销毁 UI 并清空笔迹");
    m_keepTopTimer->stop();
    destroyUi();
    emit uiActiveChanged(false);
}

void AppController::maintainUiState()
{
    if (!m_uiAlive)
        return;
    // 0) DPR 运行期变化（系统缩放调整后客户区逻辑矩形可能完全不变，
    //    onClientGeometryChanged 的去重会拦住 layoutUi，导致渲染/输入侧
    //    仍用旧 DPR，而下面 applyInputRegion 用的是实时新 DPR →
    //    页缓存与穿透区域按不同 DPR 计算，笔迹与命中同时错位）
    if (!m_clientRect.isNull()) {
        const qreal dpr = screenDpr(m_clientRect);
        if (!qFuzzyCompare(dpr, m_dpr)) {
            m_dpr = dpr;
            m_renderThread->worker()->setDevicePixelRatio(dpr);
            m_input->setDevicePixelRatio(dpr);
            LP_DEBUG("WIN", "DPR 变化 → %.2f，已同步渲染/输入侧", dpr);
        }
    }
    // 1) 输入穿透区域重下发（自愈：XShape 请求被吞/失效后恢复）
    applyInputRegion();
    // 2) 栈序重申：先叠层后侧边栏（后者最终在最高层），
    //    侧边栏内部再按面板→箭头→自身
    if (m_overlay)
        m_overlay->raise();
    if (m_left)
        m_left->raiseToTop();
    if (m_right)
        m_right->raiseToTop();
}

void AppController::createUi()
{
    // 每次进入放映都从初始状态开始：笔色/粗细/橡皮档位与侧栏状态
    // （激活工具、面板、收起态、垂直位置）一律不跨放映保留。
    // 必须在构建面板之前复位，面板构造时才会按默认值渲染。
    PenSettingsImpl::instance()->reset();
    m_sidebarState->reset();

    // 叠加层：渲染器 + 合成图适配器 + 输入处理器
    m_overlay = new OverlayWindow();
    m_overlay->setRenderer(m_renderThread->worker());
    RenderWorkerImpl* w = m_renderThread->worker();
    m_overlay->setComposePainter([w](const std::function<void(const QImage&)>& cb) {
        w->withComposedImage(cb);
    });
    m_overlay->setInputHandler(m_input);
    // 未激活批注时的画面点击兜底：穿透失效（点击落到叠加层）时由本工具翻页
    m_overlay->setCanvasTapHandler([this]() { requestPageStep(+1); });
    m_overlay->setInkActive(m_mode != lp::InkMode::None);

    // 双侧镜像侧边栏（同一 UI 类，Side 参数决定镜像；两侧共用同一份状态）
    m_left = new SidebarWidget(SidebarWidget::Side::Left, m_sidebarState);
    m_right = new SidebarWidget(SidebarWidget::Side::Right, m_sidebarState);

    for (SidebarWidget* bar : { m_left, m_right }) {
        connect(bar, &SidebarWidget::prevPageClicked, this, [this]() {
            requestPageStep(-1);
        });
        connect(bar, &SidebarWidget::nextPageClicked, this, [this]() {
            requestPageStep(+1);
        });
        // 退出：直接生效（无确认），语义=结束 WPS 放映（spec 已确认）
        connect(bar, &SidebarWidget::exitClicked, this, [this]() {
            if (!requestExitSlideshow()) {
                // 放映未结束，保留 UI 等待用户重试，避免 Monitor 状态机停留在
                // FullscreenPlaying 后不再重发 slideshowEntered 导致 UI 永久丢失
                LP_DEBUG("WPS", "stopSlideshow 失败，保留 UI 等待用户重试");
                return;
            }
            // 成功时随 slideshowExited 信号统一销毁
        });
        connect(bar, &SidebarWidget::clearPageClicked,
                this, &AppController::clearCurrentPage);
        // 批注/橡皮模式不再由两侧各自上报：统一由共享状态 SidebarState::changed
        // 驱动（见构造函数），故此处无需再接 penToggled/eraserToggled。
        connect(bar, &SidebarWidget::interactiveGeometryChanged,
                this, &AppController::onInteractiveGeometryChanged);
    }

    // 先应用 loongpen 设置的全局默认预设（进入放映的基线），再由 ClassIsland
    // 协作的待用课程预设覆盖。此时 m_uiAlive 仍为 false：SidebarState 的信号
    // 只会对齐 m_mode / 刷新两侧边栏视觉，不会触发 setInkMode 与布局；
    // PenSettings 信号驱动已创建的参数面板同步。
    applyLocalDefaultPreset();
    applyPendingCollabPreset();
    // 预设可能改变了激活工具（批注/橡皮）：叠加层"画面点击归属"同步对齐
    if (m_overlay)
        m_overlay->setInkActive(m_mode != lp::InkMode::None);

    m_uiAlive = true;
    // 输入处理器同步当前会话状态
    m_input->setMode(m_mode);
    m_input->setPage(m_page);
    // 重入放映：显式提交页切换，防止渲染线程 m_currentPage 残留上一次会话
    // 的旧页号（PageTracker 首个确认页码到来前书写的笔迹落到正确页缓存）
    RenderTask task{};
    task.type = RenderTaskType::PageSwitch;
    task.pageIndex = m_page;
    m_renderThread->worker()->submit(task);
}

void AppController::destroyUi()
{
    if (m_uiAlive) {
        m_input->setMode(lp::InkMode::None);
        m_input->setPage(0);
    }
    m_mode = lp::InkMode::None;
    m_page = 0;
    m_uiAlive = false;
    // 复位双侧边栏共享状态：下次放映两侧均从"无激活工具、展开、居中"起始，
    // 避免上一次会话的激活态/收起态残留到新会话（两侧状态始终一致）
    if (m_sidebarState)
        m_sidebarState->reset();
    PenSettingsImpl::instance()->reset();   // 笔参数同样不跨放映保留

    if (m_overlay) { m_overlay->deleteLater(); m_overlay = nullptr; }
    if (m_left)    { m_left->deleteLater();    m_left = nullptr; }
    if (m_right)   { m_right->deleteLater();   m_right = nullptr; }

    // 丢弃未完成的翻页/退出命令：放映已结束，恢复后的加载项不得补发旧动作
    if (m_bridge)
        m_bridge->clearCommands();

    // 退出全屏：清空全部页笔迹矢量数据 + 渲染线程页缓存（allCleared 联动）
    m_store->clearAll();
    m_clientRect = QRect();
}

void AppController::applyLocalDefaultPreset()
{
    // 设置页「全局默认」维护的本地预设：作为每次放映的基线
    const DefaultPreset p = DefaultPreset::load();

    // 会话级应用笔参数：绝不写 pen.ini、不改变持久化默认笔型
    PenSettingsImpl::instance()->applySessionPreset(p.penKind, p.penWidth, p.penColor,
                                                     p.eraserSize);

    SidebarState::Tool tool = SidebarState::NoTool;
    if (p.mode == QLatin1String("pen"))
        tool = SidebarState::Pen;
    else if (p.mode == QLatin1String("eraser"))
        tool = SidebarState::Eraser;
    if (m_sidebarState) {
        m_sidebarState->applyQuickColors(p.quickColorEnabled, p.quickColors);
        m_sidebarState->applyPreset(p.collapsed, tool);
    }

    LP_DEBUG("COLLAB",
             "应用本地默认预设 collapsed=%d mode=%s kind=%s width=%d color=%s eraser=%d "
             "quick=%d colors=%s",
             p.collapsed ? 1 : 0, p.mode.toUtf8().constData(),
             p.penKind == PenKind::Hard ? "hard" : "soft", p.penWidth,
             DefaultPreset::colorName(p.penColor).toUtf8().constData(), p.eraserSize,
             p.quickColorEnabled ? 1 : 0,
             p.quickColors.join(QLatin1Char(',')).toUtf8().constData());
}

void AppController::applyPendingCollabPreset()
{
    // 未收到有效预设 / nextProfile=null → 保持本地默认基线（或出厂默认）
    if (!m_collab || !m_collab->hasPendingPreset())
        return;
    const CollabPreset p = m_collab->pendingPreset();

    // 字符串 → 枚举/颜色映射（协议层已做白名单校验，未知一律回退默认）
    const PenKind kind =
        (p.penKind == QLatin1String("hard")) ? PenKind::Hard : PenKind::Soft;
    QColor color(0xE6, 0x00, 0x00);   // 默认红 #E60000
    if (p.penColor == QLatin1String("black"))
        color = QColor(0x00, 0x00, 0x00);
    else if (p.penColor == QLatin1String("white"))
        color = QColor(0xFF, 0xFF, 0xFF);
    else if (p.penColor == QLatin1String("red"))
        color = QColor(0xE6, 0x00, 0x00);
    else if (p.penColor == QLatin1String("yellow"))
        color = QColor(0xF2, 0xC2, 0x00);
    else if (p.penColor == QLatin1String("green"))
        color = QColor(0x00, 0xA6, 0x51);
    else if (p.penColor == QLatin1String("blue"))
        color = QColor(0x00, 0x72, 0xC6);

    // 会话级应用笔参数：绝不写 pen.ini、不改变持久化默认笔型
    PenSettingsImpl::instance()->applySessionPreset(kind, p.penWidth, color,
                                                     p.eraserSize);

    // 侧边栏共享状态：折叠态 + 激活工具（参数面板保持隐藏）
    SidebarState::Tool tool = SidebarState::NoTool;
    if (p.mode == QLatin1String("pen"))
        tool = SidebarState::Pen;
    else if (p.mode == QLatin1String("eraser"))
        tool = SidebarState::Eraser;
    if (m_sidebarState) {
        m_sidebarState->applyQuickColors(p.quickColorEnabled, p.quickColors);
        m_sidebarState->applyPreset(p.collapsed, tool);
    }

    LP_DEBUG("COLLAB",
             "应用待用预设 collapsed=%d mode=%s kind=%s width=%d color=%s eraser=%d "
             "quick=%d colors=%s",
             p.collapsed ? 1 : 0, p.mode.toUtf8().constData(),
             p.penKind.toUtf8().constData(), p.penWidth,
             p.penColor.toUtf8().constData(), p.eraserSize,
             p.quickColorEnabled ? 1 : 0,
             p.quickColors.join(QLatin1Char(',')).toUtf8().constData());
}

void AppController::layoutUi()
{
    if (!m_uiAlive || m_clientRect.isNull()) return;
    const QRect& cr = m_clientRect;

    // 渲染几何 + DPR（先于叠加层贴合，备好合成像素防闪烁）
    const qreal dpr = screenDpr(cr);
    m_dpr = dpr;
    m_renderThread->worker()->setDevicePixelRatio(dpr);
    m_renderThread->worker()->setGeometry(cr);
    m_input->setDevicePixelRatio(dpr);
    m_input->setClientRect(cr);

    // 叠加层严格贴合客户区
    m_overlay->followGeometry(cr);

    // 双侧边栏：左右贴边、垂直位置取共享状态的比例（默认 0.5=居中，
    // 用户上下拖动后两侧按同一比例同步）
    m_left->setAvailableHeight(cr.height());
    m_right->setAvailableHeight(cr.height());
    placeSidebars();
    m_left->show();
    m_right->show();

    // 箭头/面板摆位（含客户区边界校验）
    m_left->positionPanels(cr);
    m_right->positionPanels(cr);

    // 输入穿透区域重算 + 栈序重申（几何变化后立即生效，
    // 防 WPS 在布局间隙抬升盖住 UI）
    maintainUiState();
    LP_DEBUG("WIN", "UI 布局完成 client=(%d,%d %dx%d)",
             cr.x(), cr.y(), cr.width(), cr.height());
}

void AppController::placeSidebars()
{
    if (!m_uiAlive || m_clientRect.isNull() || !m_left || !m_right)
        return;
    const qreal ratio = m_sidebarState ? m_sidebarState->barCenterRatio() : 0.5;
    for (SidebarWidget* bar : { m_left, m_right }) {
        const int h = bar->height();
        const int minTop = m_clientRect.top();
        const int maxTop = qMax(minTop, m_clientRect.bottom() - h + 1);
        // 以中心定位：收起/展开切换栏高时视觉锚点不跳位（中心比例语义见状态类）
        const int center = m_clientRect.top()
                           + qRound(m_clientRect.height() * ratio);
        const int y = qBound(minTop, center - h / 2, maxTop);
        const int x = (bar == m_left)
                          ? m_clientRect.left()
                          : m_clientRect.right() - bar->width() + 1;
        bar->move(x, y);
    }
}

void AppController::onClientGeometryChanged(const QRect& clientRect)
{
    if (clientRect == m_clientRect) return;   // 去重（Monitor/Tracker 双源）
    m_clientRect = clientRect;
    if (m_uiAlive)
        layoutUi();
}

void AppController::onInteractiveGeometryChanged()
{
    if (!m_uiAlive || m_interactiveLayoutPending) return;
    // 双侧边栏共享同一状态，一次状态变化会从两侧各发一次本信号。合并到下一轮
    // 事件循环执行一次重排：否则每次点击都要做 2 次 placeSidebars、4 次
    // positionPanels、2 次 XShape 重下发（XCreateRegion+CombineRegion+Flush），
    // 这些同步工作还发生在触摸 Press 事件内，会叠加到首笔延迟上。
    m_interactiveLayoutPending = true;
    QTimer::singleShot(0, this, [this]() {
        m_interactiveLayoutPending = false;
        if (!m_uiAlive) return;
        // 侧边栏上下拖动会走这里：先按共享比例把两侧摆到同一高度（轻量移动），
        // 再重摆箭头/面板并重算输入穿透区域。
        placeSidebars();
        if (!m_clientRect.isNull()) {
            m_left->positionPanels(m_clientRect);
            m_right->positionPanels(m_clientRect);
        }
        applyInputRegion();
    });
}

// ============================================================================
// 模式与输入穿透
// ============================================================================

void AppController::setInkMode(lp::InkMode mode)
{
    if (m_mode == mode) return;
    m_mode = mode;
    m_input->setMode(mode);
    // 画面点击归属同步：未激活批注 → 叠加层上的点击代为翻页（穿透失效兜底）
    if (m_overlay)
        m_overlay->setInkActive(mode != lp::InkMode::None);
    applyInputRegion();
    LP_DEBUG("TOUCH", "批注模式=%d", static_cast<int>(mode));
}

void AppController::onSidebarStateChanged()
{
    // 全局批注模式由双侧边栏共享状态唯一推导（两侧同源，天然一致），
    // 取代原"两侧各自上报 toggled、取最近激活者"的多端重算逻辑。
    lp::InkMode mode = lp::InkMode::None;
    switch (m_sidebarState->activeTool()) {
    case SidebarState::Pen:    mode = lp::InkMode::Pen;    break;
    case SidebarState::Eraser: mode = lp::InkMode::Eraser; break;
    default: break;
    }
    if (m_uiAlive)
        setInkMode(mode);
    else
        m_mode = mode;   // 非放映期（退出复位等）：只对齐内部模式，不动输入/穿透
}

void AppController::applyInputRegion()
{
    // 几何尚未就绪（createUi 内应用预设时可能间接触发）不重算穿透区域：
    // 由 layoutUi/maintainUiState 在拿到客户区后统一下发
    if (!m_overlay || !m_left || !m_right || m_clientRect.isNull()) return;
    // 双侧边栏（含各自的箭头/面板）矩形并集。
    // interactiveRects() 返回屏幕全局坐标，而 XShape 输入区域以叠加窗口
    // 原点（即客户区左上角）为基准，必须换算为窗口局部坐标：
    // 单屏且客户区起点恰为 (0,0) 时二者巧合重合，多屏/偏移场景下
    // 不换算会导致侧边栏点不到、画面区域反而拦截输入。
    QVector<QRect> uiRects = m_left->interactiveRects();
    uiRects += m_right->interactiveRects();
    const QPoint clientOrigin = m_clientRect.isNull() ? QPoint(0, 0)
                                                      : m_clientRect.topLeft();
    for (QRect& r : uiRects)
        r.translate(-clientOrigin);
    // 模式联动：None=仅 UI 可交互（画面穿透 WPS）；Pen/Eraser=整个客户区收输入
    m_inputRegion->updateForMode(m_mode, m_overlay->winId(), m_clientRect, uiRects);
}

// ============================================================================
// 按钮动作与翻页联动
// ============================================================================

void AppController::requestPageStep(int dir)
{
    // **唯一路径：加载项命令通道**。命令由 WPS 进程内的加载项用官方 JSAPI
    // （SlideShowView.Next/Previous）执行，与用户点 WPS 自带按钮是同一入口。
    //
    // 为什么不再默认用 XTEST 注入键盘：现场缺陷证明外部注入的翻页键会让 WPS
    // 放映状态机停在"换页动画进行中"——此后侧边栏上一页/下一页/退出与 WPS
    // 自带放映命令一起被忽略，只有用 WPS 自己的方式再走一次动画才恢复一次；
    // 退出/重进放映都不清除，必须强杀全部 WPS 进程。详见 docs/FAQ.md 第 5 条。
    if (m_bridge
        && m_bridge->queueCommand(dir > 0 ? QStringLiteral("next")
                                          : QStringLiteral("prev")))
        return;

    // 命令通道**存在过**（本进程见过加载项取命令）就绝不回退旧通道：
    // 加载项多半只是短暂繁忙/离线，补发 D-Bus/XTEST 会再次把 WPS 卡死。
    // 这一次点击宁可没反应，等下一次点击重试命令通道。
    if (m_bridge && m_bridge->commandChannelSeen()) {
        LP_DEBUG("WPS", "命令通道存在但本次未送达（%s）：放弃旧通道，等下次重试",
                 dir > 0 ? "下一页" : "上一页");
        return;
    }
    // 仅"从未建立过命令通道"的现场（旧版加载项/未安装）才允许旧通道兜底。
    legacyPageStep(dir);
}

bool AppController::requestExitSlideshow()
{
    // 同上：优先让 WPS 自己在进程内 View.Exit()，避免外部 Esc 注入在动画
    // 中途打断放映状态机（现场"退出按钮也点不动"即该状态的外在表现）。
    if (m_bridge && m_bridge->queueCommand(QStringLiteral("exit")))
        return true;
    if (m_bridge && m_bridge->commandChannelSeen()) {
        // 通道存在过：不注入 Esc。返回 false 让 UI 保留，用户可再点一次。
        LP_DEBUG("WPS", "退出命令通道存在但本次未送达：放弃旧通道，保留 UI 等待重试");
        return false;
    }
    return m_monitor->stopSlideshow();
}

void AppController::legacyPageStep(int dir)
{
    // **只给从未建立过命令通道的现场**（旧版加载项/未安装）用：
    // 加载项不可用时走 D-Bus → XTEST。该路径可能触发 WPS 放映状态机卡死，
    // 属已知取舍 —— 这类环境没有其它翻页手段。
    // LP_DEBUG 在剥离构建下不求值参数：显式标记避免 -Wunused-variable
    [[maybe_unused]] const bool ok = (dir > 0) ? m_monitor->gotoNextPage()
                                               : m_monitor->gotoPrevPage();
    LP_DEBUG("WPS", "翻页走旧通道（从未见过命令通道）：%s → %s",
             dir > 0 ? "下一页" : "上一页", ok ? "已发出" : "失败");
}

void AppController::onBridgeCommandTimedOut([[maybe_unused]] const QString& cmd)
{
    // **只留痕，绝不补枪**。原因有两层：
    //   1) 加载项通常已经执行了命令，只是 ack 丢失/迟到；再发一次会翻两页；
    //   2) 补发走的是 D-Bus/XTEST，一旦落在换页动画中途，WPS 会永久卡死
    //      （三个按钮与 WPS 自带命令一起失效，只能杀进程恢复）。
    // 命令通道仍可用时，下一次点击会重新入队，不需要在这里补救。
    LP_DEBUG("WPS", "加载项命令未被确认（%s）：不补发旧通道，等下一次点击重试",
             cmd.toUtf8().constData());
}

void AppController::onPageChanged(int page)
{
    m_page = page;
    if (m_uiAlive) {
        m_input->setPage(page);
        // 翻页：页数据原子切换，整页缓存合成（唯一允许的全页操作）
        RenderTask task{};
        task.type = RenderTaskType::PageSwitch;
        task.pageIndex = page;
        m_renderThread->worker()->submit(task);
    }
    LP_DEBUG("PAGE", "切换到页 %d", page);
}

void AppController::clearCurrentPage()
{
    // 清页：单次点击直接清（无二次确认）。
    // 先丢弃该页进行中笔迹：否则清页后其 AddSegment 继续画到已清缓存、
    // release 时完整点列又入库，导致"清不掉正在写的笔画"+翻回复活。
    m_input->abortStrokesForPage(m_page);
    // 矢量数据与页缓存同步清空
    m_store->replacePage(m_page, {});
    RenderTask task{};
    task.type = RenderTaskType::ClearPage;
    task.pageIndex = m_page;
    m_renderThread->worker()->submit(task);
    // 清页后自动收起橡皮二级菜单并切回「批注」选中态：清页通常是擦除的终点
    // 动作，随后继续书写；保留橡皮面板只会持续遮挡画面。共享状态会同步两侧。
    if (m_uiAlive && m_sidebarState)
        m_sidebarState->switchToPenAfterClear();
    LP_DEBUG("PAGE", "清页 %d", m_page);
}

} // namespace lp
