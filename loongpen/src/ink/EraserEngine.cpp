// ============================================================================
// EraserEngine.cpp —— 橡皮引擎实现（胶囊体求交 + 连续子段分割）
// ============================================================================

#include "ink/EraserEngine.h"

#include <cmath>
#include <limits>

namespace lp {

namespace {

QPointF toPixel(const InkPoint& p, const QSizeF& physSize)
{
    return QPointF(p.pos.x() * physSize.width(), p.pos.y() * physSize.height());
}

// 点到线段最短距离的平方（标准参数化投影）
qreal pointSegmentDistSq(const QPointF& p, const QPointF& a, const QPointF& b)
{
    const qreal abx = b.x() - a.x();
    const qreal aby = b.y() - a.y();
    const qreal apx = p.x() - a.x();
    const qreal apy = p.y() - a.y();
    const qreal lenSq = abx * abx + aby * aby;
    qreal t = 0.0;
    if (lenSq > 0.0)
        t = qBound(0.0, (apx * abx + apy * aby) / lenSq, 1.0);
    const qreal dx = apx - t * abx;
    const qreal dy = apy - t * aby;
    return dx * dx + dy * dy;
}

// 线段 p1q1 与线段 p2q2 最短距离的平方（分段钳位最近点对；
// 覆盖退化段与平行情形，保证相交段返回 0）
qreal segmentSegmentDistSq(const QPointF& p1, const QPointF& q1,
                           const QPointF& p2, const QPointF& q2)
{
    const QPointF d1 = q1 - p1;
    const QPointF d2 = q2 - p2;
    const QPointF r = p1 - p2;
    const qreal a = QPointF::dotProduct(d1, d1);
    const qreal e = QPointF::dotProduct(d2, d2);
    const qreal f = QPointF::dotProduct(d2, r);

    constexpr qreal kEps = 1e-12;
    qreal s = 0.0;
    qreal t = 0.0;
    if (a <= kEps && e <= kEps) {
        return QPointF::dotProduct(r, r);          // 两段均退化为点
    } else if (a <= kEps) {
        t = qBound(0.0, f / e, 1.0);               // 第一段退化为点
    } else {
        const qreal c = QPointF::dotProduct(d1, r);
        if (e <= kEps) {
            s = qBound(0.0, -c / a, 1.0);          // 第二段退化为点
        } else {
            const qreal b = QPointF::dotProduct(d1, d2);
            const qreal denom = a * e - b * b;
            s = denom > kEps ? qBound(0.0, (b * f - c * e) / denom, 1.0) : 0.0;
            t = (b * s + f) / e;
            if (t < 0.0) {
                t = 0.0;
                s = qBound(0.0, -c / a, 1.0);
            } else if (t > 1.0) {
                t = 1.0;
                s = qBound(0.0, (b - c) / a, 1.0);
            }
        }
    }
    const QPointF closest1 = p1 + d1 * s;
    const QPointF closest2 = p2 + d2 * t;
    const QPointF diff = closest1 - closest2;
    return QPointF::dotProduct(diff, diff);
}

// 点到橡皮路径（折线）的最短距离平方；单点路径退化为点距
qreal minDistToPathSq(const QPointF& p, const QVector<QPointF>& pathPx)
{
    if (pathPx.isEmpty())
        return std::numeric_limits<qreal>::max();
    if (pathPx.size() == 1) {
        const qreal dx = p.x() - pathPx.front().x();
        const qreal dy = p.y() - pathPx.front().y();
        return dx * dx + dy * dy;
    }
    qreal best = std::numeric_limits<qreal>::max();
    for (int i = 1; i < pathPx.size(); ++i) {
        const qreal d = pointSegmentDistSq(p, pathPx[i - 1], pathPx[i]);
        if (d < best)
            best = d;
    }
    return best;
}

// 点集包围盒：显式求 min/max。
// 不可用 QRectF(点, QSizeF(0,0)) + united 累积 —— 该矩形 w=h=0 是 null 矩形，
// united 遇 null 直接返回另一矩形，包围盒会退化成"最后一个点"；且退化矩形
// 传入 QRectF::intersects 恒返回 false（零宽或零高即判不相交），使下面的
// 快速剔除恒命中"整条保留"，正交方向的橡皮拖拽完全擦不掉任何笔迹。
QRectF pointsBBox(const QVector<QPointF>& ptsPx)
{
    const QPointF& first = ptsPx.front();
    qreal minX = first.x(), maxX = first.x();
    qreal minY = first.y(), maxY = first.y();
    for (const QPointF& p : ptsPx) {
        minX = qMin(minX, p.x());
        maxX = qMax(maxX, p.x());
        minY = qMin(minY, p.y());
        maxY = qMax(maxY, p.y());
    }
    return QRectF(QPointF(minX, minY), QPointF(maxX, maxY));
}

} // namespace

EraserEngine::EraseResult EraserEngine::erase(const QVector<Stroke>& strokes,
                                              const QVector<InkPoint>& path,
                                              const QSizeF& physSize,
                                              qreal capsuleWidth,
                                              qreal dpr)
{
    EraseResult result;
    if (path.isEmpty() || physSize.isEmpty() || capsuleWidth <= 0.0 || strokes.isEmpty()) {
        result.strokes = strokes;
        return result;
    }

    // 橡皮路径换算为物理像素坐标，并求原始包围盒
    QVector<QPointF> pathPx;
    pathPx.reserve(path.size());
    for (const InkPoint& p : path)
        pathPx.append(toPixel(p, physSize));
    const QRectF pathBB = pointsBBox(pathPx);

    // 每条笔迹逐点判定：点到橡皮路径最短距离 ≤ 橡皮半径 + 半线宽
    QVector<char> covered;
    for (const Stroke& s : strokes) {
        if (s.erased || s.points.isEmpty())
            continue;   // 废弃段/空段：不复制 → 回收

        // 软笔行笔权重最高可达 2.0（半径 = baseWidth），硬笔恒为 1.0。
        // 命中阈值必须按该笔的实际最大权重取半宽：若沿用 W/2，软笔粗笔迹的
        // 外缘视觉上已被覆盖却判为未命中，表现为“橡皮擦不掉粗线边缘”。
        qreal maxP = 1.0;
        for (const InkPoint& ip : s.points)
            maxP = qMax(maxP, ip.pressure);
        if (maxP > 2.0)
            maxP = 2.0;
        const qreal halfLine = s.baseWidth * dpr * maxP * 0.5;      // 物理px
        const qreal threshold = capsuleWidth * 0.5 + halfLine;

        // 快速剔除：笔迹包围盒与橡皮路径包围盒均外扩判定阈值后再判相交。
        // 两侧都必须外扩：正交拖拽的橡皮路径包围盒是零宽或零高的退化矩形，
        // 直接参与 QRectF::intersects 会恒判不相交，导致整条笔迹被误剔除。
        // 笔迹侧用 Stroke 的包围盒缓存（入库/分割时算好），快筛为 O(1)；
        // 未命中缓存才退化为遍历本笔点列（不构造物理像素副本）。
        const QRectF strokeBB = strokeBBoxPx(s, physSize);
        const QRectF pathBox = pathBB.adjusted(-threshold, -threshold, threshold, threshold);
        if (!strokeBB.adjusted(-threshold, -threshold, threshold, threshold).intersects(pathBox)) {
            result.strokes.append(s);
            continue;
        }

        // 仅候选笔迹才展开物理像素点列（逐点距离判定需要）
        QVector<QPointF> strokePx;
        strokePx.reserve(s.points.size());
        for (const InkPoint& p : s.points)
            strokePx.append(toPixel(p, physSize));

        // 逐点覆盖标记（先包围盒粗筛，再做点到线段精确判定）
        covered.resize(s.points.size());
        covered.fill(0);
        bool anyCovered = false;
        for (int j = 0; j < s.points.size(); ++j) {
            const QPointF pt = strokePx[j];
            if (!pathBox.contains(pt))
                continue;
            // 逐点按该点的实际权重取半宽：软笔同一笔内粗细变化大（起笔 1px、
            // 停顿 2W），沿用整笔最大权重会让细段在视觉范围外就被擦掉。
            qreal pj = s.points[j].pressure;
            if (pj > 2.0)
                pj = 2.0;
            const qreal thrJ = capsuleWidth * 0.5
                               + s.baseWidth * dpr * qMax(pj, 0.2) * 0.5;
            if (minDistToPathSq(pt, pathPx) <= thrJ * thrJ) {
                covered[j] = 1;
                anyCovered = true;
            }
        }

        // 逐线段覆盖补充：降采样只保证点距 ≥2px 无上限，快速书写相邻点
        // 可达数十 px —— 橡皮扫过线段中部而两端点在胶囊外时，仅按点判定
        // 会漏擦。线段与橡皮路径最短距离 ≤ 阈值时两端点均视为覆盖。
        // 单点路径（戳擦）：退化为"线段对点"判定，否则戳擦永远擦不到线段中部
        const qreal thresholdSq = threshold * threshold;
        const QRectF segBB = pathBox;
        for (int j = 1; j < s.points.size(); ++j) {
            if (covered[j - 1] && covered[j])
                continue;
            const QPointF a = strokePx[j - 1];
            const QPointF b = strokePx[j];
            const QRectF span = QRectF(a, b).normalized().adjusted(
                -threshold, -threshold, threshold, threshold);
            if (!span.intersects(segBB))
                continue;
            qreal best = std::numeric_limits<qreal>::max();
            if (pathPx.size() == 1) {
                best = segmentSegmentDistSq(a, b, pathPx.front(), pathPx.front());
            } else {
                for (int k = 1; k < pathPx.size(); ++k) {
                    const qreal d =
                        segmentSegmentDistSq(a, b, pathPx[k - 1], pathPx[k]);
                    if (d < best)
                        best = d;
                    if (best <= thresholdSq)
                        break;
                }
            }
            if (best <= thresholdSq) {
                covered[j - 1] = 1;
                covered[j] = 1;
                anyCovered = true;
            }
        }
        if (!anyCovered) {
            result.strokes.append(s);
            continue;
        }
        result.changed = true;

        // 分割：连续未覆盖的极大子段保留（<2 点的残余丢弃），边界点即被擦除点
        int runStart = -1;
        for (int j = 0; j <= s.points.size(); ++j) {
            const bool coveredJ = (j < s.points.size()) ? (covered[j] != 0) : true;
            if (!coveredJ) {
                if (runStart < 0)
                    runStart = j;
                continue;
            }
            if (runStart >= 0) {
                const int len = j - runStart;
                if (len >= 2) {
                    Stroke sub;
                    sub.points = s.points.mid(runStart, len);
                    sub.baseWidth = s.baseWidth;
                    sub.color = s.color;
                    // 保留书写期 id：抬笔入库与 EndStroke 处理之间存在短窗口，
                    // 此刻原笔迹仍在渲染活动表中。renderStrokes 依靠
                    // "入库副本 strokeId 命中活动表则跳过"避免同一笔被画两次；
                    // 子段丢失 id 会让这段窗口内出现双重绘制/收锋变粗。
                    sub.strokeId = s.strokeId;
                    sub.erased = false;
                    recomputeStrokeBBox(sub);   // 子段点列已变化：缓存必须重算
                    result.strokes.append(sub);
                }
                runStart = -1;
            }
        }
    }

    // 未擦除任何内容时原样返回，调用方无需回写
    if (!result.changed)
        result.strokes = strokes;
    return result;
}

} // namespace lp
