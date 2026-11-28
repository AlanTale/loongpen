#pragma once
// ============================================================================
// BezierSmoother.h —— 二次贝塞尔中点法笔迹平滑（Task4）
//
// 原理：对原始点列 r0, r1, r2 ... 每当新点 r(i+1) 到来，
// 采样一段二次贝塞尔曲线 B( mid(r(i-1),ri), ri, mid(ri,r(i+1)) )，
// 各段首尾恰好相接（中点连续），曲线始终经过原始点的中点，视觉圆滑。
//
// 支持两种用法：
//   1) 整段离线平滑 smooth()：完整原始点列 → 平滑点列（含 2px 降采样）；
//   2) 增量在线平滑 smoothSegment()：每次新点到达只采样最新一段，
//      由 InkInputHandler 在 move 事件中调用，满足"平滑只算新增点"的低延迟要求。
//
// 坐标系：InkPoint 为归一化坐标（0~1 相对放映客户区），
// 距离判定（2px 降采样、采样步数）均换算为物理像素后进行。
// ============================================================================

#include "common/Contracts.h"
#include <QSizeF>

namespace lp {

class BezierSmoother {
public:
    // 原始点降采样阈值：与上一被接受点的物理距离 < 2px 时丢弃
    static constexpr qreal kMinPointDistPx = 2.0;

    // 整段平滑：原始点列 → 平滑点列（先降采样，再中点贝塞尔拟合）。
    // 输出与在线累积（press 圆点 + 每次 smoothSegment + 释放点）逐点一致。
    static QVector<InkPoint> smooth(const QVector<InkPoint>& raw,
                                    const QSizeF& physSize,
                                    qreal minDistPx = kMinPointDistPx);

    // 增量平滑：采样一段二次贝塞尔 B(mid(p0,p1), p1, mid(p1,p2))。
    // 返回的采样点列【不含起点】mid(p0,p1)（调用方以上一段末尾点衔接，保证连续），
    // 含终点 mid(p1,p2)；压强沿段线性插值。
    static QVector<InkPoint> smoothSegment(const InkPoint& p0,
                                           const InkPoint& p1,
                                           const InkPoint& p2,
                                           const QSizeF& physSize);

    // 两个归一化坐标点之间的物理像素距离
    static qreal distPx(const QPointF& a, const QPointF& b, const QSizeF& physSize);
};

} // namespace lp
