#pragma once
// ============================================================================
// OverlayWindow.h —— 透明置顶批注叠加窗口（Task3）
//
// 设计要点：
//   - Qt::FramelessWindowHint | WindowStaysOnTopHint | Tool | X11BypassWindowManagerHint
//     （bypass WM 等效 skip-taskbar，且不受 WM 层级/激活策略摆布）；
//   - WA_TranslucentBackground 透明叠加；
//   - WA_X11DoNotAcceptFocus（实现已设）：只阻止本窗口获得键盘焦点，不影响
//     鼠标/触控事件投递。缺省时点击叠加层会把键盘焦点从 WPS 夺走，导致
//     XTEST 兜底翻页/Esc 与 WPS 快捷键全部失效（D-Bus 降级场景致命）。
//   - followGeometry() 严格贴合 WPS 放映客户区，几何变化时先经 RenderWorker
//     备好合成像素再 show/update，避免闪烁；
//   - paintEvent 在 withComposedImage 回调（互斥锁内）中绘制，保证无撕裂；
//   - RenderWorker::regionDamaged(QRegion) → update(region) 脏区局部重绘；
//     全窗口重绘仅出现在 PageSwitch / FullCompose / 几何变化场景；
//   - expose → 提交 RenderTask{FullCompose} 全量合成；
//   - 触控/鼠标事件全部转发给 lp::InkInputHandler（Task4），事件 always accept。
//
// 注意：契约头 lp::RenderWorker 未声明 withComposedImage（禁止修改契约），
// 该成员由 Task4 在具体实现类上提供，故绘制访问以 ComposePainter 回调注入
//（setComposePainter），由 Task7 装配时桥接，绘制模式与规格完全一致。
// ============================================================================

#include <QWidget>
#include <QImage>
#include <QRect>
#include <QRectF>
#include <QPointF>
#include <functional>

class QEvent;
class QMouseEvent;
class QPaintEvent;
class QTouchEvent;

namespace lp {

class RenderWorker;
class InkInputHandler;

class OverlayWindow : public QWidget
{
    Q_OBJECT
public:
    // 合成图绘制适配器：Task7 注入，桥接 RenderWorker 具体实现类的
    // withComposedImage（见文件头注释）。回调形参为"取图回调"，
    // 调用方在互斥锁内取得合成图并完成绘制。
    using ComposePainter = std::function<void(const std::function<void(const QImage&)>&)>;

    explicit OverlayWindow(QWidget* parent = nullptr);
    ~OverlayWindow() override;

    // 贴合 WPS 放映客户区（屏幕坐标）：严格 setGeometry；
    // 几何变化时先经 RenderWorker 备好合成像素再 show/update，避免闪烁；
    // 传入空矩形视为退出全屏，自动隐藏。
    void followGeometry(const QRect& clientRect);

    // 保存渲染线程指针，并连接 regionDamaged(QRegion) → update(脏区局部重绘)。
    void setRenderer(RenderWorker* renderer);

    // 注入合成图访问适配器（见 ComposePainter 注释）。
    void setComposePainter(ComposePainter painter);

    // 注入输入处理器（Task4 的 lp::InkInputHandler）；
    // 触控/鼠标事件全部转发，处理器为空则忽略；事件始终 accept。
    void setInputHandler(InkInputHandler* handler);

    // 批注/橡皮是否激活。未激活时画面点击本应经 XShape 穿透给 WPS 翻页；
    // 若穿透未生效（现场环境差异），点击会落到本窗口，此时改由 canvasTap
    // 回调代为翻页——保证"点画面能换页"不依赖穿透是否成功。
    void setInkActive(bool active);

    // 未激活批注时的画面点击（穿透失效兜底）：注入翻页动作。
    void setCanvasTapHandler(std::function<void()> handler);

    // 橡皮光标预览：globalPos 为圆心（全局逻辑坐标），diameter 为逻辑直径
    //（与 RenderWorker 擦除胶囊同源 = PenSettings::eraserSize()），visible=false 清除。
    // 预览只画在本叠加层的 paintEvent 里，不进入页缓存与矢量数据，因此不会被
    // 当作笔迹保存；移动时只重绘 旧圆∪新圆 的并集区域，不整窗刷新。
    void setEraserCursor(const QPointF& globalPos, qreal diameter, bool visible);

protected:
    void paintEvent(QPaintEvent* event) override;
    bool event(QEvent* event) override; // expose → FullCompose；Touch* → 转发输入
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    void forwardTouch(QTouchEvent* event);
    void requestFullCompose(); // submit RenderTask{FullCompose}
    void handleCanvasTap(const char* source);   // 穿透失效兜底：代为翻页

    RenderWorker* m_renderer = nullptr;
    InkInputHandler* m_inputHandler = nullptr;
    ComposePainter m_composePainter;
    QRect m_clientRect; // 当前贴合的客户区（屏幕坐标；空=未跟踪）
    bool m_inkActive = false;      // 批注/橡皮是否激活（决定画面点击归属）
    bool m_tapSent = false;        // 本次触摸手势是否已代为翻页（防多指重复翻页）
    std::function<void()> m_canvasTap;
    QRectF m_eraserCursor;         // 橡皮预览圆（本地逻辑坐标；空=不显示）
    bool m_eraserCursorVisible = false;
};

} // namespace lp
