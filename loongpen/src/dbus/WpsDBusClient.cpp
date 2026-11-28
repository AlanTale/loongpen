// ============================================================================
// WpsDBusClient.cpp —— WPS D-Bus 客户端封装（Task2 内部组件）
//
// 设计要点：
//   1. 候选表驱动：服务名/路径/接口/属性/方法/信号全部逐个尝试。
//   2. 探测预算：probe() 总耗时受 timeoutMs 限制（默认 300ms）；
//      GetAll 对错误 path/iface 会立即返回 D-Bus 错误（非超时），开销极小。
//   3. 所有调用 300ms 超时 + try/catch（QDBusException），任何异常不外抛。
//   4. 异步查询：QDBusPendingCall + QDBusPendingCallWatcher，结果经
//      queryFinished 汇报；同一 tag 防抖（上一轮未结束则忽略新请求）。
// ============================================================================

#include "dbus/WpsDBusClient.h"

#include "common/DebugLog.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusPendingCall>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QDBusVariant>
#include <QDateTime>
#include <QElapsedTimer>
#include <QStringList>

#include <climits>
#include <limits>

// 说明：Qt6 移除了 QtDBus 异常机制（QDBusException）与 call() 的 CallMode
// 重载 —— 错误经 ErrorMessage 回包/ isError() 返回，本文件统一按回包判定。

