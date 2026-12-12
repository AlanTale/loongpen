// ============================================================================
// PageTracker.cpp —— 独立页码变化检测模块实现
// 设计取舍与规则说明见头文件。
// ============================================================================

#include "wps/PageTracker.h"

#include "common/DebugLog.h"

#include <QDateTime>

namespace lp {
namespace {

// 页码合法性上限：与 WpsMonitorImpl 的 D-Bus 伪造值防护同源
constexpr int kMaxPageNo = 1000000;

// 权威页码"新鲜度"窗口：心跳间隔 1s，留 3 倍余量（与 WpsBridge 的 kOnlineMs 同量级）。
// 加载项桥与 D-Bus 真页码共用该窗口（见 beginSession）。
constexpr qint64 kAuthoritativePageFreshMs = 3000;

qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

} // namespace

PageTracker::PageTracker(QObject* parent) : QObject(parent) {}

void PageTracker::setBridgeOnline(bool online)
{
    if (m_bridgeOnline == online)
        return;
    m_bridgeOnline = online;
    LP_DEBUG("WPS", "页码来源：%s", sourceDescription().toUtf8().constData());
}

void PageTracker::markDBusLost()
{
    if (!m_dbusValid)
        return;
    m_dbusValid = false;
    LP_DEBUG("WPS", "页码来源：%s", sourceDescription().toUtf8().constData());
}

QString PageTracker::sourceDescription() const
{
    if (m_bridgeOnline && m_dbusValid)
        return QStringLiteral("WPS 加载项桥 + D-Bus 真页码");
    if (m_bridgeOnline)
        return QStringLiteral("WPS 加载项桥");
    if (m_dbusValid)
        return QStringLiteral("D-Bus 真页码");
    return QStringLiteral("无（翻页时批注页不会跟随，等待 WPS 侧接口就绪）");
}

QString PageTracker::sourceShortName() const
{
    if (m_bridgeOnline)
        return QStringLiteral("加载项桥");
    if (m_dbusValid)
        return QStringLiteral("D-Bus");
    return QStringLiteral("无");
}

void PageTracker::resetSession()
{
    // 会话边界（退出放映 / 进程启动）：D-Bus 有效性重新判定；页码复位为 0
    // 并强制发布一次；同时作废权威页码新鲜度 —— 否则"退出后 3s 内重新进入放映
    // 且起始页恰好等于上次页码"时，beginSession 会误判为"本会话已确认"而
    // 不发布，AppController 侧（destroyUi 已复位为 0）与这里长期不一致。
    m_dbusValid = false;
    m_lastAuthoritativeMs = 0;
    m_page = 0;
    // 总页数随会话作废，下次放映由桥重新上报；通知观察者归零，
    // 避免其缓存值（totalPages() 已变 0）与收到的信号长期不一致
    const bool hadTotal = m_totalPages != 0;
    m_totalPages = 0;
    m_lastPublished = -1;
    publish(0, QStringLiteral("session"));
    if (hadTotal)
        emit totalPagesConfirmed(0);
}

void PageTracker::beginSession()
{
    // 进入放映：若任一权威来源（加载项桥 / D-Bus 真页码）刚刚确认过真实页码
    //（典型时序：WPS 的 begin/slideNext 事件、或 D-Bus 页码查询先于本工具的
    // 全屏检测到达），保留该页码并直接返回。
    // AppController 侧此刻的 m_page 正是该值（publish 已同步过），createUi 会
    // 用它提交 PageSwitch，因此不发布也不会不一致。
    // 只用 D-Bus 的环境同样生效：旧实现只认桥页码，这类环境每次进入放映都会
    // 先回落页 0，教师随即书写的笔迹落到不存在的页 0（WPS 页码从 1 起）。
    const bool freshAuthoritativePage =
        (m_bridgeOnline || m_dbusValid) && m_lastAuthoritativeMs != 0
        && nowMs() - m_lastAuthoritativeMs <= kAuthoritativePageFreshMs;
    if (freshAuthoritativePage) {
        LP_DEBUG("PAGE", "进入放映：保留已确认的页 %d（%s，不回落页 0）",
                 m_page, sourceDescription().toUtf8().constData());
        return;
    }
    // 无新鲜权威页码：与退出路径同样复位为页 0 并发布一次
    m_page = 0;
    m_lastPublished = -1;
    publish(0, QStringLiteral("session"));
}

void PageTracker::onBridgeEvent(const lp::BridgeEvent& ev)
{
    // 总页数（WPS 官方 Slides.Count）先于页码处理：它不依赖"是否翻页"，
    // 任何一条带 total 的上报（心跳/begin/slideNext/buildNext）都可刷新。
    updateTotalPages(ev.totalPages, QStringLiteral("wps-addon"));

    switch (ev.type) {
    case BridgeEventType::BuildNext:
        // 页内动画步进：只留痕，绝不改变页码（也不发布任何信号）
        LP_DEBUG("PAGE", "页内动画步进（页码保持 %d，单击索引=%d）",
                 m_page, ev.clickIndex);
        break;
    case BridgeEventType::SlideshowEnd:
        // 退出放映由 WpsMonitorImpl 的全屏状态机统一处理（resetSession）
        LP_DEBUG("PAGE", "桥报告 WPS 退出放映");
        break;
    case BridgeEventType::Heartbeat:
    case BridgeEventType::SlideshowBegin:
    case BridgeEventType::SlideNext:
        // 一律以负载里的真实页码为准：页码没变就是没翻页（去抖在 publish 里）
        if (ev.page >= 0)
            submitAuthoritativePage(ev.page, QStringLiteral("wps-addon"));
        break;
    default:
        break;
    }
}

void PageTracker::submitAuthoritativePage(int page, const QString& source)
{
    if (page < 0 || page > kMaxPageNo) {
        LP_DEBUG("PAGE", "丢弃非法页码 %d（来源 %s）",
                 page, source.toUtf8().constData());
        return;
    }
    // 只约束两个权威来源；legacy-infer 是现场应急开关的本地推算，不做此限制。
    const bool authoritativeSource = (source == QLatin1String("wps-addon")
                                      || source == QLatin1String("dbus"));
    // D-Bus 在编辑态同样按节拍轮询页码属性，未放映时常见读数为 0。0 不是
    // WPS 合法物理页（SlideIndex 从 1 起），若采纳会刷新权威页码新鲜度，
    // 进入放映时 beginSession 会把 0 当作"已确认起始页"保留，教师立即书写的
    // 笔迹落到不存在的页 0。加载项来源不在此列：其 0 与会话起点（页 0）同义，
    // 且 WPS 真机 begin/slideNext 必带真实页码（>=1）。
    // legacy-infer 是本地应急推算，仍允许 0（首页"上一页"的钳位结果）。
    if (source == QLatin1String("dbus") && page < 1) {
        LP_DEBUG("PAGE", "丢弃 D-Bus 编辑态占位页码 %d", page);
        return;
    }
    // 与已确认总页数交叉校验：WPS 的 SlideIndex 是 1 起、且不会超过
    // Slides.Count。越界值只可能来自异常上报（加载项读到半切换态）或被
    // 伪造的回环事件——若采纳，批注会被切到一个不存在的页（当前页笔迹
    // 瞬间"消失"，且此后要等下一次真实翻页才回来）。
    if (authoritativeSource && m_totalPages > 0
        && (page < 1 || page > m_totalPages)) {
        LP_DEBUG("PAGE", "丢弃超出总页数范围（1~%d）的页码 %d（来源 %s）",
                 m_totalPages, page, source.toUtf8().constData());
        return;
    }
    if (source == QLatin1String("dbus"))
        m_dbusValid = true;
    if (source == QLatin1String("dbus") || source == QLatin1String("wps-addon"))
        m_lastAuthoritativeMs = nowMs();   // 权威页码新鲜度（beginSession 判定用）
    publish(page, source);
}

void PageTracker::updateTotalPages(int total, [[maybe_unused]] const QString& source)
{
    // -1 = 本次未提供（加载项读不到 Slides.Count）；越界值一律丢弃（与页码
    // 同源的伪造值防护）。仅在**值变化**时发布，避免每秒心跳重复发信号。
    if (total <= 0 || total > kMaxPageNo || total == m_totalPages)
        return;
    m_totalPages = total;
    LP_DEBUG("PAGE", "总页数 → %d（来源 %s）",
             total, source.toUtf8().constData());
    emit totalPagesConfirmed(total);
}

void PageTracker::publish(int page, [[maybe_unused]] const QString& source)
{
    m_page = page;
    if (page == m_lastPublished)
        return;   // 同一页的重复上报（心跳/动画步进）：不发布，批注状态零变更
    m_lastPublished = page;
    LP_DEBUG("PAGE", "确认真实翻页 → %d（来源 %s）",
             page, source.toUtf8().constData());
    emit pageConfirmed(page);
}

} // namespace lp
