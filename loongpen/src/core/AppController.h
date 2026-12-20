#pragma once
// ============================================================================
// AppController.h —— 模块装配与生命周期控制器（Task7）
//
// 职责：
//   - 装配 WpsMonitor（状态同步）/ WpsBridge（WPS 加载项桥，官方页码来源）/
//     PageTracker（页码判定）/ XcbTracker（窗口跟踪）/
//     InkStore（笔迹存储）/ RenderThread（渲染线程）/ OverlayWindow（叠加层）/
//     左右双侧 SidebarWidget（镜像侧边栏）/ InputRegionController（输入穿透）；
//   - 进入全屏放映 → 创建全部 UI；退出全屏 → 销毁全部 UI + 清空内存笔迹，
//     进程回到低频轮询休眠（spec 状态与生命周期）；
//   - 翻页联动：**只订阅 PageTracker::pageConfirmed**（确认真实翻页）→
//     InkInputHandler 换页 + RenderWorker PageSwitch（原子切换，翻回上一页
//     笔迹保留直至退出全屏）。页内动画步进不产生该信号，故批注状态零变更。
//   - 模式联动：批注/橡皮激活状态由左右双侧边栏共享的单一数据源 SidebarState
//     唯一持有；任一侧交互都写该状态并驱动 InkInputHandler::setMode 与输入
//     穿透区域切换，两侧边栏据此同步渲染（激活高亮/箭头/面板完全一致）；
//   - 退出按钮：语义为结束 WPS 放映。翻页/退出一律走**加载项命令通道**
//     （WPS 进程内用官方 JSAPI 执行，与用户点 WPS 自身按钮同入口）。一旦
//     本进程见过命令通道，超时/离线都只放弃本次点击、绝不补发 D-Bus/XTEST
//     —— 外部注入会把 WPS 放映状态机永久卡死（现场缺陷，见 FAQ 第 5 条）。
//     从未建立过命令通道的旧环境才允许旧通道兜底。
//     UI 销毁复用退出全屏统一清理路径。
//
// 全程主线程（GUI 线程）；渲染线程仅由 RenderThread 内部管理。
// ============================================================================

#include <QObject>
#include <QRect>
#include <QElapsedTimer>
#include "common/Contracts.h"
#include "collab/ClassIslandPluginInstaller.h"
#include "ui/SettingsStatus.h"
#include "wps/WpsAddonInstaller.h"

class QTimer;

namespace lp {

class WpsMonitorImpl;
class WpsBridgeImpl;
class PageTracker;
class InkStoreImpl;
class RenderThread;
class InkInputHandlerImpl;
class OverlayWindow;
class InputRegionController;
class SidebarWidget;
class SidebarState;
class XcbTrackerImpl;
class CollabReceiver;

class AppController : public QObject {
    Q_OBJECT
public:
    explicit AppController(QObject* parent = nullptr);
    ~AppController() override;

    void start();   // 启动 WPS 监听（后台驻留）

    // 放映页码信息查询（数据来源：WPS 加载项桥 → PageTracker；未知为 0）。
    // 页码角标按 spec 不显示，此处提供进程内可查询的对外能力。
    int currentPage() const;
    int totalPages() const;

    // —— 设置界面只读状态（不访问文件系统）——
    SettingsStatus statusSnapshot() const;
    void setStartupAddonResult(const AddonInstallResult& result);
    // 主动重跑一次加载项安装检测（低频用户动作，仅此处触碰文件系统）
    AddonStatusView recheckAddon();
    // 设置页「重新安装 WPS 加载项」「卸载 WPS 加载项」（同为低频用户动作）
    AddonStatusView reinstallAddon();
    AddonStatusView uninstallAddon();

    // —— ClassIsland 协作插件（设置页“ClassIsland 协作”卡片）——
    void setStartupCollabResult(const CollabPluginInstallResult& result);
    CollabInstallView recheckCollab();      // 自动检测（清空手选后重新探测并安装）
    CollabInstallView reinstallCollab();    // 重新安装插件
    CollabInstallView uninstallCollab();    // 卸载插件
    CollabInstallView setCollabDataDir(const QString& dir); // 手选目录并安装

    // 服务开关（设置页「关闭服务 / 开启服务」）：关闭后进程继续运行，
    // 但不再随 WPS 放映创建侧边栏/叠加层；重新开启时若正在放映则立即恢复 UI。
    bool serviceEnabled() const { return m_serviceEnabled; }
    bool setServiceEnabled(bool enabled);

