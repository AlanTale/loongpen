// ============================================================================
// RenderWorkerImpl.cpp —— 渲染线程实现：页缓存 / 任务处理 / 合成图
//
// 任务处理一览：
//   AddSegment  归一化点列→像素坐标，增量绘制到该页缓存（圆帽圆角、压感调制线宽），
//               仅 emit 脏矩形 damage —— 书写路径绝无全页操作。
//   ErasePath   委托 EraserEngine 对矢量笔迹求交分割 → InkStore 回写 →
//               页缓存脏矩形内清透明并重绘相交笔迹 → emit 脏矩形 damage。
//   ClearPage   该页缓存清透明 → emit 整页 damage（矢量清页由 GUI 线程先行完成，
//               此处不重复清，避免抹掉清页后立即书写并入库的笔迹）。
//   PageSwitch  淘汰全部页缓存，从矢量数据重建目标页（内存中至多 1 页缓存）
//               → emit 整页 damage（翻页瞬间唯一允许的全页操作）。
//   FullCompose 确保当前页缓存就绪 → emit 整页 damage（expose/几何变化）。
// ============================================================================

#include "ink/RenderWorkerImpl.h"

#include "ink/EraserEngine.h"
#include "ink/InkStoreImpl.h"
#include "common/DebugLog.h"

#include <QMetaType>
#include <QPainter>
#include <QPainterPath>
#include <QPoint>
#include <QRectF>

#include <cmath>

