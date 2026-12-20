#pragma once
// ============================================================================
// Contracts.h —— loongpen 跨模块接口契约（唯一事实来源）
// 所有并行开发模块（Task2~Task7）严格按本文件的类名/方法名/信号名实现与对接。
// 修改本文件前必须同步所有并行任务。
//
// 说明：
//   - 本文件中的接口类含 Q_OBJECT，依赖根 CMakeLists 的 CMAKE_AUTOMOC ON
//     自动生成 moc，无需手写 .cpp。
//   - xcb_window_t 本质为 quint32，为避免 xcb/xcb.h 头文件依赖，
//     信号签名统一使用 quint32 windowId（无 XCB 构建时同样成立）。
// ============================================================================

#include <QObject>
#include <QRect>
#include <QRectF>
#include <QColor>
#include <QPointF>
#include <QSizeF>
#include <QVector>
#include <QRegion>
#include <functional>

namespace lp {

// WPS 放映状态
enum class SlideState { Idle, Windowed, FullscreenPlaying };

// 归一化笔迹点（0~1，相对 WPS 放映客户区）
struct InkPoint {
    QPointF pos;             // 归一化坐标
    // 0~1 半宽权重（= 鸿合 width*2/W 的归一化）：
    // 硬笔恒为 1.0；软笔行笔 1.0，抬笔末 100ms 窗口内线性降到 0.5。
    // 渲染层只认这个值，保证实时增量与翻页重建的像素完全一致。
    qreal pressure = 1.0;
};

// 一条笔画
struct Stroke {
    QVector<InkPoint> points;
    qreal baseWidth = 5.0;   // 逻辑像素 1~20（必须与 PenSettings 出厂值一致）
    QColor color;
    bool erased = false;     // EraserEngine 分割后废弃段标记（内存回收用）
    // 书写期唯一标识（0=无/旧数据）。渲染线程据此识别"本笔仍在书写中"，
    // 保证入库副本与活动副本不会同时绘制。
    int strokeId = 0;
    // 归一化点集包围盒缓存（性能用）。橡皮快筛与局部重绘剔除据此把
    // "每条笔迹遍历全部点"降为 O(1)；points 一旦变化必须置 bboxValid=false。
    QRectF bbox;
    bool bboxValid = false;
};

// 重算某条笔迹的归一化包围盒（O(点数)）。仅在 points 变化后调用一次。
inline void recomputeStrokeBBox(Stroke& s)
{
    s.bbox = QRectF();
    s.bboxValid = false;
    if (s.points.isEmpty())
        return;
    qreal minX = s.points.front().pos.x();
    qreal maxX = minX;
    qreal minY = s.points.front().pos.y();
    qreal maxY = minY;
    for (const InkPoint& p : s.points) {
        minX = qMin(minX, p.pos.x());
        maxX = qMax(maxX, p.pos.x());
        minY = qMin(minY, p.pos.y());
        maxY = qMax(maxY, p.pos.y());
    }
    s.bbox = QRectF(QPointF(minX, minY), QPointF(maxX, maxY));
    s.bboxValid = true;
}

// 取归一化包围盒（无缓存时就地计算）。零宽/零高是合法值（正交直线），
// 调用方必须先按线宽外扩再判相交。
inline QRectF strokeBBoxNormalized(const Stroke& s)
{
    if (s.bboxValid)
        return s.bbox;
    Stroke tmp;
    tmp.points = s.points;
    recomputeStrokeBBox(tmp);
    return tmp.bbox;
}

// 归一化包围盒 → 物理像素
inline QRectF strokeBBoxPx(const Stroke& s, const QSizeF& physSize)
{
    const QRectF n = strokeBBoxNormalized(s);
    if (s.points.isEmpty())
        return QRectF();
    return QRectF(n.x() * physSize.width(), n.y() * physSize.height(),
                  n.width() * physSize.width(), n.height() * physSize.height());
}

// 渲染任务类型
enum class RenderTaskType {
    AddSegment,    // 增量绘制一段（含平滑后点列）
    ErasePath,     // 橡皮路径擦除
    ClearPage,     // 清页
    PageSwitch,    // 翻页：整页缓存合成（唯一允许的全页操作）
    FullCompose,   // 几何变化/expose 全量合成
    // 抬笔：把该笔从渲染侧活动表摘除。若 points 非空（软笔收锋窗口），
    // 先把其包围盒清透明、再从 InkStore 已入库矢量重绘该区域 —— 收锋回改了
    // 这段的宽度，已画像素必须按新宽度覆盖。窗口很小，成本可忽略。
    EndStroke
};

struct RenderTask {
    RenderTaskType type = RenderTaskType::AddSegment;
    int pageIndex = 0;
    QVector<InkPoint> points;  // AddSegment: 新增平滑点；ErasePath: 橡皮路径
    qreal diameter = 0.0;      // ErasePath 橡皮直径（逻辑px，取值 32/64/128）
                               // 注意：字段名为直径（diameter），勿按"半径"理解
    // AddSegment 专用：笔画开始时锁定的颜色/线宽（与 Stroke 入库值同源）。
    // baseWidth<=0 或 color 无效时渲染线程回退当前全局设置（旧任务兼容）。
    // 若用全局实时值，书写中途改色/改宽会导致同一笔画前半段与后半段不一致，
    // 且与翻页重建（按入库锁定值）的像素分裂。
    QColor color;              // 默认无效 QColor → 回退
    qreal baseWidth = 0.0;     // 0 → 回退
    // AddSegment/EndStroke 专用：书写期唯一标识（-1=非活动笔迹）。
    int strokeId = -1;
    // AddSegment 专用：>=0 时表示"替换活动笔迹点列从该下标起的尾部"，
    // points 是该尾段的新完整内容（而非追加）。软笔末尾 100ms 回锋窗口
    // 会持续改写最近几十个点的权重，必须替换而不能追加。
    int replaceFrom = -1;
};

// ============================================================================
// WPS 状态同步对外契约（Task2 实现）
//
// 放映状态（slideshowEntered/Exited）的唯一来源是 WPS 加载项桥：
// 加载项报放映中才进入；报退场才退出（官方 end 事件即时，show=0 需持续
// 一个确认窗口以吸收判定抖动，或心跳中断超时兜底）。
// XCB 窗口特征与 D-Bus 状态属性都不参与该判定；
// clientGeometryChanged 只描述放映窗口客户区几何（供叠加层/侧边栏贴合）。
// ============================================================================
class WpsMonitor : public QObject {
    Q_OBJECT
public:
    explicit WpsMonitor(QObject* parent = nullptr) : QObject(parent) {}
    virtual ~WpsMonitor() = default;

