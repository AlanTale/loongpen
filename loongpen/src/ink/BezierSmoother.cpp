// ============================================================================
// BezierSmoother.cpp —— 二次贝塞尔中点法平滑实现
// ============================================================================

#include "ink/BezierSmoother.h"

#include <cmath>

namespace lp {

qreal BezierSmoother::distPx(const QPointF& a, const QPointF& b, const QSizeF& physSize)
{
    const qreal dx = (b.x() - a.x()) * physSize.width();
    const qreal dy = (b.y() - a.y()) * physSize.height();
    return std::sqrt(dx * dx + dy * dy);
}

QVector<InkPoint> BezierSmoother::smooth(const QVector<InkPoint>& raw,
                                         const QSizeF& physSize,
                                         qreal minDistPx)
{
    // 1) 降采样：相邻点物理距离 < minDistPx 丢弃（首点恒保留）
    QVector<InkPoint> kept;
    kept.reserve(raw.size());
    for (const InkPoint& p : raw) {
        if (kept.isEmpty() || distPx(kept.last().pos, p.pos, physSize) >= minDistPx)
            kept.append(p);
    }
    if (kept.isEmpty())
        return kept;

    // 2) 中点贝塞尔拟合：out = [k0, mid(k0,k1)] + Σ seg(k(i-2),k(i-1),ki) + [k末尾]
    //    结构与在线增量累积（按下圆点 → 首个移动点中点 → smoothSegment × n → 释放点）
    //    一致，保证"实时画出的"与"重建时重画的"笔迹形状相同。
    QVector<InkPoint> out;
    out.reserve(kept.size() * 4 + 4);
    out.append(kept.first());
    if (kept.size() >= 2) {
        InkPoint m{(kept[0].pos + kept[1].pos) * 0.5,
                   (kept[0].pressure + kept[1].pressure) * 0.5};
        out.append(m);
    }
    for (int i = 2; i < kept.size(); ++i)
        out += smoothSegment(kept[i - 2], kept[i - 1], kept[i], physSize);
    if (kept.size() >= 2)
        out.append(kept.last());
    return out;
}

QVector<InkPoint> BezierSmoother::smoothSegment(const InkPoint& p0,
                                                const InkPoint& p1,
                                                const InkPoint& p2,
                                                const QSizeF& physSize)
{
    const QPointF m0 = (p0.pos + p1.pos) * 0.5;   // 段起点（不含在输出内）
    const QPointF m1 = (p1.pos + p2.pos) * 0.5;   // 段终点

    // 采样步数按弦长自适应：每 ~1.5px 一个采样点，1~48 步封顶，控制增量计算量。
    // 步距过大时笔画在视觉上退化为折线（快速书写的事件间隔大，弦长也随之变长），
    // 故此处保持较密的采样；上限同时兜住单事件的尖峰位移（48 步 ≈ 72px/事件）。
    const qreal chordPx = distPx(m0, m1, physSize);
    const int steps = qBound(1, int(chordPx / 1.5) + 1, 48);

    // 压强沿段线性插值（起点/终点取相邻两原始点的均值）
    const qreal pr0 = (p0.pressure + p1.pressure) * 0.5;
    const qreal pr1 = (p1.pressure + p2.pressure) * 0.5;

    QVector<InkPoint> out;
    out.reserve(steps);
    for (int s = 1; s <= steps; ++s) {
        const qreal t = qreal(s) / qreal(steps);
        const qreal u = 1.0 - t;
        InkPoint pt;
        pt.pos = u * u * m0 + 2.0 * u * t * p1.pos + t * t * m1;   // 二次贝塞尔
        pt.pressure = pr0 + (pr1 - pr0) * t;
        out.append(pt);
    }
    return out;
}

} // namespace lp
