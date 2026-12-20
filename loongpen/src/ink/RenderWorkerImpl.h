#pragma once
// ============================================================================
// RenderWorkerImpl.h —— lp::RenderWorker 契约实现 + RenderThread 线程包装（Task4）
//
// 线程模型：
//   - RenderWorkerImpl 创建后由 RenderThread::moveToThread 转移到渲染线程；
//   - submit()/setGeometry()/setDevicePixelRatio() 可在【任意线程】调用，
//     内部经 QMetaObject::invokeMethod(Qt::QueuedConnection) 排队到渲染线程
//     顺序执行（submit 与 setGeometry 天然保序）；
//   - withComposedImage() 仅限 GUI 线程调用，供叠加窗口 paintEvent 无撕裂绘制；
//   - regionDamaged 信号在渲染线程发出，接收方（OverlayWindow）跨线程自动排队。
//
// 合成图语义（供 Task7 集成）：
//   "合成图" = 当前页的离屏 QImage 页缓存（Format_ARGB32_Premultiplied，透明底，
//   尺寸=客户区物理像素）。不单独维护合成缓冲：withComposedImage 在互斥锁保护下
//   把当前页缓存以 const 引用直接交给回调，调用方在锁内完成绘制，天然无撕裂。
//   PageSwitch/FullCompose 因此只是"切换当前页指针 + 全页 damage"，
//   书写路径（AddSegment）只产生脏矩形 damage，绝无全页重绘。
// ============================================================================

#include "common/Contracts.h"
#include <QHash>
#include <QImage>
#include <QMetaType>
#include <QMutex>
#include <QRegion>
#include <QSize>
#include <QThread>
#include <functional>

class QPainter;
class QPainterPath;

namespace lp {

class InkStoreImpl;

class RenderWorkerImpl : public RenderWorker {
    Q_OBJECT
public:
    // store/settings 由调用方（Task7）创建并保证生命周期；均不被本类持有删除
    RenderWorkerImpl(lp::InkStore* store, lp::PenSettings* settings, QObject* parent = nullptr);
    ~RenderWorkerImpl() override;

    // —— lp::RenderWorker 契约（任意线程可调）——
    void submit(const RenderTask& task) override;        // 线程安全投递（排队到渲染线程）
    void setGeometry(const QRect& clientRect) override;  // 客户区变化：重建缓存并全页合成

    // —— 扩展接口（非契约）——
    // 设备像素比（默认 1.0）。逻辑px→物理px 换算与页缓存重建都依赖它。
    // 任意线程可调；与 setGeometry 一样排队保序。
    void setDevicePixelRatio(qreal dpr);

    // 无撕裂取合成图：互斥锁保护下以当前页缓存（const 引用）调用回调。
    // 约束：仅 GUI 线程调用；回调内【禁止】再调用本对象的任何方法
    //（非递归锁，重入死锁）；不得在回调外继续持有该引用。
    // 客户区未就绪时回调收到空 QImage()，调用方需判空。
    void withComposedImage(const std::function<void(const QImage&)>& fn) const;

private slots:
    void processTask(const lp::RenderTask& task);
    void processGeometry(const QRect& clientRect);
    void applyDpr(double dpr);
    void onStoreCleared();   // InkStoreImpl::allCleared → 同步清空页缓存

private:
    // 书写中的活动笔迹（渲染线程私有）：每次 AddSegment 把增量点并入整笔，
    // 随后整笔重绘其包围盒。这样一笔始终由【一条路径】一次填充，
    // 不会出现"增量分段各自填充、接缝处抗锯齿覆盖率二次叠加"。
    struct ActiveInk {
        Stroke stroke;
        int page = 0;
    };

    // 以下方法均在 m_imageMutex 已加锁前提下调用
    QImage& ensurePage_locked(int page);      // 取/建某页透明缓存
    void rebuildAll_locked();                 // 按当前几何+DPR 从矢量数据重建全部页缓存
    void emitDamage(const QRegion& physicalRegion);   // 物理脏区→逻辑坐标后 emit
    // 绘制某页的活动笔迹（clip 剔除不相交者）；z 序按 m_activeOrder（起笔先后）
    void renderActiveInks(QPainter& p, const QRect& clip, int page) const;
    void renderStrokes(QPainter& p, const QVector<Stroke>& strokes, const QRect* clip) const;
    // 局部重绘辅助：只绘制落入 clip（外扩 pad）的子段，成本与脏区而非整笔长度相关。
    void drawStrokeClipped(QPainter& p, const Stroke& s, const QRectF& clip, qreal pad,
                           const QSizeF& physSize) const;
    void drawStrokePoints(QPainter& p, const QVector<InkPoint>& pts,
                          const QColor& color, qreal baseWidthPhys) const;
    // 抗锯齿填充一条笔迹轮廓：开启 Antialiasing + 单次 fillPath（WindingFill）。
    // DPR≈1 的低分辨率屏再走 2x 超采样离屏绘制 + 2x2 盒式下采样（pen/docs 06 7.1）。
    void fillRibbon(QPainter& p, const QPainterPath& ribbon, const QColor& color) const;

    void processAddSegment(const RenderTask& task);
    void processEndStroke(const RenderTask& task);
    void processErasePath(const RenderTask& task);
    void processClearPage(const RenderTask& task);
    void processPageSwitch(const RenderTask& task);
    void processFullCompose();

    lp::InkStore* m_store = nullptr;        // 矢量笔迹事实来源（全量重建/擦除回写）
    InkStoreImpl* m_storeImpl = nullptr;    // 同上（Impl 具体类型：原子擦除 mutatePage）
    lp::PenSettings* m_settings = nullptr;  // 颜色/线宽（getter 线程安全）

    mutable QMutex m_imageMutex;            // 保护以下图像状态（与 withComposedImage 互斥）
    QHash<int, QImage> m_pages;             // 页号 → 离屏页缓存（物理像素、透明底）
    int m_currentPage = 0;                  // 当前合成页
    QRect m_clientRect;                     // 客户区（逻辑坐标）
    qreal m_dpr = 1.0;                      // 设备像素比
    QSize m_physSize;                       // 客户区物理像素尺寸（空=几何未就绪）
    // 活动笔迹表（只在渲染线程读写；m_activeOrder 为 z 序）
    QHash<int, ActiveInk> m_activeInks;
    QVector<int> m_activeOrder;
};

// ============================================================================
// RenderThread —— QThread 包装：持有 worker 并 moveToThread，默认 exec() 事件循环
// 驱动队列化任务。析构自动 quit+wait+释放 worker。
// ============================================================================
class RenderThread : public QThread {
    Q_OBJECT
public:
    RenderThread(lp::InkStore* store, lp::PenSettings* settings, QObject* parent = nullptr);
    ~RenderThread() override;

    RenderWorkerImpl* worker() const { return m_worker; }

private:
    RenderWorkerImpl* m_worker = nullptr;   // 隶属本线程；析构时在线程停止后删除
};

} // namespace lp

// RenderTask 经 queued connection 跨线程投递所需
Q_DECLARE_METATYPE(lp::RenderTask)
