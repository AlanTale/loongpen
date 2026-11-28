#pragma once
// ============================================================================
// InkInputHandler.h —— 输入处理抽象契约 + 实现（Task5）
//
// lp::InkInputHandler    ：OverlayWindow（Task3/7）依赖的轻量抽象，
//                          独立契约，不含 Q_OBJECT（保持轻量）。
// lp::InkInputHandlerImpl：实现类，内含
//   - TouchRouter：QTouchEvent 按触点 id 路由多指，每指独立一条活动笔迹；
//   - PalmFilter ：掌压误触过滤（接触直径 / 多指大触点 / 屏幕边缘大触点）；
//   - 鼠标兼容   ：左键=Pen 书写；Eraser 模式左键=擦除；右键=任意模式擦除。
//
// 坐标换算：事件全局坐标（逻辑px）→ 归一化坐标（相对 setClientRect 传入的
// 放映客户区），渲染线程再按客户区物理尺寸换算回像素。
// 所有方法必须在 GUI 线程调用（Qt 事件分发线程）。
//
// 注意（Task7 集成）：叠加窗口需开启 Qt::WA_AcceptTouchEvents 并接受
// TouchBegin 事件，否则 Qt 会为触摸合成鼠标事件造成重复笔迹
//（本实现已额外用"触摸笔迹进行中则忽略鼠标"双保险拦截）。
// ============================================================================

#include "common/Contracts.h"
#include <QHash>

#include <functional>
#include <utility>

class QTouchEvent;
class QMouseEvent;
class QEventPoint;

namespace lp {

class InkStoreImpl;

// —— 轻量抽象契约（类名/方法签名按规范固定，Task3 OverlayWindow 依赖）——
class InkInputHandler {
public:
    virtual ~InkInputHandler() = default;
    virtual void onTouchEvent(QTouchEvent*) = 0;
    virtual void onMouseEvent(QMouseEvent*) = 0;
};

// —— 实现：TouchRouter + PalmFilter + 鼠标兼容 ——
class InkInputHandlerImpl : public InkInputHandler {
public:
    // 注入依赖（均不持有，由 Task7 管理生命周期）
    InkInputHandlerImpl(lp::InkStore* store, lp::RenderWorker* worker, lp::PenSettings* settings);
    ~InkInputHandlerImpl() override;

    // —— 配置（Task7 调用，GUI 线程）——
    // 工具切换（None/Pen/Eraser 之间任一次真实变化）会先收尾全部进行中的
    // 笔迹：Pen 以最新位置入库、Eraser 隐藏预览圆。避免切换后同一手势继续
    // 按旧角色演进（点【橡皮】仍在书写），也避免未入库笔迹的缓存像素被擦除
    // 脏区清掉、矢量却仍保留而在翻页重建后"复活"。
    void setMode(lp::InkMode mode);           // None 时忽略全部输入（穿透由输入区域控制）
    void setPage(int page);                   // 当前放映页
    void setClientRect(const QRect& clientRect);  // 放映客户区（逻辑屏幕坐标）
    void setDevicePixelRatio(qreal dpr);      // 默认 1.0
    // 教师落笔回调（GUI 线程）：笔迹真正建立后触发一次（书写与擦除同一路径），
    // 供装配层"开始批注/擦除即收起已展开的二级面板（主侧边栏保持展开）"。掌压过滤丢弃的触点、重复 Pressed
    // 收尾的旧笔迹均不触发。
    void setStrokeBeginHandler(std::function<void()> handler);

    // 橡皮光标预览回调（GUI 线程）：擦除开始/移动/结束时触发，
    // 参数为圆心（全局逻辑坐标）、圆的逻辑直径与是否显示。
    // 直径为 PenSettings::eraserSize()，与渲染层实际擦除的胶囊直径同一来源，
    // 因此预览圆与擦除范围严格一致（不同档位对应不同大小的圆）。
    void setEraserCursorHandler(std::function<void(const QPointF&, qreal, bool)> handler);

    // —— lp::InkInputHandler 契约 ——
    void onTouchEvent(QTouchEvent* event) override;
    void onMouseEvent(QMouseEvent* event) override;

