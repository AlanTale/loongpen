#pragma once
// ============================================================================
// PageTracker.h —— 独立页码变化检测模块（"真实翻页"的唯一判定者）
//
// 职责边界（只做一件事）：
//   汇总所有**权威页码来源**，判定是否发生了真实翻页，并通过 pageConfirmed
//   对外发布。页内动画步进、以及任何未经确认的页码变化，一律不发布。
//
// 权威来源（二者任一即可）：
//   1. WPS 加载项桥（首选，onBridgeEvent）：WPS 官方演示事件。
//      `SlideShowWindow.View.Slide.SlideIndex` 是**物理页页码**，
//      而 `SlideShowNextClick`（页内单击动画）不会改变它 —— 官方语义本身就把
//      "页"与"动画"区分开了，无需任何推断。
//   2. D-Bus 真页码（兜底，submitAuthoritativePage(..., "dbus")）：
//      WPS 版本暴露了页码属性时。
//
// 核心规则一：**页码相同就不发布**。这一条同时兑现两个需求：
//   - 页内动画步进（桥只上报 buildNext / 页码不变）→ 批注状态零变更；
//   - 侧边栏点了"下一页"但 WPS 只播了动画 → 批注状态零变更
//     （原缺陷：旧实现无条件把页码 +1，导致当前页批注整片消失）。
//
// 核心规则二：**已确认总页数时，页码必须落在 1~total**。WPS 的
// SlideIndex 是 1 起且不超过 Slides.Count；越界值只可能是异常上报或伪造
// 请求，采纳会让批注切到不存在的页（当前页笔迹瞬间消失）。越界值一律丢弃，
// 并留下"丢弃超出总页数范围"的日志。应急来源 legacy-infer 不受此限制。
//
// 无任何权威来源时：本模块不发布任何页码 —— 宁可停住，不乱切页。
// 现场应急：WpsMonitorImpl 在 LOONGPEN_LEGACY_PAGE_INFER=1 时会以
// "legacy-infer" 来源回灌页码（仅用于加载项与 D-Bus 都不可用的老旧环境，
// 默认关闭；日志中来源字段可一眼分辨）。
// ============================================================================

#include <QObject>
#include <QString>

#include "wps/WpsBridge.h"

namespace lp {

class PageTracker : public QObject {
    Q_OBJECT
public:
    explicit PageTracker(QObject* parent = nullptr);

    int currentPage() const { return m_page; }
    int totalPages() const { return m_totalPages; }   // 总页数（0=未知）
    bool hasAuthoritativeSource() const { return m_bridgeOnline || m_dbusValid; }
    QString sourceDescription() const;   // 日志/提示用的人类可读来源描述
    // 设置界面用短名称：加载项桥 / D-Bus / 无（加载项桥优先）
    QString sourceShortName() const;

    // 会话边界（**退出**全屏放映 / 进程启动）：复位为页 0 并发布一次。
    // 此刻笔迹已由 AppController 清空，发布页 0 不会造成错页残留；
    // 同时作废"权威页码新鲜度"，使下一次进入放映按新会话重新判定。
    void resetSession();

    // 会话起点（**进入**全屏放映）。
    // 与 resetSession 的差别只在一点：若任一权威来源（加载项桥 / D-Bus 真页码）
    // **刚刚**确认过真实页码，则保留该页码、不回落页 0 —— 否则用户进入放映后
    // 立刻书写的第一批笔迹会落到页 0，要等下一次上报（≤1s）才纠正，表现为
    // "刚写的笔迹消失"。加载项未装、只有 D-Bus 页码的环境同样受益。
    // 无新鲜权威页码时不作特殊处理，与 resetSession 等价（发布页 0）。
    void beginSession();

    void setBridgeOnline(bool online);
    void markDBusLost();

public slots:
    // 桥事件入口（WPS 加载项推送）
    void onBridgeEvent(const lp::BridgeEvent& ev);
    // 权威页码直报（D-Bus 属性查询/信号解析结果）
    void submitAuthoritativePage(int page, const QString& source);

signals:
    // 只在**确认真实翻页**（或会话边界复位）时发出
    void pageConfirmed(int page);
    // 总页数变化时发出（WPS 官方 Slides.Count；会话内首次上报即发一次）。
    // 页码角标按 spec 不显示，本信号供对外查询与诊断使用。
    void totalPagesConfirmed(int total);

private:
    void publish(int page, const QString& source);
    void updateTotalPages(int total, const QString& source);

    int m_page = 0;
    int m_totalPages = 0;          // 会话内总页数（0=未知）
    int m_lastPublished = -1;      // 上次发布值：同值不重复发布（去抖）
    bool m_bridgeOnline = false;   // 加载项桥是否连通
    bool m_dbusValid = false;      // D-Bus 真页码来源是否有效
    // 最近一次**权威来源**（wps-addon 或 dbus）给出页码的时刻（0=本会话未给过）。
    // beginSession 据此判断"进入放映瞬间是否已有可直接沿用的真实页码"；
    // 只统计两个权威来源，legacy-infer 的本地推算不参与（否则会把应急推算
    // 的页码当成本次放映的起始页）。
    qint64 m_lastAuthoritativeMs = 0;
};

} // namespace lp
