// ============================================================================
// OverlayWindow.cpp —— 透明置顶批注叠加窗口（Task3）
// ============================================================================

#include "x11/OverlayWindow.h"

#include "common/Contracts.h"
#include "common/DebugLog.h"
#include "ink/InkInputHandler.h" // Task4 提供的抽象输入处理器

#include <QMouseEvent>
#include <QPainter>
#include <QTouchEvent>

#include <cmath>

namespace lp {

OverlayWindow::OverlayWindow(QWidget* parent)
    : QWidget(parent,
              Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool |
                  Qt::X11BypassWindowManagerHint) // bypass WM ≈ skip-taskbar + 不受 WM 摆布
{
    setAttribute(Qt::WA_TranslucentBackground);   // 透明叠加层
    setAttribute(Qt::WA_AcceptTouchEvents, true); // QWidget 接收触控事件的前提
    // WA_X11DoNotAcceptFocus 只阻止窗口获得键盘焦点，不影响鼠标/触控事件投递：
    // 若缺省，点击叠加层后 Qt xcb 会 set_input_focus，焦点离开 WPS 导致
    // XTEST 兜底翻页/Esc 与 WPS 快捷键全部失效（D-Bus 降级场景致命）
    setAttribute(Qt::WA_X11DoNotAcceptFocus);
    setAttribute(Qt::WA_ShowWithoutActivating);   // show 不抢键盘焦点（WPS 放映快捷键不受影响）
    setFocusPolicy(Qt::NoFocus);                  // 点击不夺焦点；触控/鼠标投递不依赖焦点
    setAutoFillBackground(false);
}

OverlayWindow::~OverlayWindow() = default;

void OverlayWindow::followGeometry(const QRect& clientRect)
{
    if (clientRect.isEmpty()) {
        // 客户区失效（退出全屏等）：隐藏叠加层
        m_clientRect = QRect();
        // 预览圆按旧客户区的本地坐标定位，几何失效后必须清除，避免下次
        // 显示时把残留圆画在错误位置
        m_eraserCursor = QRectF();
        m_eraserCursorVisible = false;
        if (isVisible())
            hide();
        return;
    }
    if (clientRect == m_clientRect && isVisible())
        return;

    m_clientRect = clientRect;
    // 几何变化后旧的本地圆心不再对应新的客户区原点，先清除；
    // 若擦除仍在进行，下一次 move 事件会按新坐标重新显示
    m_eraserCursor = QRectF();
    m_eraserCursorVisible = false;

    if (m_renderer) {
        m_renderer->setGeometry(clientRect); // 渲染线程同步新几何
        requestFullCompose();                // 先备好像素，再 show/update —— 避免闪烁
    }

    setGeometry(clientRect); // 严格贴合客户区
    if (!isVisible()) {
        show();
        raise();
    }
    // 几何变化属 FullCompose 场景，允许全窗口重绘
    update();
    LP_DEBUG("WIN", "叠加层贴合客户区: %d,%d %dx%d",
             clientRect.x(), clientRect.y(), clientRect.width(), clientRect.height());
}

void OverlayWindow::setRenderer(RenderWorker* renderer)
{
    if (m_renderer == renderer)
        return;
    if (m_renderer)
        m_renderer->disconnect(this); // 断开旧渲染器的信号连接
    m_renderer = renderer;
    if (m_renderer) {
        // 脏区局部重绘；区域为全窗口仅出现在 PageSwitch / FullCompose（由 Task4 决定）
        connect(m_renderer, &RenderWorker::regionDamaged, this,
                [this](const QRegion& region) {
                    if (!region.isEmpty())
                        update(region);
                });
        if (!m_clientRect.isEmpty())
            m_renderer->setGeometry(m_clientRect);
    }
}

void OverlayWindow::setComposePainter(ComposePainter painter)
{
    m_composePainter = std::move(painter);
}

void OverlayWindow::setInputHandler(InkInputHandler* handler)
{
    m_inputHandler = handler;
}

void OverlayWindow::setInkActive(bool active)
{
    m_inkActive = active;
    if (!active) {
        m_tapSent = false;
        // 批注/橡皮停用：预览圆不应残留（重绘旧圆区，从页缓存恢复画面）
        setEraserCursor(QPointF(), 0.0, false);
    }
}

void OverlayWindow::setCanvasTapHandler(std::function<void()> handler)
{
    m_canvasTap = std::move(handler);
}

void OverlayWindow::setEraserCursor(const QPointF& globalPos, qreal diameter, bool visible)
{
    QRectF next;
    if (visible && diameter > 0.0 && !m_clientRect.isEmpty()) {
        // 全局 → 本窗口局部（逻辑坐标）：叠加层严格贴合客户区，ptr 即窗口原点
        const QPointF local = globalPos - QPointF(mapToGlobal(QPoint(0, 0)));
        next = QRectF(local.x() - diameter * 0.5, local.y() - diameter * 0.5,
                      diameter, diameter);
    }

    // 只重绘 旧圆/新圆各自区域（外加描边/抗锯齿余量）：移动光标不应触发整窗
    // blit。两区分别 update（Qt 以区域累积），不能合并成一个包围矩形 —— 快速
    // 拖动时包围矩形会把两圆之间的大片区域也重绘。
    // 旧圆区域随后会被 paintEvent 从页缓存重新拷回，因此不会留下残影。
    constexpr qreal kPad = 3.0;
    const QRectF oldDirty = m_eraserCursor.isEmpty()
                                ? QRectF()
                                : m_eraserCursor.adjusted(-kPad, -kPad, kPad, kPad);
    const QRectF newDirty = next.isEmpty()
                                ? QRectF()
                                : next.adjusted(-kPad, -kPad, kPad, kPad);

    m_eraserCursor = next;
    m_eraserCursorVisible = !next.isEmpty();
    if (!oldDirty.isEmpty())
        update(oldDirty.toAlignedRect());
    if (!newDirty.isEmpty())
        update(newDirty.toAlignedRect());
}

void OverlayWindow::handleCanvasTap([[maybe_unused]] const char* source)
{
    if (m_inkActive || !m_canvasTap)
        return;
    LP_DEBUG("TOUCH", "穿透未生效：画面点击由本工具代为翻页（%s）", source);
    m_canvasTap();
}

void OverlayWindow::paintEvent(QPaintEvent* event)
{
    if (m_composePainter) {
        m_composePainter([this, event](const QImage& img) {
            if (img.isNull())
                return;
            QPainter p(this);
            // 页缓存（合成图）是物理像素，而窗口绘制使用逻辑坐标：DPR≠1 时两者
            // 天然存在倍数差。若直接按逻辑矩形 drawImage，Qt 必须重采样，而
            // SmoothPixmapTransform 默认关闭 → 最近邻按整点取样，抗锯齿边缘那圈
            // 半透明像素被整粒丢弃，笔迹外缘退化成硬阶梯（HiDPI 屏上肉眼可见的
            // "像素方块"）。
            // 这里把画笔坐标反向缩放回物理像素，让目标矩形与源矩形同位置、同尺寸，
            // Qt 走 1:1 blit 路径，覆盖率像素原样搬运，抗锯齿得以保留。
            const qreal dpr = devicePixelRatioF() > 0.0 ? devicePixelRatioF() : 1.0;
            // 页缓存尺寸应与窗口物理尺寸一致（同一 clientRect × 同一 DPR）。仅在
            // 几何/resize 过渡帧里渲染线程尚未重建、差异 ≥2px 时才退回按比例缩放
            // （开平滑，保覆盖率）：否则 1:1 会把旧尺寸的图贴在左上角，余下区域
            // 一帧空白。1px 以内（qRound 与平台取整差异）仍走 1:1，最外一列/行
            // 交由透明叠加层透出，不影响内容。
            const QSize expect(qRound(width() * dpr), qRound(height() * dpr));
            if (qAbs(img.width() - expect.width()) > 1
                || qAbs(img.height() - expect.height()) > 1) {
                p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                p.drawImage(QRectF(0, 0, width(), height()), img, QRectF(img.rect()));
                return;
            }
            p.scale(1.0 / dpr, 1.0 / dpr);   // 此后一律按物理像素坐标绘制
            // 只重绘事件脏区对应的源区：整页 blit 在 HiDPI 大屏上代价高
            // （4K 约 33MB/帧），书写/擦除的局部 damage 应只搬运对应源区。
            // 按 region 的每个矩形分别搬运，而不是用 region 的包围盒：
            // 橡皮快速拖动时新旧预览圆是两块互不相连的小区域，包围盒会把
            // 中间大片无关像素一起搬运。向外取整并各留 1 物理px，防止取整
            // 把边缘行/列漏在重绘区外。
            const QRegion dirtyRegion = event->region();
            for (const QRect& dirty : dirtyRegion) {
                const QRect source = QRect(
                                         QPoint(int(std::floor(dirty.left() * dpr)) - 1,
                                                int(std::floor(dirty.top() * dpr)) - 1),
                                         QPoint(int(std::ceil(dirty.right() * dpr)) + 1,
                                                int(std::ceil(dirty.bottom() * dpr)) + 1))
                                         .intersected(img.rect());
                if (source.isEmpty())
                    continue;
                p.drawImage(source.topLeft(), img, source);
            }
        });
    }

    // 橡皮预览：画在合成图之上，只属于本窗口图层，不进入页缓存/矢量数据，
    // 因此不会被当作笔迹保存或擦除；圆的大小 = 当前档位逻辑直径 = 实际擦除范围。
    if (m_eraserCursorVisible && !m_eraserCursor.isEmpty()) {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        // 半透明白填充：深色画面上也能看清位置；深蓝细描边保证白/浅色底上可辨识
        p.setBrush(QColor(255, 255, 255, 90));
        QPen pen(QColor(0x1A, 0x4B, 0x8C, 200), 1.6);
        pen.setJoinStyle(Qt::RoundJoin);
        p.setPen(pen);
        p.drawEllipse(m_eraserCursor);
    }
}

bool OverlayWindow::event(QEvent* event)
{
    switch (event->type()) {
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
    case QEvent::TouchEnd:
    case QEvent::TouchCancel:
        forwardTouch(static_cast<QTouchEvent*>(event));
        return true; // 已处理并阻断 Qt 的触控→鼠标事件合成，避免触控被重复画点
    case QEvent::Expose:
        // expose：窗口内容受损（首次显示/被遮挡后重现），请求全量合成
        LP_DEBUG("WIN", "叠加层 expose → 请求 FullCompose");
        requestFullCompose();
        break;
    default:
        break;
    }
    return QWidget::event(event);
}

void OverlayWindow::mousePressEvent(QMouseEvent* event)
{
    if (!m_inkActive) {
        // 未激活批注：点击本应穿透给 WPS（由它翻页）。点击能落到这里说明
        // 穿透未生效，由本工具代为翻页，避免"点画面无任何反应"。
        if (event->button() == Qt::LeftButton)
            handleCanvasTap("mouse");
        event->accept();
        return;
    }
    if (m_inputHandler)
        m_inputHandler->onMouseEvent(event);
    event->accept();
}

void OverlayWindow::mouseReleaseEvent(QMouseEvent* event)
{
    if (!m_inkActive) {
        event->accept();
        return;
    }
    if (m_inputHandler)
        m_inputHandler->onMouseEvent(event);
    event->accept();
}

void OverlayWindow::mouseMoveEvent(QMouseEvent* event)
{
    if (!m_inkActive) {
        event->accept();
        return;
    }
    if (m_inputHandler)
        m_inputHandler->onMouseEvent(event);
    event->accept();
}

void OverlayWindow::mouseDoubleClickEvent(QMouseEvent* event)
{
    // 双击与按下等价：未激活批注时翻页动作已在 mousePressEvent 触发，
    // 此处不再重复触发，仅吞掉事件
    if (!m_inkActive) {
        event->accept();
        return;
    }
    if (m_inputHandler)
        m_inputHandler->onMouseEvent(event);
    event->accept();
}

void OverlayWindow::forwardTouch(QTouchEvent* event)
{
    if (!m_inkActive) {
        // 未激活批注：同鼠标，穿透失效时由本工具代为翻页。
        // 一次手势只翻一页（多指同时按下只触发一次）。
        if (event->type() == QEvent::TouchBegin) {
            if (!m_tapSent) {
                m_tapSent = true;
                handleCanvasTap("touch");
            }
        } else if (event->type() == QEvent::TouchEnd
                   || event->type() == QEvent::TouchCancel) {
            m_tapSent = false;
        }
        event->accept();
        return;
    }
    if (m_inputHandler)
        m_inputHandler->onTouchEvent(event);
    event->accept(); // 始终 accept，避免上抛触发系统手势
}

void OverlayWindow::requestFullCompose()
{
    if (!m_renderer || m_clientRect.isEmpty())
        return;
    RenderTask task{};
    task.type = RenderTaskType::FullCompose;
    task.pageIndex = -1; // 由 RenderWorker 自行使用当前页
    task.diameter = 0.0;
    m_renderer->submit(task);
}

} // namespace lp
