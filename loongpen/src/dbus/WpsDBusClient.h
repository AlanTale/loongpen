#pragma once
// ============================================================================
// WpsDBusClient.h —— WPS D-Bus 客户端封装（Task2 内部组件，非对外契约）
//
// WPS Office Linux 版没有稳定公开的 D-Bus 规范，不同版本/发行版注册的
// 服务名、对象路径、接口名、属性名、方法名、信号名都可能不同。
// 因此本封装把全部名字做成候选常量表，逐个探测/尝试，任一可用即认定成功：
//   - probe(timeoutMs)：检查候选服务是否已注册 + 用一次带超时的
//     Properties.GetAll 验证 path/iface 组合可用。
//   - callAnyMethod：候选方法名逐个同步调用（300ms 超时）。
//   - asyncQueryProperty：候选属性名逐个异步查询
//     （QDBusPendingCall + QDBusPendingCallWatcher，300ms 超时）。
//   - connectCandidateSignals：候选信号名逐个 connect（不指定签名，
//     任意参数签名都匹配，槽内自行解析参数）。
//
// 所有 D-Bus 调用均带超时并按错误回包判定失败（Qt6 已移除 QDBusException
// 异常机制），WPS 退出/无响应不崩溃。
// 仅在主线程使用（与 WpsMonitorImpl 同线程）。
// ============================================================================

#include <QObject>
#include <QElapsedTimer>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantList>
#include <QVector>
#include <QDBusPendingCallWatcher>

#include <functional>

class QDBusServiceWatcher;

namespace lp {

class WpsDBusClient : public QObject {
    Q_OBJECT
public:
    // 属性查询 tag（调用方自定义语义，透传回 queryFinished）
    enum PropertyTag { TagState = 0, TagPage = 1 };

    explicit WpsDBusClient(QObject* parent = nullptr);
    ~WpsDBusClient() override;

    // ---- 候选名表（供监控器复用） ----
    static const QStringList& serviceNames();          // 候选服务名
    static const QStringList& objectPaths();           // 候选对象路径
    static const QStringList& interfaceNames();        // 候选接口名
    static const QStringList& statePropertyNames();    // 候选状态属性名
    static const QStringList& pagePropertyNames();     // 候选页码属性名
    static const QStringList& pageSignalNames();       // 候选页码信号名
    static const QStringList& stateSignalNames();      // 候选状态信号名
    static const QStringList& nextPageMethods();       // 候选"下一页"方法名
    static const QStringList& prevPageMethods();       // 候选"上一页"方法名
    static const QStringList& exitSlideshowMethods();  // 候选"结束放映"方法名

    // 探测：逐个候选服务检查 isServiceRegistered，再对 path×iface 组合
    // 用 Properties.GetAll 做一次带超时的调用验证；总预算 timeoutMs。
    // 成功后记住 service/path/iface 并启动 Owner 变化监视。
    // 【会阻塞调用线程】仅限启动期（事件循环/UI 尚未开始时）使用；
    // 运行期一律用 probeAsync，避免 GUI 线程被 D-Bus 卡顿拖住。
    bool probe(int timeoutMs = 300);

    // 异步探测：非阻塞，内部用 QDBusPendingCallWatcher 逐候选推进，
    // 总预算 timeoutMs。完成后在【主线程】回调 done(ok)（ok=true 时已记住
    // service/path/iface 并建立 Owner 监视，可直接 switchToDBusMode）。
    // 同一时刻只允许一轮；重复调用会立即回调 done(false)。
    void probeAsync(int timeoutMs, std::function<void(bool)> done);
    bool probePending() const { return m_probeBusy; }

    bool isValid() const { return !m_service.isEmpty(); }
    QString serviceName() const { return m_service; }
    QString statePropertyName() const { return m_resolvedStateProp; }
    // 已解析的页码属性名（空 = 无可用属性源）。调用方据此判断"属性源是否可用"：
    // 可用时页码以属性为准（已按物理页语义优先取值），信号只作即时刷新触发。
    QString pagePropertyName() const { return m_resolvedPageProp; }

    // 物理页语义判定（属性名与信号名共用）。
    // 候选表里的 PageIndex / PageIndexChanged 是**页内动画步进**语义：播放一次
    // 动画它就 +1。这类来源不得作为"权威真实页码"——否则外部进程又会把动画
    // 误判成翻页（即本次重构要根除的缺陷）。调用方应先过本判定再采纳页码。
    static bool isPhysicalPageSource(const QString& name);

    // 同步调用候选方法名（逐个尝试，任一成功即返回 true；300ms 超时）
    bool callAnyMethod(const QStringList& methods,
                       const QVariantList& args = QVariantList(),
                       int timeoutMs = 300);