namespace lp {

namespace {

// RenderTask 经 queued connection 投递前必须注册元类型（进程内一次即可）
const bool kRenderTaskMetaRegistered = []() {
    qRegisterMetaType<lp::RenderTask>();
    return true;
}();

// 向笔迹路径追加一个实心圆盘（顶点圆角 / 起点圆帽）。
// 绕向必须与梯形子路径一致：WindingFill 在重叠区按绕向代数相加，
// 绕向相反会互相抵消成 0，笔迹上出现镂空。
void addDisc(QPainterPath& path, const QPointF& c, qreal r)
{
    if (r <= 0.0)
        return;
    path.moveTo(c.x() + r, c.y());
    path.arcTo(QRectF(c.x() - r, c.y() - r, r * 2.0, r * 2.0), 0.0, 360.0);
    path.closeSubpath();
}

QPointF toPixel(const InkPoint& p, const QSizeF& physSize)
{
    return QPointF(p.pos.x() * physSize.width(), p.pos.y() * physSize.height());
}

// 脏区外扩（物理px）：线段/圆帽之外还要覆盖抗锯齿的覆盖率溢出。
// 鸿合实测为固定 inflateRect(4.0f)；这里取 4px 作为下限，粗笔按线宽 +2 放大。
constexpr qreal kMinDirtyPadPx = 4.0;

qreal dirtyPadPx(qreal lineWidthPhys)
{
    return qMax(kMinDirtyPadPx, lineWidthPhys + 2.0);
}

// 最小可视线宽（物理px）：鸿合按屏宽归一化笔宽，<1.5px 直接不画。
// 这里抬高到 1.5px —— DPR=1 时 1px 笔只有半覆盖率的半透明像素，
// 边缘发虚、观感呈"颗粒"，抬高后中心实心、边缘仅一像素过渡。
constexpr qreal kMinBaseWidthPhys = 1.5;

// 权重下限（抗锯齿画质下限：再细时并集覆盖率会在中心轴留镂空）
constexpr qreal kMinWidthRatio = 0.20;

// 每个 InkPoint 的半线宽（物理px）：baseWidth × max(权重, 0.20) / 2。
// 权重即半宽比例，与鸿合 setPointsPressureInfo 的 width*2/W 归一化一致：
// 硬笔恒 1.0；软笔起笔圆 0.2（半径 W/10）、行笔 1.0、末点收锋到 0.5。
// 抬到最小可视线宽只动"基准宽"，不动权重：软笔起笔/收锋的宽度比例
// （0.2 / 1.0 / 0.5）保持不变，仅细笔不再因不足 1.5px 而边缘发虚。
qreal halfWidthAt(const InkPoint& ip, qreal basePhys)
{
    const qreal ratio = qMax(ip.pressure, kMinWidthRatio);
    return qMax(basePhys * ratio, 1.0) * 0.5;
}

// 从单位向量 from 到 to 的最短有符号转角（弧度，(-π, π]）
qreal signedTurn(const QPointF& from, const QPointF& to)
{
    qreal d = std::atan2(to.y(), to.x()) - std::atan2(from.y(), from.x());
    while (d > M_PI)
        d -= 2.0 * M_PI;
    while (d <= -M_PI)
        d += 2.0 * M_PI;
    return d;
}

// 沿轮廓追加一段圆弧采样点（不含起点、含终点），折线逼近：
// 步长 ≤ 10° 且弦长 ≤ 2px（最大矢高 < 0.05px，远小于 1px 覆盖率精度）。
// 用折线而非 arcTo 的代价极低，同时避免把路径变成大量三次贝塞尔。
void appendArc(QPainterPath& path, const QPointF& c, qreal r,
               const QPointF& fromUnit, qreal delta)
{
    if (qAbs(delta) < 1e-6 || r <= 0.0)
        return;
    const qreal a0 = std::atan2(fromUnit.y(), fromUnit.x());
    const qreal step = qMin(qreal(M_PI / 18.0), qMax(qreal(1e-3), 2.0 / r));
    const int seg = qMax(1, int(std::ceil(qAbs(delta) / step)));
    for (int i = 1; i <= seg; ++i) {
        const qreal a = a0 + delta * qreal(i) / qreal(seg);
        path.lineTo(c.x() + r * std::cos(a), c.y() + r * std::sin(a));
    }
}

// 两直线（点 p1 方向 u1、点 p2 方向 u2，u 为单位向量）交点；近平行时返回 false
QPointF intersectLines(const QPointF& p1, const QPointF& u1,
                       const QPointF& p2, const QPointF& u2, bool* ok)
{
    const qreal den = u1.x() * u2.y() - u1.y() * u2.x();
    if (qAbs(den) < 1e-6) {
        *ok = false;
        return p1;
    }
    const QPointF d = p2 - p1;
    const qreal t = (d.x() * u2.y() - d.y() * u2.x()) / den;
    *ok = true;
    return p1 + u1 * t;
}

// 逐段并集轮廓（圆盘并集 + 公切线梯形）：几何上等价于"折线 Minkowski 和圆盘"，
// 用于急转/回折（内侧偏移会自交）时的兜底；正常平滑笔迹不会走到这里。
//
// 变宽段梯形使用【外公切线】而非逐段法线偏移（文档 5.4 / 7.1：
// "变宽段用公切线梯形共享切点"）：设两圆心距 L、半径差 Δr=r1-r2，
// 公切线法线 n1 = cosφ·n + sinφ·u（sinφ = Δr/L），两侧边同时与两端圆相切。
void appendRibbonUnion(QPainterPath& ribbon, const QVector<QPointF>& p,
                       const QVector<qreal>& h)
{
    addDisc(ribbon, p[0], h[0]);
    for (int i = 1; i < p.size(); ++i) {
        const QPointF prev = p[i - 1], cur = p[i];
        const qreal prevH = h[i - 1], curH = h[i];
        const QPointF d = cur - prev;
        const qreal len = std::hypot(d.x(), d.y());
        if (len > 1e-9) {
            const QPointF u(d.x() / len, d.y() / len);
            const QPointF nn(-u.y(), u.x());
            const qreal sinPhi = (prevH - curH) / len;
            if (qAbs(sinPhi) < 1.0) {   // |Δr| >= L 时小圆完全被大圆包住，跳过梯形
                const qreal cosPhi = std::sqrt(qMax(0.0, 1.0 - sinPhi * sinPhi));
                const QPointF n1 = nn * cosPhi + u * sinPhi;
                ribbon.moveTo(prev + n1 * prevH);
                ribbon.lineTo(cur + n1 * curH);
                ribbon.lineTo(cur - n1 * curH);
                ribbon.lineTo(prev - n1 * prevH);
                ribbon.closeSubpath();
            }
        }
        addDisc(ribbon, cur, curH);
    }
}

// 把点列（已平滑、含宽度权重）追加为【一条单一闭合轮廓】（文档 7.1）：
//
//   +侧去程轮廓线 → 末端半圆帽 → -侧反向回程 → 起笔半圆帽 → 闭合
//
// 这是"折线 Minkowski 和圆盘"的真实外轮廓：每段侧边取两端圆的外公切线
// （变宽段共享切点、宽度线性过渡），顶点外侧用半径 = 半线宽 的圆弧（RoundJoin），
// 起止用半圆帽（RoundCap）。整条笔 = 一条轮廓、一次 fillPath，接缝处没有重叠
// 子路径，抗锯齿 alpha 不会被重复叠加；同时填充复杂度从"逐点圆盘 + 逐段梯形"
// （数百个互相重叠的子路径、每个圆盘 4 段三次贝塞尔）降到单个简单多边形
// （纯 lineTo），光栅化快约一个数量级，使低分屏 2x 超采样成为可能。
//
// 急转/小幅回折（单点转角 > 69°，或曲率半径 < 0.4×半线宽）时内侧偏移会自交，
// WindingFill 可能扣出孔洞，此时退回 appendRibbonUnion 的圆盘并集轮廓。
void appendRibbon(QPainterPath& ribbon, const QVector<InkPoint>& pts,
                  const QSizeF& physSize, qreal baseWidthPhys)
{
    if (pts.isEmpty())
        return;
    const qreal basePhys = qMax(baseWidthPhys, kMinBaseWidthPhys);
    ribbon.setFillRule(Qt::WindingFill);

    // 物理像素坐标 + 半线宽；剔除重合点（< 1e-6px）避免零长段除零
    QVector<QPointF> p;
    QVector<qreal> h;
    p.reserve(pts.size());
    h.reserve(pts.size());
    for (const InkPoint& ip : pts) {
        const QPointF cur = toPixel(ip, physSize);
        const qreal hw = halfWidthAt(ip, basePhys);
        if (!p.isEmpty()
            && std::hypot(cur.x() - p.back().x(), cur.y() - p.back().y()) < 1e-6) {
            h.back() = hw;
            continue;
        }
        p.append(cur);
        h.append(hw);
    }
    if (p.isEmpty())
        return;

    if (p.size() == 1) {
        // 单点笔迹（轻点圆点/按下圆帽）：一整圈圆，绕向与多段轮廓一致
        ribbon.moveTo(p[0].x() + h[0], p[0].y());
        appendArc(ribbon, p[0], h[0], QPointF(1.0, 0.0), -2.0 * M_PI);
        ribbon.closeSubpath();
        return;
    }

    const int n = p.size();
    QVector<QPointF> m(n - 1);
    QVector<qreal> segLen(n - 1);
    bool abruptWidthStep = false;
    for (int k = 0; k < n - 1; ++k) {
        const QPointF d = p[k + 1] - p[k];
        const qreal len = std::hypot(d.x(), d.y());
        segLen[k] = len;
        const QPointF u(d.x() / len, d.y() / len);
        const QPointF nn(-u.y(), u.x());
        const qreal sinPhi = (h[k] - h[k + 1]) / len;
        if (qAbs(sinPhi) < 0.99) {
            const qreal cosPhi = std::sqrt(qMax(0.0, 1.0 - sinPhi * sinPhi));
            m[k] = nn * cosPhi + u * sinPhi;   // 该段 +侧的外公切线法线
        } else {
            // 相邻点半线宽跳变远大于点距（小圆几乎被大圆吞没），公切线趋近退化
            m[k] = nn;
            abruptWidthStep = true;
        }
    }

    // 极端折叠检测：单点转角 > 69°、曲率半径 < 0.4×半线宽（内侧偏移严重自交），
    // 或相邻点宽度突变到公切线退化。普通手抖/急写字迹（每点转角一般 < 35°，
    // 压感宽度渐变小）不触发，保持单轮廓的快速路径。
    bool useUnion = abruptWidthStep;
    for (int i = 1; i < n - 1 && !useUnion; ++i) {
        const qreal dlt = signedTurn(m[i - 1], m[i]);
        const qreal avgLen = 0.5 * (segLen[i - 1] + segLen[i]);
        if (qAbs(dlt) > 1.2 || (avgLen > 1e-9 && qAbs(dlt) * h[i] / avgLen >= 2.5))
            useUnion = true;
    }
    if (useUnion) {
        appendRibbonUnion(ribbon, p, h);
        return;
    }

    // 顶点连接：外侧用半径 = 半线宽 的圆弧（与圆盘并集外缘一致）；
    // 内侧用两段外公切线的交点（miter，与圆盘并集内角一致，不切掉内角），
    // 转角过尖（交点到顶点 > 2×半线宽，约 >120°）时退回圆弧。
    ribbon.moveTo(p[0] + m[0] * h[0]);
    for (int k = 0; k < n - 1; ++k) {
        ribbon.lineTo(p[k + 1] + m[k] * h[k + 1]);
        if (k + 1 <= n - 2) {
            const int v = k + 1;
            const qreal dlt = signedTurn(m[k], m[k + 1]);
            if (dlt > 0.0) {
                // +侧为内侧：两段【公切线】的交点 miter（切线方向垂直于 m）
                bool ok = false;
                const QPointF t0(m[k].y(), -m[k].x());
                const QPointF t1(m[k + 1].y(), -m[k + 1].x());
                const QPointF x = intersectLines(p[v] + m[k] * h[v], t0,
                                                 p[v] + m[k + 1] * h[v], t1, &ok);
                if (ok && std::hypot(x.x() - p[v].x(), x.y() - p[v].y()) <= 2.0 * h[v])
                    ribbon.lineTo(x);
                else
                    appendArc(ribbon, p[v], h[v], m[k], dlt);
            } else if (dlt < 0.0) {
                // +侧为外侧：顶点圆角
                appendArc(ribbon, p[v], h[v], m[k], dlt);
            }
        }
    }
    appendArc(ribbon, p[n - 1], h[n - 1], m[n - 2], -M_PI);   // 末端半圆帽
    for (int k = n - 2; k >= 0; --k) {
        ribbon.lineTo(p[k] - m[k] * h[k]);
        if (k > 0) {
            const qreal dlt = signedTurn(m[k - 1], m[k]);
            const QPointF negFrom(-m[k].x(), -m[k].y());
            if (dlt < 0.0) {
                // -侧为内侧：两段公切线的交点 miter（切线方向垂直于 m）
                bool ok = false;
                const QPointF t0(m[k].y(), -m[k].x());
                const QPointF t1(m[k - 1].y(), -m[k - 1].x());
                const QPointF x = intersectLines(p[k] - m[k] * h[k], t0,
                                                 p[k] - m[k - 1] * h[k], t1, &ok);
                if (ok && std::hypot(x.x() - p[k].x(), x.y() - p[k].y()) <= 2.0 * h[k])
                    ribbon.lineTo(x);
                else
                    appendArc(ribbon, p[k], h[k], negFrom, -dlt);
            } else if (dlt > 0.0) {
                // -侧为外侧：顶点圆角（绕向与 +侧一致）
                appendArc(ribbon, p[k], h[k], negFrom, -dlt);
            }
        }
    }
    const QPointF negFirst(-m[0].x(), -m[0].y());
    appendArc(ribbon, p[0], h[0], negFirst, -M_PI);           // 起笔半圆帽
    ribbon.closeSubpath();
}

// 点列的物理像素包围盒（显式求 min/max）。
// 不能用 QRectF(点, QSizeF(0,0)) + united 累积：该矩形 w=h=0 属 null 矩形，
// QRectF::united 遇 null 会直接返回另一矩形，导致包围盒退化为"最后一个点"，
// 且退化矩形（零宽/零高）传入 QRectF::intersects 恒返回 false —— 脏矩形与
// 笔迹剔除都会失效（笔迹实时显示残缺、擦除后重绘漏笔迹）。
QRectF pointsBoundingBoxPx(const QVector<InkPoint>& pts, const QSizeF& physSize)
{
    const QPointF first = toPixel(pts.front(), physSize);
    qreal minX = first.x(), maxX = first.x();
    qreal minY = first.y(), maxY = first.y();
    for (const InkPoint& ip : pts) {
        const QPointF p = toPixel(ip, physSize);
        minX = qMin(minX, p.x());
        maxX = qMax(maxX, p.x());
        minY = qMin(minY, p.y());
        maxY = qMax(maxY, p.y());
    }
    return QRectF(QPointF(minX, minY), QPointF(maxX, maxY));
}

// ---------------------------------------------------------------------------
// 脏区坐标系换算：渲染线程内部（页缓存/绘制/脏矩形）全部是物理像素，
// 而 regionDamaged 的接收方 OverlayWindow::update() 使用 Qt 逻辑坐标。
// DPR≠1 时若直接透传物理脏区，重绘会被调度到错误位置甚至被裁掉，
// 表现为"批注/擦除要等翻页或清页（整页重绘）后才显示"。
// ---------------------------------------------------------------------------

QRect physRectToLogical(const QRect& r, qreal dpr)
{
    if (dpr <= 0.0 || qFuzzyCompare(dpr, 1.0))
        return r;
    // 左上向下取整、右下向上取整，并各留 1px 余量：
    // 避免取整把笔迹边缘排除在重绘区之外（多绘 1px 无副作用）
    const int x0 = int(std::floor(r.left() / dpr)) - 1;
    const int y0 = int(std::floor(r.top() / dpr)) - 1;
    const int x1 = int(std::ceil((r.left() + r.width()) / dpr)) + 1;
    const int y1 = int(std::ceil((r.top() + r.height()) / dpr)) + 1;
    return QRect(QPoint(x0, y0), QPoint(x1 - 1, y1 - 1));
}

QRegion physToLogicalRegion(const QRegion& phys, qreal dpr)
{
    if (dpr <= 0.0 || qFuzzyCompare(dpr, 1.0))
        return phys;
    QRegion out;
    for (const QRect& r : phys)
        out += physRectToLogical(r, dpr);
    return out;
}

} // namespace

// ==========================================================================
// 构造 / 析构
// ==========================================================================

RenderWorkerImpl::RenderWorkerImpl(lp::InkStore* store, lp::PenSettings* settings, QObject* parent)
    : RenderWorker(parent)
    , m_store(store)
    , m_storeImpl(qobject_cast<InkStoreImpl*>(store))
    , m_settings(settings)
{
    (void)kRenderTaskMetaRegistered;
    // InkStore::clearAll 是契约方法（无信号），只能通过 Impl 扩展信号联动：
    // 退出全屏清空矢量数据的同时，渲染线程同步清空页缓存，防止重入放映后残留旧笔迹。
    if (m_storeImpl) {
        connect(m_storeImpl, &InkStoreImpl::allCleared,
                this, &RenderWorkerImpl::onStoreCleared, Qt::QueuedConnection);
    }
}

RenderWorkerImpl::~RenderWorkerImpl() = default;

// ==========================================================================
// 契约与扩展入口（任意线程 → 渲染线程排队，保序）
// ==========================================================================

void RenderWorkerImpl::submit(const RenderTask& task)
{
    // functor 形式（非字符串方法名）：编译期绑定目标方法，杜绝"方法名/签名不匹配
    // 导致 invokeMethod 静默失败"，也免去每次调用在元对象里线性查找方法（书写
    // 热路径每次移动都会投递一次，查找开销不可忽视）。task 以值捕获，跨线程安全。
    QMetaObject::invokeMethod(this, [this, task]() { processTask(task); },
                              Qt::QueuedConnection);
}

void RenderWorkerImpl::setGeometry(const QRect& clientRect)
{
    QMetaObject::invokeMethod(this, [this, clientRect]() { processGeometry(clientRect); },
                              Qt::QueuedConnection);
}

void RenderWorkerImpl::setDevicePixelRatio(qreal dpr)
{
    QMetaObject::invokeMethod(this, [this, dpr]() { applyDpr(dpr); },
                              Qt::QueuedConnection);
}

void RenderWorkerImpl::withComposedImage(const std::function<void(const QImage&)>& fn) const
{
    if (!fn)
        return;
    // 合成图 = 当前页缓存，锁内以 const 引用直接交给调用方绘制（无拷贝、无撕裂）
    QMutexLocker locker(&m_imageMutex);
    const auto it = m_pages.constFind(m_currentPage);
    if (it != m_pages.constEnd())
        fn(it.value());
    else
        fn(QImage());   // 客户区未就绪：交空图，调用方判空
}

// ==========================================================================
// 任务分发
// ==========================================================================

void RenderWorkerImpl::processTask(const RenderTask& task)
{
    // PageSwitch 允许在几何就绪前更新当前页指针；ErasePath 同样不可在此丢弃
    // —— 它的矢量擦除（mutatePage 回写）就在渲染任务内部完成，丢弃会导致
    // "擦除没生效且翻回该页后擦掉的笔迹复活"（与下方非当前页维度的豁免同理）。
    // 几何未就绪时 processErasePath 的矢量回写照常执行，脏区为空即自然返回。
    // 其余任务需要有效几何；EndStroke 例外（几何未就绪时也要回收活动表，
    // 否则活动笔迹会泄漏到下一次放映）
    if (m_physSize.isEmpty()
        && task.type != RenderTaskType::PageSwitch
        && task.type != RenderTaskType::ErasePath
        && task.type != RenderTaskType::EndStroke) {
        LP_DEBUG("RENDER", "客户区未就绪，丢弃任务 type=%d", static_cast<int>(task.type));
        return;
    }
    // 非当前页的书写任务丢弃：防止 PageSwitch 前夕滞留队列的旧页任务
    // 重建旧页缓存，破坏"内存中至多 1 页缓存"的内存约定
    //（矢量数据不受影响：AddSegment 的笔迹在 GUI 线程 release 时已入库，
    //  翻回该页会全量重建；ClearPage 的矢量侧 replacePage 已在 GUI 线程先行
    //  清空，丢弃无副作用）
    // 注意：ErasePath 不可在此丢弃 —— 它的矢量擦除（mutatePage 回写）就在
    // 渲染任务内部完成，丢弃会导致"擦除没生效且翻回该页后擦掉的笔迹复活"。
    // 该任务改为照常处理，仅在 processErasePath 内按页决定是否重绘。
    if ((task.type == RenderTaskType::AddSegment
         || task.type == RenderTaskType::ClearPage)
        && task.pageIndex != m_currentPage) {
        LP_DEBUG("RENDER", "丢弃非当前页任务 type=%d page=%d 当前=%d",
                 static_cast<int>(task.type), task.pageIndex, m_currentPage);
        return;
    }
    switch (task.type) {
    case RenderTaskType::AddSegment: processAddSegment(task); break;
    case RenderTaskType::EndStroke:  processEndStroke(task);  break;
    case RenderTaskType::ErasePath:  processErasePath(task);  break;
    case RenderTaskType::ClearPage:  processClearPage(task);  break;
    case RenderTaskType::PageSwitch: processPageSwitch(task); break;
    case RenderTaskType::FullCompose: processFullCompose();   break;
    }
}

// ==========================================================================
// AddSegment：增量绘制一段（书写热路径）
// ==========================================================================

void RenderWorkerImpl::processAddSegment(const RenderTask& task)
{
    if (task.points.isEmpty())
        return;

    // 颜色/线宽：优先使用任务携带的笔画锁定值（与 Stroke 入库值同源，
    // 保证书写中改设置时同笔画前后一致、且与翻页重建像素一致）；
    // 旧任务未携带时回退全局实时设置
    const QColor color = task.color.isValid()
                             ? task.color
                             : (m_settings ? m_settings->penColor()
                                           : QColor(0xE6, 0x00, 0x00));
    const qreal logicalWidth = task.baseWidth > 0.0
                                   ? task.baseWidth
                                   : (m_settings ? m_settings->penWidth() : 5.0);
    const qreal basePhys = logicalWidth * m_dpr;

    QRect dirty;
    {
        QMutexLocker locker(&m_imageMutex);
        QImage& img = ensurePage_locked(task.pageIndex);
        QRectF oldTailBB;   // 尾段替换时被覆盖的旧像素范围（必须并入脏区清掉）
        if (task.strokeId > 0) {
            // 活动笔迹：把本段并入整笔点列（供抬笔时整笔清区重绘使用）
            auto it = m_activeInks.find(task.strokeId);
            if (it == m_activeInks.end()) {
                ActiveInk a;
                a.page = task.pageIndex;
                a.stroke.color = color;
                a.stroke.baseWidth = logicalWidth;
                a.stroke.strokeId = task.strokeId;
                it = m_activeInks.insert(task.strokeId, a);
                m_activeOrder.append(task.strokeId);
            }
            QVector<InkPoint>& pts = it->stroke.points;
            // 软笔回锋：replaceFrom>=0 表示 task.points 是"从该下标起的尾部
            // 完整新内容"。窗口前移会把旧点恢复满宽、新点收窄，只能替换不能追加。
            const bool replaceTail = task.replaceFrom >= 0;
            if (replaceTail) {
                const int cut = qBound(0, task.replaceFrom, pts.size());
                if (!pts.isEmpty())
                    oldTailBB = pointsBoundingBoxPx(
                        pts.mid(cut), QSizeF(m_physSize));
                pts.resize(cut);
            }
            int from = 0;
            if (replaceTail) {
                from = 0;   // 尾段整体替换，不需要衔接点去重
            } else if (!pts.isEmpty()
                       && pts.last().pos == task.points.first().pos
                       && pts.last().pressure == task.points.first().pressure) {
                // 衔接点（上一段末点）已在整笔点列中，跳过可避免同位置圆盘重复
                from = 1;
            } else if (pts.size() >= 2
                       && pts[pts.size() - 2].pos == task.points.first().pos
                       && pts[pts.size() - 2].pressure == task.points.first().pressure) {
                // 上一段末尾是输入层追加的"笔尖补偿尾巴"（实时预览点，未入矢量）：
                // 先摘掉它再从衔接点续接，避免活动点列出现反向折返。
                pts.removeLast();
                from = 1;
            }
            for (int i = from; i < task.points.size(); ++i)
                pts.append(task.points[i]);
            // 点列已增长：包围盒缓存失效（活动笔迹走局部重绘，不使用缓存，
            // 但必须置无效，避免将来任何路径误用到过期包围盒）
            it->stroke.bboxValid = false;
        }

        // 书写中：清本段脏区后按【活动笔迹完整点列】重绘。
        // 鸿合的 QGraphicsItem 局部 update 每次也是按整条 path 一次填充；
        // loongpen 若逐段叠加，段与段的圆盘/梯形会各自光栅化后叠加覆盖率，
        // 宽度非整数（软笔行笔满宽、末段收窄到半宽）时边缘 alpha 明显偏高，
        // 与抬笔/翻页的整笔单路径重绘不一致（R5 回归）。
        // 清理范围只取本段包围盒，且重绘的是"整笔裁剪后的结果"，因此不会像
        // 旧实现那样啃掉窗口起点前的圆帽（那是不完整重绘导致的虚线）。
        QRect dirtyLocal;
        QRectF bb = pointsBoundingBoxPx(task.points, QSizeF(m_physSize));
        if (!oldTailBB.isNull())
            bb |= oldTailBB;   // 替换掉的旧尾段区域也要清区重绘
        if (task.strokeId > 0) {
            // 软笔行笔半宽 = W/2，外扩一整个 W 足以覆盖圆盘与抗锯齿边缘
            const qreal margin = dirtyPadPx(basePhys);
            dirtyLocal = bb.adjusted(-margin, -margin, margin, margin)
                             .toAlignedRect()
                             .intersected(img.rect());
            if (!dirtyLocal.isEmpty()) {
                QPainter p(&img);
                p.setCompositionMode(QPainter::CompositionMode_Clear);
                p.fillRect(dirtyLocal, Qt::transparent);
                p.setCompositionMode(QPainter::CompositionMode_SourceOver);
                if (m_store)
                    renderStrokes(p, m_store->pageStrokes(task.pageIndex), &dirtyLocal);
                renderActiveInks(p, dirtyLocal, task.pageIndex);
                p.end();
            }
        } else {
            // 无活动笔迹 id 的旧任务：保持增量叠加（无整笔点列可重绘）。
            QPainter p(&img);
            drawStrokePoints(p, task.points, color, basePhys);
            p.end();
        }
        // 通知 UI 刷新的脏区与上面重绘范围保持一致（软笔宽度可达 2W）。
        const qreal notifyMargin = dirtyPadPx(basePhys);
        dirty = bb.adjusted(-notifyMargin, -notifyMargin, notifyMargin, notifyMargin)
                    .toAlignedRect()
                    .intersected(img.rect());
    }

    // 脏矩形覆盖整段新增笔迹：若退化为末点小方块，书写中的笔迹只会在
    // 局部刷新，屏幕上呈现为断续碎块（回归断言依据）
    if (!dirty.isEmpty()) {
        LP_DEBUG("RENDER", "AddSegment 页=%d 点数=%d 脏区=%d,%d %dx%d", task.pageIndex,
                 static_cast<int>(task.points.size()), dirty.x(), dirty.y(),
                 dirty.width(), dirty.height());
        emitDamage(QRegion(dirty));
    }
}

void RenderWorkerImpl::processEndStroke(const RenderTask& task)
{
    if (task.strokeId <= 0)
        return;
    QRect dirty;
    {
        QMutexLocker locker(&m_imageMutex);
        const auto it = m_activeInks.constFind(task.strokeId);
        if (it == m_activeInks.constEnd())
            return;   // 已被清页/翻页/几何变化回收
        const qreal basePhys =
            (it->stroke.baseWidth > 0.0 ? it->stroke.baseWidth : 5.0) * m_dpr;
        m_activeInks.remove(task.strokeId);
        m_activeOrder.removeAll(task.strokeId);

        // 抬笔兜底重绘：软笔提交整笔点列，按整笔包围盒清区后从已入库矢量
        // 重绘一次，纠正书写中尾段替换可能漏掉的帧，保证最终像素=矢量。
        // 硬笔只在有笔尖补偿尾巴时提交小窗口，行为与旧版一致。
        if (task.points.isEmpty() || m_physSize.isEmpty()
            || task.pageIndex != m_currentPage) {
            return;   // 已入库：翻回该页时按矢量重建
        }
        const QRectF bb = pointsBoundingBoxPx(task.points, QSizeF(m_physSize));
        const qreal margin = dirtyPadPx(basePhys);   // 软笔行笔半宽 W/2，外扩 W 覆盖边缘
        QImage& img = ensurePage_locked(task.pageIndex);
        dirty = bb.adjusted(-margin, -margin, margin, margin)
                    .toAlignedRect()
                    .intersected(img.rect());
        if (dirty.isEmpty())
            return;
        QPainter p(&img);
        p.setCompositionMode(QPainter::CompositionMode_Clear);
        p.fillRect(dirty, Qt::transparent);
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
        if (m_store)
            renderStrokes(p, m_store->pageStrokes(task.pageIndex), &dirty);
        renderActiveInks(p, dirty, task.pageIndex);
        p.end();
    }
    if (!dirty.isEmpty()) {
        LP_DEBUG("RENDER", "EndStroke id=%d 收锋重绘 页=%d 脏区=%d,%d %dx%d",
                 task.strokeId, task.pageIndex, dirty.x(), dirty.y(),
                 dirty.width(), dirty.height());
        emitDamage(QRegion(dirty));
    }
}

// ==========================================================================
// ErasePath：矢量求交分割 + 页缓存局部重绘
// ==========================================================================

void RenderWorkerImpl::processErasePath(const RenderTask& task)
{
    if (task.points.isEmpty() || !m_storeImpl) {
        LP_DEBUG("ERASER", "跳过：点数=%d storeImpl=%d", static_cast<int>(task.points.size()),
                 m_storeImpl ? 1 : 0);
        return;
    }

    const QSizeF physSize(m_physSize);
    const qreal capsulePhys = task.diameter * m_dpr;   // 橡皮直径（物理px）
    if (capsulePhys <= 0.0)
        return;

    // 1)+2) 矢量求交分割与回写原子化：mutatePage 在 InkStore 互斥锁内完成
    // "快照→擦除计算→回写"，与 GUI 线程 appendStroke（多指并发）无丢更新窗口
    EraserEngine::EraseResult res;
    QVector<Stroke> strokes;
    const bool committed = m_storeImpl->mutatePage(
        task.pageIndex,
        [&](const QVector<Stroke>& snapshot) {
            strokes = snapshot;
            res = EraserEngine::erase(strokes, task.points,
                                      physSize, capsulePhys, m_dpr);
            return res.strokes;
        });
    LP_DEBUG("ERASER", "page=%d 原=%d 保留=%d 变更=%d 回写=%d", task.pageIndex,
             static_cast<int>(strokes.size()), static_cast<int>(res.strokes.size()),
             res.changed ? 1 : 0, committed ? 1 : 0);
    if (!res.changed)
        return;
    // 版本冲突导致矢量未回写（mutatePage 已放弃）：此时若仍按 res 重绘页缓存，
    // 页缓存会变成"已擦除"而矢量数据仍在 —— 表现为翻回该页（PageSwitch 依据
    // 矢量重建）擦除的笔迹复活。保持页缓存不动即与矢量一致（本次擦除不生效，
    // 用户可再次擦除），故此处直接返回。
    if (!committed) {
        LP_DEBUG("ERASER", "版本冲突放弃回写，跳过页缓存重绘以保持一致 page=%d",
                 task.pageIndex);
        return;
    }

    // 3) 局部重绘：脏矩形 = 橡皮路径外扩（橡皮半径 + 最大半线宽 + 余量），
    //    脏区先清透明，再把与脏区相交的笔迹按原顺序重绘（z 序保持）
    qreal maxWidth = 0.0;
    for (const Stroke& s : strokes)
        maxWidth = qMax(maxWidth, s.baseWidth);
    // 软笔权重可达 2.0：脏区半宽按 W（2W 宽度的一半）外扩，否则粗笔迹在
    // 脏区边界外的旧像素不会被清，擦除后残留一圈边缘。硬笔略保守无副作用。
    const qreal margin =
        qMax(kMinDirtyPadPx, capsulePhys * 0.5 + maxWidth * m_dpr + 2.0);
    const QRectF pathBB = pointsBoundingBoxPx(task.points, physSize);
    const QRect dirty = pathBB.adjusted(-margin, -margin, margin, margin)
                            .toAlignedRect()
                            .intersected(QRect(QPoint(0, 0), m_physSize));
    if (dirty.isEmpty())
        return;

    // 非当前页：矢量擦除已在上方回写完成（必须落盘，否则翻回该页擦除会复活），
    // 但页缓存不应为它建立/重绘，以免破坏"至多 1 页缓存"的内存约定
    if (task.pageIndex != m_currentPage) {
        LP_DEBUG("ERASER", "非当前页擦除：仅回写矢量 page=%d（当前=%d）",
                 task.pageIndex, m_currentPage);
        return;
    }

    {
        QMutexLocker locker(&m_imageMutex);
        QImage& img = ensurePage_locked(task.pageIndex);
        QPainter p(&img);
        p.setCompositionMode(QPainter::CompositionMode_Clear);
        p.fillRect(dirty, Qt::transparent);
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
        renderStrokes(p, res.strokes, &dirty);   // 内部按包围盒剔除不相交笔迹
        p.end();
    }
    emitDamage(QRegion(dirty));
}

// ==========================================================================
// ClearPage：清页缓存 + 清矢量数据
// ==========================================================================

void RenderWorkerImpl::processClearPage(const RenderTask& task)
{
    // 矢量数据不在此处清空：AppController::clearCurrentPage 已在 GUI 线程同步
    // 执行 replacePage(page, {}) 后才投递本任务。若渲染线程再清一次，会把
    // "清页返回后用户立即书写并 release"（appendStroke 已入库、其 AddSegment
    // 尚排在 ClearPage 之后未执行）的笔迹一并抹掉 —— 页缓存随后又画上该笔迹，
    // 形成"缓存有像素、矢量无数据"的分裂，翻页后该笔迹消失。
    // 此处只负责该页离屏位图清透明 + 整页 damage。
    QRect pageRect;
    {
        QMutexLocker locker(&m_imageMutex);
        // 该页的活动笔迹一并丢弃：清页后其后续 AddSegment 若继续整笔重绘，
        // 会把已清掉的笔画"画回来"（与 GUI 线程 abortStrokesForPage 对应）。
        for (auto it = m_activeInks.begin(); it != m_activeInks.end();) {
            if (it->page == task.pageIndex) {
                m_activeOrder.removeAll(it.key());
                it = m_activeInks.erase(it);
            } else {
                ++it;
            }
        }
        QImage& img = ensurePage_locked(task.pageIndex);
        img.fill(Qt::transparent);
        pageRect = QRect(QPoint(0, 0), img.size());
    }
    emitDamage(QRegion(pageRect));
}

// ==========================================================================
// PageSwitch / FullCompose：页缓存即合成图，切换当前页 + 整页 damage
// ==========================================================================

void RenderWorkerImpl::processPageSwitch(const RenderTask& task)
{
    // 锁内只做"当前页指针 + 几何"的读取与更新，页重建在锁外完成：
    // 密页重建（数百笔、数万点、4K 抗锯齿填充）可达数十毫秒，若持锁重建，
    // GUI 线程的 paintEvent 会在 withComposedImage 上排队等待，表现为翻页
    // 瞬间整窗冻结（随后落笔的 AddSegment 也要排在本任务之后）。
    QSize phys;
    {
        QMutexLocker locker(&m_imageMutex);
        m_currentPage = task.pageIndex;
        phys = m_physSize;
    }
    if (phys.isEmpty())
        return;
    // 目标页之外的活动笔迹直接回收：它们不会再收到 AddSegment（输入层按页
    // 丢弃），继续保留只会在该页整笔重绘时"复活"到错误页。
    // m_activeInks 仅渲染线程读写，不需要图像锁。
    for (auto it = m_activeInks.begin(); it != m_activeInks.end();) {
        if (it->page != m_currentPage) {
            m_activeOrder.removeAll(it.key());
            it = m_activeInks.erase(it);
        } else {
            ++it;
        }
    }
    // 目标页缓存就绪后必须从矢量数据全量重绘：
    // 本页位图此前可能已被 PageSwitch 淘汰（m_pages.clear()），
    // 仅新建空白页，不重绘则翻回后笔迹全部丢失。
    QImage img(phys, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    [[maybe_unused]] int strokeCount = 0;
    if (m_store) {
        const QVector<Stroke> strokes = m_store->pageStrokes(m_currentPage);
        strokeCount = strokes.size();
        if (!strokes.isEmpty()) {
            QPainter p(&img);
            renderStrokes(p, strokes, nullptr);
            p.end();
        }
    }
    // 目标页仍可能有活动笔迹（快速翻回未抬笔的页）：按活动点列补绘
    if (!m_activeInks.isEmpty()) {
        QPainter p(&img);
        renderActiveInks(p, QRect(QPoint(0, 0), phys), m_currentPage);
        p.end();
    }
    {
        QMutexLocker locker(&m_imageMutex);
        // 贯彻"至多 1 页缓存"的内存约定：仅保留当前页位图，
        // 其余页在翻走时释放（矢量数据仍在 InkStore，翻回时全量重建）
        m_pages.clear();
        m_pages.insert(m_currentPage, img);
    }
    LP_DEBUG("PAGE", "PageSwitch → %d (重建 %d 笔)", m_currentPage, strokeCount);
    emitDamage(QRegion(QRect(QPoint(0, 0), phys)));
}

void RenderWorkerImpl::processFullCompose()
{
    {
        QMutexLocker locker(&m_imageMutex);
        if (m_physSize.isEmpty())
            return;
        ensurePage_locked(m_currentPage);
    }
    emitDamage(QRegion(QRect(QPoint(0, 0), m_physSize)));
}

// ==========================================================================
// 几何 / DPR 变化：重建全部页缓存并全页合成
// ==========================================================================

void RenderWorkerImpl::processGeometry(const QRect& clientRect)
{
    if (clientRect == m_clientRect)
        return;
    m_clientRect = clientRect;

    QMutexLocker locker(&m_imageMutex);
    const QSize phys(qRound(clientRect.width() * m_dpr), qRound(clientRect.height() * m_dpr));
    m_physSize = phys;
    if (phys.isEmpty()) {
        m_pages.clear();   // 客户区失效（退出放映）：释放缓存
        LP_DEBUG("RENDER", "客户区失效，页缓存已释放");
        return;
    }
    rebuildAll_locked();
    LP_DEBUG("RENDER", "重建页缓存 %dx%d，共 %d 页",
             phys.width(), phys.height(), static_cast<int>(m_pages.size()));
    locker.unlock();
    emitDamage(QRegion(QRect(QPoint(0, 0), phys)));
}

void RenderWorkerImpl::applyDpr(double dpr)
{
    if (dpr <= 0.0 || qFuzzyCompare(dpr, m_dpr))
        return;
    m_dpr = dpr;
    if (m_clientRect.isEmpty())
        return;
    QMutexLocker locker(&m_imageMutex);
    m_physSize = QSize(qRound(m_clientRect.width() * m_dpr), qRound(m_clientRect.height() * m_dpr));
    rebuildAll_locked();
    locker.unlock();
    emitDamage(QRegion(QRect(QPoint(0, 0), m_physSize)));
}

void RenderWorkerImpl::onStoreCleared()
{
    {
        QMutexLocker locker(&m_imageMutex);
        m_pages.clear();
        m_activeInks.clear();   // 退出放映：活动笔迹一并回收，防止泄漏到下次会话
        m_activeOrder.clear();
        m_currentPage = 0;   // 重置页指针：防止重入放映后合成图指向残留旧页
        if (m_physSize.isEmpty())
            return;
    }
    emitDamage(QRegion(QRect(QPoint(0, 0), m_physSize)));   // 叠加窗口随之清屏
}

// ==========================================================================
// 私有绘制辅助（调用方须持有 m_imageMutex）
// ==========================================================================

void RenderWorkerImpl::emitDamage(const QRegion& physicalRegion)
{
    // 统一出口：物理像素脏区 → 逻辑坐标后发出。所有脏区都必须经此出口，
    // 否则 DPR≠1 时重绘落在错误位置（批注/擦除不实时显示的根因）。
    if (physicalRegion.isEmpty())
        return;
    emit regionDamaged(physToLogicalRegion(physicalRegion, m_dpr));
}

QImage& RenderWorkerImpl::ensurePage_locked(int page)
{
    const auto it = m_pages.find(page);
    if (it != m_pages.end())
        return it.value();
    QImage img(m_physSize, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    return m_pages.insert(page, img).value();
}

void RenderWorkerImpl::rebuildAll_locked()
{
    // 全量重建：全部已知页从矢量数据（InkStore）重画。
    // 书写中的笔迹尚未入库，须由活动笔迹表补绘（否则几何/DPR 变化瞬间
    // 进行中的笔画会整体消失，抬笔后才重新出现）。
    QHash<int, QImage> rebuilt;
    rebuilt.reserve(m_pages.size());
    for (auto it = m_pages.constBegin(); it != m_pages.constEnd(); ++it) {
        QImage img(m_physSize, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        if (m_store) {
            const QVector<Stroke> strokes = m_store->pageStrokes(it.key());
            if (!strokes.isEmpty()) {
                QPainter p(&img);
                renderStrokes(p, strokes, nullptr);
                p.end();
            }
        }
        if (!m_activeInks.isEmpty()) {
            QPainter p(&img);
            renderActiveInks(p, QRect(QPoint(0, 0), m_physSize), it.key());
            p.end();
        }
        rebuilt.insert(it.key(), img);
    }
    m_pages = rebuilt;
}

void RenderWorkerImpl::renderStrokes(QPainter& p, const QVector<Stroke>& strokes,
                                     const QRect* clip) const
{
    if (clip)
        p.setClipRect(*clip);
    const QSizeF physSize(m_physSize);
    for (const Stroke& s : strokes) {
        if (s.erased || s.points.isEmpty())
            continue;
        // 同一笔迹的"已入库副本"与"活动表副本"不能同时绘制：
        // 入库发生在抬笔、EndStroke 尚未处理时，此时应由活动点列负责显示，
        // 否则同一笔会被按两套权重画两次（收锋处变粗，且与重建不一致）。
        if (s.strokeId > 0 && m_activeInks.contains(s.strokeId))
            continue;
        if (!clip) {
            drawStrokePoints(p, s.points, s.color, s.baseWidth * m_dpr);
            continue;
        }
        // 局部重绘只画落在脏区内的一小段点列：长笔迹的路径构建 + 抗锯齿填充
        // 成本与整笔长度成正比（实测 200 点/笔 ≈ 17ms），而橡皮、收锋窗口等
        // 局部重绘的脏区往往只有几十像素。先用笔迹包围盒（O(1) 缓存）剔除
        // 不相交的笔迹，再只扫描相交笔迹的点列。
        // 软笔权重可达 2.0（半径为 W），局部重绘的裁剪/剔除必须按 W 外扩，
        // 否则脏区边界处的粗笔迹段会被截掉，出现缺口或边缘缺失。
        const qreal pad = dirtyPadPx(s.baseWidth * m_dpr);
        const QRectF bbPx = strokeBBoxPx(s, physSize);
        if (!bbPx.adjusted(-pad, -pad, pad, pad).intersects(QRectF(*clip)))
            continue;
        drawStrokeClipped(p, s, QRectF(*clip), pad, physSize);
    }
}

void RenderWorkerImpl::drawStrokeClipped(QPainter& p, const Stroke& s, const QRectF& clip,
                                         qreal pad, const QSizeF& physSize) const
{
    const int n = s.points.size();
    const QRectF c = clip.adjusted(-pad, -pad, pad, pad);
    // 与脏区相交的点 / 跨越脏区的线段都纳入绘制集合
    QVector<char> keep(n, 0);
    QPointF prev = toPixel(s.points[0], physSize);
    keep[0] = c.contains(prev) ? 1 : 0;
    for (int i = 1; i < n; ++i) {
        const QPointF cur = toPixel(s.points[i], physSize);
        if (c.contains(cur))
            keep[i] = 1;
        if (!keep[i] && !keep[i - 1]) {
            // 两端都在脏区外：线段自身仍可能穿过脏区（事件间隔大时点距长）
            const QRectF seg = QRectF(prev, cur).normalized();
            if (seg.intersects(c)) {
                keep[i] = 1;
                keep[i - 1] = 1;
            }
        }
        prev = cur;
    }
    // 向两侧各扩一个点：脏区附近的线段可能有一端落在脏区外，只画单点圆盘会在
    // 该点外侧留下细缝（快速书写时点距大，缝隙可见）。用快照做扩展，避免
    // 边遍历边扩张导致"一个点带出整条笔迹"（那样局部重绘退化为整笔绘制）。
    const QVector<char> base = keep;
    for (int i = 0; i < n; ++i) {
        if (!base[i])
            continue;
        if (i > 0)
            keep[i - 1] = 1;
        if (i + 1 < n)
            keep[i + 1] = 1;
    }
    // 所有连续子段合并进【同一条轮廓】后只 fillPath 一次（文档 7.1：
    // "单一闭合轮廓 + WindingFill，整条笔只 fillPath 一次"）：笔迹多次进出
    // 脏区时，若逐子段各自 fillPath，子段在脏区内的抗锯齿边缘会二次覆盖，
    // 接缝处出现深点/亮缝。
    QPainterPath ribbon;
    for (int i = 0; i < n;) {
        if (!keep[i]) {
            ++i;
            continue;
        }
        int j = i;
        while (j + 1 < n && keep[j + 1])
            ++j;
        // 只有单点也追加（圆盘）：否则单点笔迹（轻点圆点）在橡皮局部重绘后
        // 会整点消失
        appendRibbon(ribbon, s.points.mid(i, j - i + 1), physSize,
                     s.baseWidth * m_dpr);
        i = j + 1;
    }
    if (!ribbon.isEmpty())
        fillRibbon(p, ribbon, s.color);
}

void RenderWorkerImpl::renderActiveInks(QPainter& p, const QRect& clip, int page) const
{
    if (clip.isEmpty())
        return;
    p.setClipRect(clip);
    const QSizeF physSize(m_physSize);
    for (int id : m_activeOrder) {
        const auto it = m_activeInks.constFind(id);
        if (it == m_activeInks.constEnd() || it->page != page)
            continue;
        const Stroke& s = it->stroke;
        if (s.points.isEmpty())
            continue;
        // 软笔权重可达 2.0（半径为 W），按 W 外扩而不是 W/2。
        const qreal pad = dirtyPadPx(s.baseWidth * m_dpr);
        drawStrokeClipped(p, s, QRectF(clip), pad, physSize);
    }
}

void RenderWorkerImpl::drawStrokePoints(QPainter& p, const QVector<InkPoint>& pts,
                                        const QColor& color, qreal baseWidthPhys) const
{
    if (pts.isEmpty())
        return;
    // 整笔构建成【一条闭合轮廓】（+侧去程→末端圆帽→-侧回程→起笔圆帽，
    // WindingFill），随后只 fillPath 一次 —— 见 appendRibbon / fillRibbon。
    // 旧实现按段独立 setPen(宽度) + drawLine：每个线段的两个圆帽互相重叠，
    // 外轮廓呈"串珠/扇贝"状，且逐段光栅化导致接缝覆盖率无法合并。
    QPainterPath ribbon;
    appendRibbon(ribbon, pts, QSizeF(m_physSize), baseWidthPhys);
    fillRibbon(p, ribbon, color);
}

// 抗锯齿填充一条笔迹轮廓（文档 06 第 7.1 节：低分辨率屏的边缘抗锯齿）。
//
// 基准手段：QPainter::Antialiasing 开启 + 纯填充不描边（NoPen/SolidPattern）+
// WindingFill 单条轮廓一次 fillPath + 脏区外扩 4px（dirtyPadPx）。Qt 光栅引擎按
// 像素被轮廓覆盖的面积占比产生 0..255 覆盖率 alpha，再与背景混合 —— 边缘那圈
// 过渡色就是覆盖率混合结果，不是额外画的浅色描边。
//
// 低分辨率屏增强（7.1 节末段）：DPR≈1 且物理分辨率不高时，一个设备像素相对
// 笔宽占比大，Qt 原生覆盖率只有单像素过渡，斜边/曲边仍能看出台阶。这里在离屏
// 2x 缓冲上绘制再按 2x2 预乘盒式平均回 1x（等效 4 倍采样），边缘灰度过渡更
// 细腻、锯齿感更弱；HiDPI（DPR ≥ 1.25）或 1440p 以上高分屏物理像素已足够细，
// 不启用（也避免 4K/DPR=1 时整屏笔迹的离屏缓冲膨胀到上百 MB）。
void RenderWorkerImpl::fillRibbon(QPainter& p, const QPainterPath& ribbon,
                                  const QColor& color) const
{
    if (ribbon.isEmpty())
        return;
    p.save();
    // 抗锯齿：页缓存是不带覆盖率的 ARGB32 位图，不开此项时笔画边缘直接按
    // 像素中心取整 → 阶梯状硬边
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);

    // 低分屏判定：DPR≈1（1x 缩放）且物理像素总量不超过 1080p 级别
    // （1920×1200 ≈ 2.3M；2560×1440 及以上不启用）
    const qint64 physPixels = qint64(m_physSize.width()) * qint64(m_physSize.height());
    const bool superSample = m_dpr > 0.0 && m_dpr < 1.25 && physPixels > 0
                             && physPixels <= qint64(1920) * 1200;
    if (!superSample) {
        p.setBrush(color);
        p.fillPath(ribbon, color);
        p.restore();
        return;
    }

    constexpr int S = 2;
    // 只光栅化【轮廓包围盒 ∩ 当前裁剪区 ∩ 页缓存】。局部重绘（书写/擦除）
    // 的目标区很小，不会为一条长笔迹分配整笔包围盒大小的离屏缓冲。
    QRectF area = ribbon.boundingRect().adjusted(-1.0, -1.0, 1.0, 1.0);
    if (p.hasClipping())
        area = area.intersected(p.clipBoundingRect());
    const QRect devRect(0, 0, p.device()->width(), p.device()->height());
    area = area.intersected(QRectF(devRect));
    const QRect target = area.toAlignedRect();
    if (target.isEmpty()) {
        p.restore();
        return;
    }

    QImage hi(QSize(target.width() * S, target.height() * S),
              QImage::Format_ARGB32_Premultiplied);
    hi.fill(Qt::transparent);
    {
        QPainter hp(&hi);
        hp.setRenderHint(QPainter::Antialiasing, true);
        hp.scale(S, S);
        hp.translate(-target.x(), -target.y());
        hp.fillPath(ribbon, color);
    }

    // S×S 预乘盒式平均（预乘空间线性平均才正确）：每通道 (sum + S²/2) / S²
    QImage lo(target.size(), QImage::Format_ARGB32_Premultiplied);
    lo.fill(Qt::transparent);
    const int half = (S * S) / 2;
    for (int y = 0; y < target.height(); ++y) {
        const QRgb* r0 = reinterpret_cast<const QRgb*>(hi.constScanLine(y * S));
        const QRgb* r1 = reinterpret_cast<const QRgb*>(hi.constScanLine(y * S + 1));
        QRgb* dst = reinterpret_cast<QRgb*>(lo.scanLine(y));
        for (int x = 0; x < target.width(); ++x) {
            const QRgb a = r0[x * S], b = r0[x * S + 1];
            const QRgb c = r1[x * S], d = r1[x * S + 1];
            dst[x] = qRgba((qRed(a) + qRed(b) + qRed(c) + qRed(d) + half) / (S * S),
                           (qGreen(a) + qGreen(b) + qGreen(c) + qGreen(d) + half) / (S * S),
                           (qBlue(a) + qBlue(b) + qBlue(c) + qBlue(d) + half) / (S * S),
                           (qAlpha(a) + qAlpha(b) + qAlpha(c) + qAlpha(d) + half) / (S * S));
        }
    }
    // 1:1 贴回页缓存（不重采样）：绘制前的页缓存脏区已被清透明，SourceOver
    // 等价于直接写入；多条笔迹重叠时按 z 序正常混合。
    p.setRenderHint(QPainter::SmoothPixmapTransform, false);
    p.drawImage(target.topLeft(), lo);
    p.restore();
}

// ==========================================================================
// RenderThread
// ==========================================================================

RenderThread::RenderThread(lp::InkStore* store, lp::PenSettings* settings, QObject* parent)
    : QThread(parent)
{
    m_worker = new RenderWorkerImpl(store, settings);   // 无 parent（跨线程归属）
    m_worker->moveToThread(this);
}

RenderThread::~RenderThread()
{
    quit();
    wait();
    delete m_worker;   // 线程已停止，可安全删除
    m_worker = nullptr;
}

} // namespace lp