    // 自动更新前置检查：是否正在全屏放映 / 是否有进行中的批注笔迹。
    // 放映中禁止安装（不打断课堂）；笔迹进行中延后安装（避免安装瞬间丢笔）。
    bool slideshowActive() const;
    bool hasActiveStrokes() const;

signals:
    // UI 存在性变化（进入/退出放映）：供托盘指示器等外部观察者联动状态
    void uiActiveChanged(bool active);

private slots:
    void onSlideshowEntered();
    void onSlideshowExited();
    void onPageChanged(int page);
    void onClientGeometryChanged(const QRect& clientRect);
    void onInteractiveGeometryChanged();
    void onSidebarStateChanged();   // 双侧共享状态变化 → 推导全局批注模式
    void maintainUiState();     // 放映期周期维护：重下发输入穿透区域 + 重申栈序
    void onBridgeCommandTimedOut(const QString& cmd);   // 命令未被确认 → 只留痕，不补枪

private:
    // 翻页/退出：只走加载项命令通道（WPS 进程内官方 JSAPI 执行，等价于
    // 用户点 WPS 自身按钮）。见过命令通道后禁止回退，见 requestPageStep。
    void requestPageStep(int dir);      // +1=下一页，-1=上一页
    bool requestExitSlideshow();
    // 旧通道（D-Bus → XTEST）：**仅**给从未建立过命令通道的旧环境（旧版
    // 加载项/未安装）兜底；该路径会让 WPS 放映状态机卡死，属已知取舍。
    void legacyPageStep(int dir);

    // UI 生命周期（仅全屏放映期间存在）
    void createUi();
    void destroyUi();
    // 进入放映时先应用 loongpen 设置页维护的全局默认预设（仅在 createUi 内、
    // UI 构建完成且首次显示前调用；恒为放映基线）
    void applyLocalDefaultPreset();
    // 再应用 ClassIsland 协作待用课程预设（仅在 createUi 内、UI 构建完成且
    // 首次显示前调用；未收到有效预设 / nextProfile=null 时不改动本地默认基线）
    void applyPendingCollabPreset();
    void layoutUi();            // 按客户区摆放叠加层/双侧边栏/面板/箭头
    // 按共享状态里的垂直比例摆放双侧边栏（拖动后左右同步；轻量，不触碰渲染几何）
    void placeSidebars();

    // 模式与输入穿透
    void setInkMode(lp::InkMode mode);
    void applyInputRegion();    // 按当前模式+UI 矩形重算 XShape 输入区域

    // 按钮动作
    void clearCurrentPage();    // 清本页笔迹，随后收起二级菜单并切回「批注」选中态

    WpsMonitorImpl* m_monitor = nullptr;
    WpsBridgeImpl* m_bridge = nullptr;          // WPS 加载项桥（官方真实页码来源）
    PageTracker* m_pageTracker = nullptr;       // 独立页码变化检测（真实翻页判定者）
    XcbTrackerImpl* m_tracker = nullptr;        // 几何补充来源（X11 模块）
    InkStoreImpl* m_store = nullptr;
    RenderThread* m_renderThread = nullptr;
    InkInputHandlerImpl* m_input = nullptr;
    InputRegionController* m_inputRegion = nullptr;

    OverlayWindow* m_overlay = nullptr;         // 仅放映期存在
    SidebarWidget* m_left = nullptr;
    SidebarWidget* m_right = nullptr;
    SidebarState* m_sidebarState = nullptr;     // 双侧边栏共享状态（单一数据源）
    CollabReceiver* m_collab = nullptr;         // ClassIsland 课程预设接收器（只缓存，不进 UI）

    lp::InkMode m_mode = lp::InkMode::None;
    int m_page = 0;
    QRect m_clientRect;                         // 放映客户区（全局屏幕坐标）
    bool m_uiAlive = false;
    bool m_serviceEnabled = true;               // 设置页服务开关（默认开启）
    qreal m_dpr = 1.0;                          // 已下发给渲染/输入侧的 DPR（变化检测用）
    QTimer* m_keepTopTimer = nullptr;           // 放映期保顶兜底（仅放映期运行）
    // 双侧边栏同一次状态变化会各发一次 interactiveGeometryChanged：
    // 用一个待执行标记把同一轮内的多次请求合并成一次重排（少一半 XShape 往返）
    bool m_interactiveLayoutPending = false;

    // —— 设置界面状态缓存 ——
    AddonStatusView m_addonView;                // 映射后的展示视图
    bool m_addonResultReady = false;            // false → 主页显示「检测中」
    CollabInstallView m_collabView;             // ClassIsland 插件安装状态视图
    bool m_collabResultReady = false;           // false → 卡片显示「检测中」
    QElapsedTimer m_uptime;                     // 进程运行时长
};

} // namespace lp