    // 异步属性查询：对候选属性名逐个发 PendingCall（300ms 超时），
    // 本轮全部完成后经 queryFinished(tag, ok, value) 汇报
    // （ok = 任一候选成功；取值按候选表优先级，不按回包先后；
    //  解析成功后记住最优属性名，后续只查它）。
    // 同一 tag 上一轮未结束时本次请求直接忽略（防抖）。
    // 连续多轮"候选属性全部不存在"（接口可读但属性缺失）时进入退避窗口，
    // 窗口内同样直接返回 false —— 避免按节拍持续发起必然失败的调用。
    // 发起异步属性查询；返回是否**真的发出了请求**：
    // 上一轮未结束（busy）/接口不可用/候选表为空/全部发起失败时返回 false。
    // 调用方据此决定是否推进"本次查询发起时刻"（见 WpsMonitorImpl::requestPageRefresh）
    bool asyncQueryProperty(int tag);

    // 连接候选信号（不指定签名 → 任意参数签名都匹配）：
    // 页码类信号 → receiver 的 pageSlot，状态类信号 → receiver 的 stateSlot。
    // stateSlot 传 nullptr 表示**不连接状态类信号**（放映判定只认 WPS 加载项，
    // D-Bus 状态不再参与，见 src/wps/WpsMonitorImpl.h）。
    void connectCandidateSignals(QObject* receiver,
                                 const char* pageSlot,
                                 const char* stateSlot);

signals:
    // 内部信号（模块内使用，非 WpsMonitor 对外契约）
    void queryFinished(int tag, bool ok, const QVariant& value);
    void serviceOwnerLost();  // 探测到的服务已从总线注销

private slots:
    void onQueryFinished(QDBusPendingCallWatcher* w);
    void onServiceOwnerChanged(const QString& name,
                               const QString& oldOwner,
                               const QString& newOwner);

private:
    struct SignalBind {           // 已建立的 D-Bus 信号匹配（用于清理）
        QString name;
        QObject* receiver;
        QString slot;
    };

    void teardown();
    void finishTagRound(int tag);

    // —— 异步探测状态机（仅主线程）——
    void probeStepService();   // 检查下一个候选服务是否已注册
    void probeStepIface();     // 对当前服务逐个 path×iface 发 GetAll
    void finishProbe(bool ok); // 收尾：成功则落状态并建 Owner 监视，最后回调
    int probeRemainMs() const; // 剩余预算（<=0 表示已耗尽）

    QString m_service;            // 探测成功的服务名（空 = 未探测成功）
    QString m_path;               // 探测成功的对象路径
    QString m_iface;              // 探测成功的接口名
    QString m_resolvedStateProp;  // 已验证可用的状态属性名（空 = 未解析）
    QString m_resolvedPageProp;   // 已验证可用的页码属性名（空 = 未解析）
    QDBusServiceWatcher* m_watcher = nullptr;  // 服务 Owner 变化监视
    QVector<SignalBind> m_signalBinds;         // 已连接的信号绑定

    QHash<int, bool> m_busy;       // tag → 上一轮查询是否进行中
    QHash<int, int> m_remaining;   // tag → 本轮未完成的 pending call 数
    QHash<int, bool> m_anyOk;      // tag → 本轮是否有候选成功
    QHash<int, QVariant> m_value;  // tag → 本轮【优先级最高】的成功值
    // tag → 该值的候选表优先级（索引越小越优先）。候选是全名并发发起的，
    // 回包顺序不确定，必须按语义优先级取值而非"谁先到用谁"——否则动画步进
    // 类属性（如 PageIndex）可能抢先于物理页属性（如 SlideIndex）被采用，
    // 页码就跟着页内动效走。
    QHash<int, int> m_valuePriority;
    // 全失败轮次退避：接口存在但候选属性一个都不存在时（WPS 只暴露了部分属性），
    // 每个节拍都会并发发起 N 个必然失败的 Get 调用（状态+页码合计约 60 次/秒），
    // 既浪费总线又占用 GUI 线程事件循环。连续全失败达阈值后按固定间隔重试。
    QHash<int, int> m_failedRounds;   // tag → 连续"整轮无任何候选成功"的次数
    QHash<int, qint64> m_nextQueryMs; // tag → 退避到期时刻（0=无退避）
    int m_generation = 0;          // 轮次代号：teardown 时递增，旧 watcher 回调据此作废丢弃

    // 异步探测状态（仅主线程访问）
    bool m_probeBusy = false;
    int m_probeGen = 0;           // 轮次代号：超时放弃后旧 watcher 回调据此作废
    QElapsedTimer m_probeClock;
    int m_probeTimeoutMs = 300;
    int m_probeServiceIdx = 0;
    int m_probePathIdx = 0;
    int m_probeIfaceIdx = 0;
    QString m_probeSvc;           // 当前正在验证的候选服务
    QString m_probePath;          // 验证通过的对象路径
    QString m_probeIface;         // 验证通过的接口名
    std::function<void(bool)> m_probeDone;

    // 候选名在对应候选表中的优先级（未命中返回 INT_MAX）
    static int propPriority(int tag, const QString& name);
};

} // namespace lp