namespace lp {
namespace {

// 单次 D-Bus 调用超时（毫秒）
constexpr int kCallTimeoutMs = 300;
// 候选属性整轮全失败后的退避：连续 kFailRounds 轮无任何候选成功，则暂停
// 该 tag 的查询 kFailBackoffMs，之后重试一次（成功即恢复正常节拍）。
constexpr int kFailRounds = 3;
constexpr qint64 kFailBackoffMs = 5000;

qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

// initializer_list → QStringList 便捷构造
QStringList makeList(std::initializer_list<const char*> items)
{
    QStringList out;
    out.reserve(static_cast<int>(items.size()));
    for (const char* s : items)
        out << QString::fromLatin1(s);
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// 候选名表（WPS Linux 版 D-Bus 无稳定公开规范）
// ---------------------------------------------------------------------------

const QStringList& WpsDBusClient::serviceNames()
{
    // 不同版本/发行版的 WPS 在 session bus 上注册的服务名不同
    static const QStringList s = makeList({
        "org.wpsoffice.presentation",
        "cn.wps.wpsoffice",
        "com.wps.Office",
        "org.wps.Office",
        "cn.wps.Office",
        "com.wpsoffice.presentation",
        "cn.wps.wpsoffice.presentation",
    });
    return s;
}

const QStringList& WpsDBusClient::objectPaths()
{
    static const QStringList s = makeList({
        "/org/wpsoffice/presentation",
        "/org/wpsoffice/present",
        "/com/wps/office/present",
        "/com/wps/office/presentation",
        "/cn/wps/wpsoffice/presentation",
        "/cn/wps/wpsoffice",
        "/org/wps/presentation",
        "/wps/presentation",
    });
    return s;
}

const QStringList& WpsDBusClient::interfaceNames()
{
    static const QStringList s = makeList({
        "org.wpsoffice.presentation",
        "cn.wps.wpsoffice.presentation",
        "com.wps.Office",
        "org.wps.Office",
        "cn.wps.wpsoffice",
        "com.wpsoffice.presentation",
    });
    return s;
}

const QStringList& WpsDBusClient::statePropertyNames()
{
    static const QStringList s = makeList({
        "State",
        "SlideState",
        "SlideshowState",
        "PlayState",
        "Playing",
        "IsPlaying",
        "FullScreen",
        "Fullscreen",
        "PresentationState",
    });
    return s;
}

const QStringList& WpsDBusClient::pagePropertyNames()
{
    // 【顺序即优先级】物理页语义在前，动画步进语义在后：
    // WPS 放映中"下一步"可能是页内动效，部分版本会用 PageIndex 之类的属性
    // 上报步进序号；若该属性抢先被采用，页码就跟着动效走（每个动作一页）。
    // 这里按"明确物理页 → 通用页 → 步进"排列，选取时按索引取最优。
    static const QStringList s = makeList({
        "SlideNumber",   // 幻灯片序号（物理页）
        "SlideIndex",    // 幻灯片索引（物理页）
        "SlideNo",
        "CurrentSlide",
        "PageNumber",
        "CurrentPage",
        "CurPage",
        "Page",
        "PageIndex",     // 可能为页内步进序号：最低优先级
    });
    return s;
}

const QStringList& WpsDBusClient::pageSignalNames()
{
    static const QStringList s = makeList({
        "PageChanged",
        "SlideChanged",
        "SlideIndexChanged",
        "CurrentPageChanged",
        "PageIndexChanged",
    });
    return s;
}

const QStringList& WpsDBusClient::stateSignalNames()
{
    static const QStringList s = makeList({
        "StateChanged",
        "SlideStateChanged",
        "SlideshowEntered",
        "SlideshowExited",
        "PlayStateChanged",
        "PresentationStateChanged",
        "SlideshowStart",
        "SlideshowEnd",
    });
    return s;
}

const QStringList& WpsDBusClient::nextPageMethods()
{
    static const QStringList s = makeList({
        "GotoNextPage",
        "NextPage",
        "Next",
        "NextSlide",
        "GotoNextSlide",
        "SlideNext",
        "PresentationNext",
    });
    return s;
}

const QStringList& WpsDBusClient::prevPageMethods()
{
    static const QStringList s = makeList({
        "GotoPrevPage",
        "PrevPage",
        "PreviousPage",
        "Previous",
        "Prev",
        "PrevSlide",
        "GotoPrevSlide",
        "SlidePrev",
    });
    return s;
}

const QStringList& WpsDBusClient::exitSlideshowMethods()
{
    static const QStringList s = makeList({
        "ExitSlideshow",
        "EndShow",
        "ExitShow",
        "EndSlideShow",
        "StopSlideshow",
        // 刻意不列入通用名 Exit/Close：它们在部分接口上可能是"关闭文档/退出
        // 应用"的语义，一旦命中就会造成未保存数据丢失，与"结束放映"不等价。
        // 去掉它们只会让本路径降级到 XTEST Esc（同样能结束放映），不损失能力。
    });
    return s;
}

// 候选名在候选表中的优先级（索引越小越优先；未命中视为最低）
int WpsDBusClient::propPriority(int tag, const QString& name)
{
    const QStringList& names = (tag == TagState) ? statePropertyNames()
                                                 : pagePropertyNames();
    const int idx = names.indexOf(name);
    return idx < 0 ? std::numeric_limits<int>::max() : idx;
}

bool WpsDBusClient::isPhysicalPageSource(const QString& name)
{
    // 显式列举"步进语义"名，不依赖候选表顺序（表顺序可能被调整）。
    // 注意：若日后向 pagePropertyNames()/pageSignalNames() 增加新的步进语义
    // 候选名，必须同步加入本表，否则会被当成物理页采纳。
    static const QStringList kSteppingNames = makeList({
        "PageIndex",          // 候选页码属性表末位
        "PageIndexChanged",   // 候选页码信号表末位
    });
    return !name.isEmpty() && !kSteppingNames.contains(name);
}

// ---------------------------------------------------------------------------
// 构造 / 析构
// ---------------------------------------------------------------------------

WpsDBusClient::WpsDBusClient(QObject* parent) : QObject(parent) {}

WpsDBusClient::~WpsDBusClient()
{
    teardown();
}

// ---------------------------------------------------------------------------
// 探测
// ---------------------------------------------------------------------------

bool WpsDBusClient::probe(int timeoutMs)
{
    teardown();

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        LP_DEBUG("WPS", "dbus: session bus not connected");
        return false;
    }

    QElapsedTimer clock;
    clock.start();

    for (const QString& svc : serviceNames()) {
        // 总预算覆盖服务枚举段：NameHasOwner 逐服务 150ms×7 服务若不受
        // 预算约束，dbus-daemon 卡顿时 GUI 最坏阻塞 ~1s（轮询模式每 10s
        // 重探一次，形成周期性卡顿尖峰）
        if (clock.elapsed() >= timeoutMs) {
            LP_DEBUG("WPS", "dbus probe budget exhausted");
            return false;
        }
        // 第一步：检查候选服务是否已在 session bus 注册。
        // 用显式短超时的 NameHasOwner 调用而非 isServiceRegistered()：
        // 后者走连接默认超时（25s），dbus-daemon 卡顿时会阻塞 GUI 线程
        //（轮询模式每 10s 重试一次 probe，长阻塞会造成周期性卡顿尖峰）
        const int svcRemain = static_cast<int>(timeoutMs - clock.elapsed());
        const bool registered = [ &bus, &svc, svcRemain ]() {
            QDBusMessage msg = QDBusMessage::createMethodCall(
                QStringLiteral("org.freedesktop.DBus"),
                QStringLiteral("/org/freedesktop/DBus"),
                QStringLiteral("org.freedesktop.DBus"),
                QStringLiteral("NameHasOwner"));
            msg.setArguments(QVariantList{svc});
            const QDBusMessage reply = bus.call(msg, QDBus::Block,
                                                qMin(150, svcRemain));
            return reply.type() == QDBusMessage::ReplyMessage
                   && reply.arguments().value(0).toBool();
        }();
        if (!registered)
            continue;
        LP_DEBUG("WPS", "dbus: probing registered service %s",
                 svc.toUtf8().constData());

        // 第二步：path × iface 组合逐个用 Properties.GetAll 验证
        for (const QString& path : objectPaths()) {
            for (const QString& iface : interfaceNames()) {
                if (clock.elapsed() >= timeoutMs) {
                    LP_DEBUG("WPS", "dbus probe budget exhausted");
                    return false;  // 探测总预算耗尽
                }
                const int remain = static_cast<int>(timeoutMs - clock.elapsed());
                QDBusMessage msg = QDBusMessage::createMethodCall(
                    svc, path,
                    QStringLiteral("org.freedesktop.DBus.Properties"),
                    QStringLiteral("GetAll"));
                msg.setArguments(QVariantList{iface});
                QDBusMessage reply = bus.call(msg, QDBus::Block, qMin(150, remain));
                if (reply.type() == QDBusMessage::ReplyMessage) {
                    m_service = svc;
                    m_path = path;
                    m_iface = iface;
                    // 启动 Owner 变化 / 注销监视
                    m_watcher = new QDBusServiceWatcher(
                        m_service, bus,
                        QDBusServiceWatcher::WatchForOwnerChange
                            | QDBusServiceWatcher::WatchForUnregistration,
                        this);
                    connect(m_watcher,
                            &QDBusServiceWatcher::serviceOwnerChanged,
                            this, &WpsDBusClient::onServiceOwnerChanged);
                    LP_DEBUG("WPS",
                             "dbus probe ok: service=%s path=%s iface=%s",
                             svc.toUtf8().constData(),
                             path.toUtf8().constData(),
                             iface.toUtf8().constData());
                    return true;
                }
            }
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// 异步探测（运行期唯一入口，绝不阻塞 GUI 线程）
//
// 与同步 probe 的候选顺序完全一致，只是把每一步改成 QDBusPendingCallWatcher
// 驱动：dbus-daemon 卡顿/无响应时，GUI 线程继续处理输入与重绘，最多是这一轮
// 探测超时放弃（等下一个 10s 节拍）。
// ---------------------------------------------------------------------------

int WpsDBusClient::probeRemainMs() const
{
    return m_probeTimeoutMs - static_cast<int>(m_probeClock.elapsed());
}

void WpsDBusClient::probeAsync(int timeoutMs, std::function<void(bool)> done)
{
    if (m_probeBusy) {
        // 同一时刻只允许一轮：调用方（10s 节流）正常不会走到这里
        if (done)
            done(false);
        return;
    }
    teardown();   // 与同步 probe 一致：先清旧状态（主线程）
    if (!QDBusConnection::sessionBus().isConnected()) {
        LP_DEBUG("WPS", "dbus(async): session bus not connected");
        if (done)
            done(false);
        return;
    }
    m_probeBusy = true;
    ++m_probeGen;
    m_probeDone = std::move(done);
    m_probeTimeoutMs = timeoutMs > 0 ? timeoutMs : 300;
    m_probeClock.start();
    m_probeServiceIdx = 0;
    m_probePathIdx = 0;
    m_probeIfaceIdx = 0;
    m_probeSvc.clear();
    m_probePath.clear();
    m_probeIface.clear();
    probeStepService();
}

void WpsDBusClient::probeStepService()
{
    if (!m_probeBusy)
        return;
    const QStringList svcs = serviceNames();
    if (m_probeServiceIdx >= svcs.size()) {
        finishProbe(false);
        return;
    }
    const int remain = probeRemainMs();
    if (remain <= 0) {
        LP_DEBUG("WPS", "dbus(async): probe budget exhausted");
        finishProbe(false);
        return;
    }
    const QString svc = svcs.at(m_probeServiceIdx);
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.DBus"),
        QStringLiteral("/org/freedesktop/DBus"),
        QStringLiteral("org.freedesktop.DBus"),
        QStringLiteral("NameHasOwner"));
    msg.setArguments(QVariantList{svc});
    auto* w = new QDBusPendingCallWatcher(
        QDBusConnection::sessionBus().asyncCall(msg, qMin(150, remain)), this);
    const int gen = m_probeGen;
    connect(w, &QDBusPendingCallWatcher::finished, this,
            [this, w, svc, gen](QDBusPendingCallWatcher*) {
                w->deleteLater();
                if (!m_probeBusy || gen != m_probeGen)
                    return;   // 本轮已超时放弃：旧回调作废
                const bool registered =
                    !w->isError() && w->reply().arguments().value(0).toBool();
                if (!registered) {
                    ++m_probeServiceIdx;
                    probeStepService();
                    return;
                }
                m_probeSvc = svc;
                m_probePathIdx = 0;
                m_probeIfaceIdx = 0;
                probeStepIface();
            });
}

void WpsDBusClient::probeStepIface()
{
    if (!m_probeBusy)
        return;
    const QStringList paths = objectPaths();
    const QStringList ifaces = interfaceNames();
    if (m_probePathIdx >= paths.size()) {
        ++m_probeServiceIdx;   // 该服务所有 path/iface 都不通：换下一个服务
        probeStepService();
        return;
    }
    if (m_probeIfaceIdx >= ifaces.size()) {
        ++m_probePathIdx;
        m_probeIfaceIdx = 0;
        probeStepIface();
        return;
    }
    const int remain = probeRemainMs();
    if (remain <= 0) {
        LP_DEBUG("WPS", "dbus(async): probe budget exhausted");
        finishProbe(false);
        return;
    }
    const QString path = paths.at(m_probePathIdx);
    const QString iface = ifaces.at(m_probeIfaceIdx);
    QDBusMessage msg = QDBusMessage::createMethodCall(
        m_probeSvc, path, QStringLiteral("org.freedesktop.DBus.Properties"),
        QStringLiteral("GetAll"));
    msg.setArguments(QVariantList{iface});
    auto* w = new QDBusPendingCallWatcher(
        QDBusConnection::sessionBus().asyncCall(msg, qMin(150, remain)), this);
    const int gen = m_probeGen;
    connect(w, &QDBusPendingCallWatcher::finished, this,
            [this, w, path, iface, gen](QDBusPendingCallWatcher*) {
                w->deleteLater();
                if (!m_probeBusy || gen != m_probeGen)
                    return;   // 本轮已超时放弃：旧回调作废
                if (!w->isError()) {
                    m_probePath = path;
                    m_probeIface = iface;
                    finishProbe(true);
                    return;
                }
                ++m_probeIfaceIdx;
                probeStepIface();
            });
}

void WpsDBusClient::finishProbe(bool ok)
{
    if (!m_probeBusy)
        return;
    m_probeBusy = false;
    std::function<void(bool)> done = std::move(m_probeDone);
    m_probeDone = nullptr;
    if (ok && !m_probeSvc.isEmpty()) {
        m_service = m_probeSvc;
        m_path = m_probePath;
        m_iface = m_probeIface;
        // 启动 Owner 变化 / 注销监视（与同步 probe 同一行为）
        m_watcher = new QDBusServiceWatcher(
            m_service, QDBusConnection::sessionBus(),
            QDBusServiceWatcher::WatchForOwnerChange
                | QDBusServiceWatcher::WatchForUnregistration,
            this);
        connect(m_watcher, &QDBusServiceWatcher::serviceOwnerChanged,
                this, &WpsDBusClient::onServiceOwnerChanged);
        LP_DEBUG("WPS", "dbus async probe ok: service=%s path=%s iface=%s",
                 m_service.toUtf8().constData(), m_path.toUtf8().constData(),
                 m_iface.toUtf8().constData());
    }
    if (done)
        done(ok);
}

// ---------------------------------------------------------------------------
// 同步方法调用（候选表逐个尝试）
// ---------------------------------------------------------------------------

bool WpsDBusClient::callAnyMethod(const QStringList& methods,
                                  const QVariantList& args,
                                  int timeoutMs)
{
    if (!isValid())
        return false;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return false;

    for (const QString& method : methods) {
        QDBusMessage msg = QDBusMessage::createMethodCall(
            m_service, m_path, m_iface, method);
        msg.setArguments(args);
        QDBusMessage reply = bus.call(msg, QDBus::Block, timeoutMs);
        if (reply.type() == QDBusMessage::ReplyMessage) {
            LP_DEBUG("WPS", "dbus call ok: %s", method.toUtf8().constData());
            return true;
        }
        if (reply.type() == QDBusMessage::ErrorMessage) {
            // 错误回包（方法不存在/参数不符等）：尝试下一个候选方法名
            LP_DEBUG("WPS", "dbus call %s failed: %s",
                     method.toUtf8().constData(),
                     reply.errorMessage().toUtf8().constData());
            // WPS 无响应：不再逐个候选烧超时，避免 GUI 线程长时间阻塞。
            // 本地超时错误名：组织内超时为 TimeoutReached；对端未在超时内
            // 回包时 QtDBus 产生 NoReply（org.freedesktop.DBus.Error.NoReply）
            if (reply.errorName() == QLatin1String("org.freedesktop.DBus.Error.TimeoutReached") ||
                reply.errorName() == QLatin1String("org.freedesktop.DBus.Error.NoReply"))
                break;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// 异步属性查询
// ---------------------------------------------------------------------------

bool WpsDBusClient::asyncQueryProperty(int tag)
{
    if (!isValid()) {
        emit queryFinished(tag, false, QVariant());
        return false;
    }
    if (m_busy.value(tag, false)) {
        // 上一轮查询未结束（300ms 超时保护期内），忽略本次请求
        return false;
    }
    // 退避窗口内直接跳过（不发请求也不发 queryFinished）：
    // 接口可用但候选属性全部不存在时，按节拍重发只会产生成串必然失败的调用。
    const qint64 nextMs = m_nextQueryMs.value(tag, 0);
    if (nextMs != 0 && nowMs() < nextMs)
        return false;

    // 已解析出可用属性名时只查它；否则对候选表逐个发起
    QString resolved;
    QStringList names;
    if (tag == TagState) {
        resolved = m_resolvedStateProp;
        names = statePropertyNames();
    } else {
        resolved = m_resolvedPageProp;
        names = pagePropertyNames();
    }
    if (!resolved.isEmpty())
        names = QStringList{resolved};
    if (names.isEmpty()) {
        emit queryFinished(tag, false, QVariant());
        return false;
    }

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        emit queryFinished(tag, false, QVariant());
        return false;
    }

    m_busy[tag] = true;
    m_anyOk[tag] = false;
    m_value.remove(tag);
    m_valuePriority.remove(tag);
    m_remaining[tag] = names.size();

    const int generation = m_generation;   // 创建时捕获轮次代号，回调时校验
    for (const QString& prop : names) {
        QDBusMessage msg = QDBusMessage::createMethodCall(
            m_service, m_path,
            QStringLiteral("org.freedesktop.DBus.Properties"),
            QStringLiteral("Get"));
        msg.setArguments(QVariantList{m_iface, prop});
        QDBusPendingCall pc = bus.asyncCall(msg, kCallTimeoutMs);
        auto* watcher = new QDBusPendingCallWatcher(pc, this);
        watcher->setProperty("lpTag", tag);
        watcher->setProperty("lpProp", prop);
        watcher->setProperty("lpGen", generation);
        connect(watcher, &QDBusPendingCallWatcher::finished,
                this, &WpsDBusClient::onQueryFinished);
    }

    return true;   // 已发起：至少一个候选在途，本轮由 onQueryFinished 收口
}

void WpsDBusClient::onQueryFinished(QDBusPendingCallWatcher* w)
{
    const int tag = w->property("lpTag").toInt();
    const QString prop = w->property("lpProp").toString();

    // teardown 已开启新一轮（轮次代号不符）：本次回调属于上一轮残留的
    // in-flight watcher，只释放不触碰任何状态，否则会错减新一轮
    // m_remaining、重复发射 queryFinished、污染 m_value。
    if (w->property("lpGen").toInt() != m_generation) {
        w->deleteLater();
        return;
    }

    bool ok = false;
    QVariant value;
    QDBusPendingReply<QVariant> reply = *w;
    if (!reply.isError()) {
        QVariant v = reply.value();
        // Properties.Get 返回 D-Bus variant，解包出真实值
        if (v.canConvert<QDBusVariant>()) {
            const QDBusVariant dv = v.value<QDBusVariant>();
            if (dv.variant().isValid())
                v = dv.variant();
        }
        if (v.isValid()) {
            ok = true;
            value = v;
        }
    }
    w->deleteLater();

    if (ok) {
        // 按候选表优先级取值：并发发起的 N 个候选回包顺序不定，
        // 只保留优先级最高（语义最接近物理页/状态）的那个值。
        const int prio = propPriority(tag, prop);
        if (!m_anyOk.value(tag, false) || prio < m_valuePriority.value(tag, INT_MAX)) {
            m_value[tag] = value;
            m_valuePriority[tag] = prio;
            // 记住可用属性名（最高优先级者），后续只查这一个
            if (tag == TagState)
                m_resolvedStateProp = prop;
            else
                m_resolvedPageProp = prop;
        }
        m_anyOk[tag] = true;
    }

    const int remain = m_remaining.value(tag, 1) - 1;
    m_remaining[tag] = remain;
    if (remain <= 0)
        finishTagRound(tag);
}

void WpsDBusClient::finishTagRound(int tag)
{
    m_busy[tag] = false;
    m_remaining.remove(tag);
    const bool anyOk = m_anyOk.value(tag, false);
    const QVariant value = anyOk ? m_value.value(tag) : QVariant();
    m_anyOk.remove(tag);
    m_value.remove(tag);
    m_valuePriority.remove(tag);

    // 整轮全失败计数与退避：连续 kFailRounds 轮无候选成功时暂停该 tag 的查询，
    // 到期后再试一轮（WPS 版本升级后新增属性时能自动恢复）。
    if (anyOk) {
        m_failedRounds.remove(tag);
        m_nextQueryMs.remove(tag);
    } else {
        const int fails = m_failedRounds.value(tag, 0) + 1;
        m_failedRounds[tag] = fails;
        if (fails >= kFailRounds) {
            m_nextQueryMs[tag] = nowMs() + kFailBackoffMs;
            LP_DEBUG("WPS", "dbus tag=%d 连续 %d 轮无可用属性，暂停查询 %lld ms",
                     tag, fails, static_cast<long long>(kFailBackoffMs));
        }
    }

    // 已解析属性名本轮全部失败：清空解析结果，让下一轮回到"候选表全量探测"。
    // 否则后续每轮都只查这个已失效的属性名 —— 该 tag 永远失败且不再恢复，
    // 页码来源会静默死亡（调用方仍以为 D-Bus 可用），只能等整条链路降级。
    if (!anyOk) {
        if (tag == TagState && !m_resolvedStateProp.isEmpty()) {
            LP_DEBUG("WPS", "dbus state 属性 '%s' 查询失败，回退到候选探测",
                     m_resolvedStateProp.toUtf8().constData());
            m_resolvedStateProp.clear();
        } else if (tag == TagPage && !m_resolvedPageProp.isEmpty()) {
            LP_DEBUG("WPS", "dbus page 属性 '%s' 查询失败，回退到候选探测",
                     m_resolvedPageProp.toUtf8().constData());
            m_resolvedPageProp.clear();
        }
    }
    emit queryFinished(tag, anyOk, value);
}

// ---------------------------------------------------------------------------
// 候选信号连接（不指定签名 → 任意参数签名都匹配）
// ---------------------------------------------------------------------------

void WpsDBusClient::connectCandidateSignals(QObject* receiver,
                                            const char* pageSlot,
                                            const char* stateSlot)
{
    if (!isValid() || receiver == nullptr)
        return;
    QDBusConnection bus = QDBusConnection::sessionBus();
    int okCount = 0;

    for (const QString& name : pageSignalNames()) {
        if (bus.connect(m_service, m_path, m_iface, name, receiver, pageSlot)) {
            m_signalBinds.push_back({name, receiver,
                                     QString::fromLatin1(pageSlot)});
            ++okCount;
        }
    }
    // stateSlot 为空表示"不连接状态类信号"（放映判定已改为只认 WPS 加载项）
    if (stateSlot) {
        for (const QString& name : stateSignalNames()) {
            if (bus.connect(m_service, m_path, m_iface, name, receiver, stateSlot)) {
                m_signalBinds.push_back({name, receiver,
                                         QString::fromLatin1(stateSlot)});
                ++okCount;
            }
        }
    }
    LP_DEBUG("WPS", "dbus signals connected: %d candidate(s)", okCount);
}

// ---------------------------------------------------------------------------
// 服务 Owner 变化
// ---------------------------------------------------------------------------

void WpsDBusClient::onServiceOwnerChanged(const QString& name,
                                          const QString& oldOwner,
                                          const QString& newOwner)
{
    Q_UNUSED(oldOwner);
    if (name == m_service && newOwner.isEmpty()) {
        // 探测到的服务已从总线注销（WPS 退出）
        LP_DEBUG("WPS", "dbus service vanished: %s",
                 name.toUtf8().constData());
        emit serviceOwnerLost();
    }
}

// ---------------------------------------------------------------------------
// 清理
// ---------------------------------------------------------------------------

void WpsDBusClient::teardown()
{
    // 递增轮次代号作废全部 in-flight watcher：其回调到达时发现代号不符，
    // 只 deleteLater 丢弃，不再触碰 m_busy/m_remaining/m_value 等状态
    ++m_generation;

    // 先断开先前建立的 D-Bus 信号匹配（此时 m_service/m_path/m_iface 尚未清空）
    if (!m_service.isEmpty()) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (bus.isConnected()) {
            for (const SignalBind& b : m_signalBinds) {
                bus.disconnect(m_service, m_path, m_iface, b.name,
                               b.receiver, b.slot.toLatin1().constData());
            }
        }
    }
    m_signalBinds.clear();

    if (m_watcher) {
        m_watcher->deleteLater();
        m_watcher = nullptr;
    }
    m_service.clear();
    m_path.clear();
    m_iface.clear();
    m_resolvedStateProp.clear();
    m_resolvedPageProp.clear();
    m_busy.clear();
    m_remaining.clear();
    m_anyOk.clear();
    m_value.clear();
    m_valuePriority.clear();
    m_failedRounds.clear();
    m_nextQueryMs.clear();
}

} // namespace lp