    virtual void start() = 0;
    virtual SlideState state() const = 0;
    virtual int currentPage() const = 0;
    // 放映总页数（WPS 官方 ActivePresentation.Slides.Count，经加载项桥汇入
    // PageTracker）；0 = 未知。页码角标按 spec 不显示，本接口供对外查询。
    virtual int totalPages() const = 0;
    // 以下三条是**兜底**路径（D-Bus → XTEST）：首选路径是 WpsBridge 的加载项
    // 命令通道（WPS 进程内用官方 JSAPI 执行），由 AppController 先尝试。
    virtual bool gotoNextPage() = 0;   // 兜底：D-Bus → XTEST PageDown
    virtual bool gotoPrevPage() = 0;   // 兜底：D-Bus → XTEST PageUp
    virtual bool stopSlideshow() = 0;  // 兜底：D-Bus → XTEST Esc

signals:
    void slideshowEntered();
    void slideshowExited();
    // 页码不再由本契约发布：页身份的唯一判定者是独立模块 PageTracker
    //（src/wps/PageTracker.h），它只在**确认真实翻页**时发 pageConfirmed，
    // 页内动画步进不产生任何页码信号。AppController 直接订阅 PageTracker。
    void clientGeometryChanged(const QRect& clientRect);  // 放映客户区（屏幕坐标）
};

// ============================================================================
// XCB 窗口跟踪对外契约（Task3 实现）
// ============================================================================
class XcbTracker : public QObject {
    Q_OBJECT
public:
    explicit XcbTracker(QObject* parent = nullptr) : QObject(parent) {}
    virtual ~XcbTracker() = default;

    virtual void start() = 0;

signals:
    void wpsFullscreenWindowChanged(quint32 windowId);  // 找到/丢失全屏放映窗口（0=丢失）
    void clientGeometryChanged(const QRect& clientRect);
};

// ============================================================================
// 笔迹存储对外契约（Task4 实现，仅内存，按页隔离，退出全屏清空）
// ============================================================================
class InkStore : public QObject {
    Q_OBJECT
public:
    explicit InkStore(QObject* parent = nullptr) : QObject(parent) {}
    virtual ~InkStore() = default;

    virtual void clearAll() = 0;                      // 退出全屏调用
    virtual QVector<Stroke> pageStrokes(int page) const = 0;
    virtual void replacePage(int page, const QVector<Stroke>& strokes) = 0; // 橡皮分割后回写
};

// ============================================================================
// 渲染线程对外契约（Task4 实现）
// ============================================================================
class RenderWorker : public QObject {
    Q_OBJECT
public:
    explicit RenderWorker(QObject* parent = nullptr) : QObject(parent) {}
    virtual ~RenderWorker() = default;

    virtual void submit(const RenderTask& task) = 0;       // 线程安全投递
    virtual void setGeometry(const QRect& clientRect) = 0; // 客户区变化

signals:
    // 供叠加窗口 repaint 脏区。坐标系为 Qt 逻辑坐标（客户区局部），
    // 与 OverlayWindow::update() 一致；渲染线程内部页缓存为物理像素，
    // 发出前必须按 DPR 换算（DPR≠1 时透传物理坐标会把重绘调度到错误位置）
    void regionDamaged(const QRegion& region);
};

// 触控模式
enum class InkMode { None, Pen, Eraser };

// 笔型：硬笔=恒定粗细；软笔=整笔满宽、抬笔末 100ms 内收锋到半宽（鸿合笔型 2）。
enum class PenKind { Hard, Soft };

// ============================================================================
// 全局软笔/橡皮参数（Task6 实现，单例，左右双向同步）
// ============================================================================
class PenSettings : public QObject {
    Q_OBJECT
public:
    explicit PenSettings(QObject* parent = nullptr) : QObject(parent) {}
    virtual ~PenSettings() = default;

    virtual QColor penColor() const = 0;
    virtual qreal penWidth() const = 0;   // 1~20
    virtual int eraserSize() const = 0;   // 逻辑直径 32/64/128（默认 64）
    virtual PenKind penKind() const = 0;  // 硬笔/软笔（默认软笔）

signals:
    void penColorChanged(const QColor&);
    void penWidthChanged(qreal);
    void eraserSizeChanged(int);
    void penKindChanged(lp::PenKind);
};

} // namespace lp