    // 清页联动：丢弃指定页全部进行中笔迹（Pen 不入库、Eraser 分段已实时回写）。
    // 若不清，清页后进行中笔画的 AddSegment 继续画到已清缓存上，
    // release 时完整点列又入库 → 像素只剩残段、翻回后整笔"复活"。
    void abortStrokesForPage(int page);

private:
    // 笔迹角色：活动笔迹期间固定；工具切换会先收尾笔迹（见 setMode），
    // 因此不存在"同一笔迹跨模式继续演进"的情况
    enum class Role { Pen, Eraser };

    // 一条活动笔迹（触点 id → 笔迹；鼠标固定使用 kMouseStrokeId = -1）
    struct ActiveStroke {
        Role role = Role::Pen;
        int page = 0;                 // 起始页（begin 时锁定：翻页不改变笔画归属，防跨页分裂）
        QPointF pressNorm;            // 按下点（归一化）
        QPointF lastRawPos;           // 最新原始事件位置（不做滤波；取消收尾用）
        // 上一个被接受的原始采样点（未滤波）。速度估计与降采样只认这个位移：
        // 滤波后的位置在低速/急转时位移被压缩，拿它算速度会低估手速。
        QPointF lastAcceptedRaw;
        // —— Pen 专用状态 ——
        PenKind kind = PenKind::Soft; // 落笔时锁定（书写中切笔型只影响下一笔）
        QVector<InkPoint> smoothed;   // 完整平滑点列（含按下圆点），release 时入库
        InkPoint rawPrev{};           // 上一个被接受的滤波点（贝塞尔控制点）
        InkPoint rawPrev2{};          // 上上个被接受的滤波点（贝塞尔段需要三点）
        int rawCount = 0;             // 已接受的原始点数
        QPointF filtPos;              // 低通滤波后的最新位置（抑抖，按下点初始化）
        InkPoint lastEmitted{};       // 已提交渲染的末尾点（下一任务以其开头，保证连线连续）
        // 点列末尾是否为"笔尖补偿尾巴"（实时预览用，不参与矢量）：
        // 每次移动先把笔尖推进到最新点，下一次移动前摘掉再续接，避免点列折返。
        bool hasTipTail = false;
        qreal baseWidth = 5.0;        // 按下时锁定，保证入库数据与已画像素一致
        QColor color;                 // 按下时锁定
        int strokeId = 0;             // 书写期唯一 id（渲染层活动表按它累积整笔）
        // —— 软笔速度/宽度状态（硬笔不参与，保持原有恒定线宽路径）——
        qreal pathLenLogical = 0.0;   // 已接受原始点的累计逻辑弧长（已按 DPR 归一）
        quint64 lastEventMs = 0;      // 上一被接受点的时间戳（0=平台不提供）
        qreal speedEma = 0.0;         // 瞬时书写速度（物理px/ms，仅调试用）
        qreal softWeight = 1.0;       // 软笔当前宽度权重（1=满宽，下限见 .cpp 常量）
        QVector<qreal> arcS;          // 与 smoothed 等长的累计弧长（物理px）
        QVector<quint64> pointMs;     // 与 smoothed 等长的采样到达时间（回锋窗口用）
        // 真实压感通道：本笔来自触控笔且设备上报有效压力时为 true，
        // 软笔宽度直接取压力（不再按速度模拟）；触摸/鼠标恒 false。
        bool useRealPressure = false;
        // —— Eraser 专用状态 ——
        QPointF lastEraseNorm{};      // 上一个橡皮路径点（分段提交，胶囊体首尾相接）
        bool hasLastErase = false;
        // 启动按钮（鼠标笔迹专用；右键擦除中左键释放不应误中断）
        Qt::MouseButton startButton = Qt::NoButton;
    };

    // timestampMs：事件时间戳（毫秒）。QEventPoint/QMouseEvent 提供；
    // 0 表示平台未提供，速度按名义 8ms 事件间隔兜底。
    // useRealPressure：触控笔且压力有效时为 true（软笔宽度取压力）。
    void beginStroke(int id, const QPointF& globalPos, qreal pressure, quint64 timestampMs,
                     qreal contactDiameterPx, int touchCount, Role role,
                     bool useRealPressure = false);
    void moveStroke(int id, const QPointF& globalPos, qreal pressure, quint64 timestampMs);
    void endStroke(int id, const QPointF& globalPos, qreal pressure, quint64 timestampMs);

    void appendPenMove(ActiveStroke& st, const InkPoint& cur, quint64 timestampMs);
    InkPoint filterPoint(ActiveStroke& st, const QPointF& pos, qreal pressure);  // 原始点低通滤波
    void submitEraseSegment(ActiveStroke& st, const QPointF& newNorm); // 提交 ErasePath 分段
    void finishPenStroke(ActiveStroke& st, const InkPoint& release);

    // —— 软笔宽度模型（参数对齐鸿合 8.3.3，全部常量集中在 .cpp）——
    // 速度阈值固定为 3.5 逻辑px/ms，不随分辨率缩放。
    qreal evolveSoftWeight(ActiveStroke& st, qreal dsPx, quint64 timestampMs); // 速度→权重
    // 鸿合 getSmoothPressure 的等价实现：当前值权重 5 + 前 5 个点各权重 1。
    qreal smoothWeight(const ActiveStroke& st, qreal raw) const;
    void appendSoftSample(ActiveStroke& st, const InkPoint& p, const QSizeF& phys);
    // 收锋窗口起点下标：按累计弧长取末尾 hold 长度内的点（不含更早的点）。
    int softTaperWindowStart(const ActiveStroke& st) const;
    // 抬笔收锋：只回改窗口内点的权重（像素由 EndStroke 的限定区域重绘修正）。
    // 返回 true 表示确有权重变化，调用方据此决定是否需要重绘该窗口。
    bool applySoftEndTaper(ActiveStroke& st);
    void submitSegment(ActiveStroke& st, const QVector<InkPoint>& points); // 统一投递 AddSegment
    // 抬笔：摘除渲染侧活动笔迹；tailPoints 非空时按其包围盒重绘（收锋修正）
    void submitEndStroke(const ActiveStroke& st, const QVector<InkPoint>& tailPoints = {});
    // 几何/DPR 变化前收尾全部活动笔迹：同一笔迹内不得混用两套归一化基准。
    void finishAllStrokes();

    void writeStrokeToStore(const ActiveStroke& st);                 // 结束笔迹写入 InkStore
    // 取消/切模式时的收尾点：软笔用最新原始位置（含未提交尾段），硬笔沿用
    // lastEmitted。绝不能用更早的点，否则会画出反向尾迹。
    InkPoint strokeCancelPoint(const ActiveStroke& st) const;

    // 橡皮光标：通知装配层当前圆心/直径/显隐；clearEraserCursor 仅当该笔迹
    // 正持有光标时才隐藏（多指并发擦除时避免误隐藏他指的预览）
    void notifyEraserCursor(const QPointF& globalPos, bool visible);
    void clearEraserCursor(int id);

    // PalmFilter：三条规则任一命中即丢弃（参数集中在 InkInputHandler.cpp 常量区）
    bool palmReject(const QPointF& globalPos, qreal contactDiameterPx, int touchCount) const;
    qreal contactDiameter(const QEventPoint& pt) const;  // 接触直径（逻辑px；0=设备未报告）
    qreal mmToLogicalPx() const;                         // 毫米 → 逻辑px 换算

    QPointF toNormalized(const QPointF& globalPos) const;
    QSizeF physSize() const;

    lp::InkStore* m_store = nullptr;
    lp::InkStoreImpl* m_storeImpl = nullptr;   // 同库实现指针（原子追加用），可为空
    lp::RenderWorker* m_worker = nullptr;
    lp::PenSettings* m_settings = nullptr;

    lp::InkMode m_mode = lp::InkMode::None;
    int m_page = 0;
    QRect m_clientRect;      // 放映客户区（逻辑屏幕坐标）
    qreal m_dpr = 1.0;

    std::function<void()> m_onStrokeBegin;   // 笔迹建立回调（可为空）
    std::function<void(const QPointF&, qreal, bool)> m_onEraserCursor;  // 橡皮光标回调（可为空）
    int m_eraserCursorId = -2;               // 当前持有光标的笔迹 id（-2=无）

    QHash<int, ActiveStroke> m_active;   // TouchRouter：触点 id → 活动笔迹
    int m_touchStrokes = 0;              // 进行中的触摸笔迹数（>0 时忽略鼠标，防合成重复）
    int m_nextStrokeId = 1;              // 书写期唯一 id 分配器（跨触点复用不复位）
    bool m_mousePenActive = false;
    bool m_mouseEraseActive = false;
};

} // namespace lp
