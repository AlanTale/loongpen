// ============================================================================
// InkInputHandler.cpp —— TouchRouter（多指路由）/ PalmFilter（掌压过滤）/ 鼠标兼容
// ============================================================================

#include "ink/InkInputHandler.h"

#include "ink/BezierSmoother.h"
#include "ink/InkStoreImpl.h"
#include "common/DebugLog.h"

#include <QEvent>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPointingDevice>
#include <QScreen>
#include <QTouchEvent>

#include <algorithm>
#include <cmath>

namespace lp {

namespace {
// —— 可调参数（集中成常量便于调参）——
constexpr int   kMouseStrokeId       = -1;    // 鼠标笔迹在 m_active 中的固定 id（触点 id 恒 ≥0）
constexpr qreal kPalmDiameterMm      = 28.0;  // 规则1：接触直径超过该毫米数视为掌压
constexpr int   kMultiTouchThreshold = 3;     // 规则2：同屏触点数超过该值时启用大触点过滤
constexpr qreal kMultiTouchPalmMm    = 18.0;  // 规则2：多指同屏时的大触点阈值（毫米）
constexpr qreal kEdgeZonePx          = 24.0;  // 规则3：屏幕（客户区）边缘区宽度（逻辑px）
constexpr qreal kEdgePalmMm          = 14.0;  // 规则3：边缘区内"大面积触点"阈值（毫米）
constexpr qreal kTapDistPx           = 3.0;   // 轻点判定：press+release 距离（物理px）
constexpr qreal kEraseMinDistPx      = 3.0;   // 橡皮路径分段最小步进（物理px）
constexpr qreal kFilterRefPx         = 4.0;   // 抑抖滤波参考位移：位移达该值时完全跟随
constexpr qreal kFilterMinAlpha      = 0.50;  // 最平滑时的跟随系数（越小越平滑、滞后越大）

// —— 软笔速度模型（普通触摸屏无压感，宽度全部由速度模拟）——
// 纯速度映射：起笔满宽，之后宽度平滑跟随"归一化书写速度"，速度回落即回满宽。
// 不再按累计路径长度单向收细（旧模型每 px 累积收细，中速稳态仍在 0.89，
// 长笔画才会慢慢变细，视觉上接近恒宽的圆头马克笔）。
// 速度阈值按放映客户区对角线归一化：同一书写力度在 1080p / 4K 大屏上粗细一致。
// —— 软笔宽度模型（对齐鸿合 HiteTouchPro 8.3.3 的 HHStrokesVaryWidthTime）——
// 速度 v = 逻辑位移 / 事件间隔（逻辑px/ms），宽度在 [Wmin, W] 之间线性插值：
//   Wmin = max(W/3, 3)
//   k    = 1 - v / 3.5
//   w    = k*(W - Wmin) + Wmin
// 再对"宽度比例"做 5 点加权平滑（当前值权重 5、历史各 1）。
// 常量取自 StroudesAlgorithm.dll：velocityToWidth(0x10019330) 与
// HHStrokesVaryWidthTime 默认构造(0x10018030，this+0x80 = 3.5)。
constexpr qreal kHHSpeedMaxPxMs     = 3.5;   // 速度上限（逻辑px/ms）
constexpr qreal kHHMinWidthPx       = 3.0;   // 绝对最小宽度（逻辑px）
constexpr qreal kHHWidthDivisor     = 3.0;   // 最小宽度 = max(W/3, 3)
constexpr qreal kHHMinSamplePx      = 0.1;   // 采样最小距离（逻辑px）
constexpr qreal kHHSmoothCurWeight  = 5.0;   // 平滑：当前值权重
constexpr int   kHHSmoothPrevCount  = 5;     // 平滑：历史点个数（各权重 1）
constexpr qreal kHHTaperWindowMs    = 100.0; // 回锋时间窗（ms）
constexpr qreal kHHTaperRatio       = 0.05;  // 回锋长度距离系数
constexpr qreal kHHTaperMinPx       = 0.1;   // 回锋长度下限（逻辑px）
constexpr qreal kHHTaperHalfWidth   = 0.5;   // 回锋长度上限 = 0.5*W
constexpr qreal kHHTaperStepPx      = 0.1;   // 回锋采样步长（逻辑px）
constexpr qreal kSoftEndMinRatio    = 0.0;   // 收笔尖的最小权重（鸿合回锋收到 0）
constexpr qreal kSoftRealPressureMin = 0.10; // 真实压感下限：低于 0.05 会被渲染层判成
                                             // 收锋尖（每个 chunk 末点都被削尖 → 锯齿）

constexpr qreal kNominalEventMs     = 8.0;   // 时间戳缺失时的名义事件间隔
// 笔尖补偿的最小事件步长（逻辑px）：低于该步长时半段滞后仅 1~2px，
// 不值得为它引入与下一段的抗锯齿边缘叠加；超过时才画"补偿尾巴"到最新点。
constexpr qreal kTipCompMinStepPx   = 4.0;
} // namespace

// 鸿合 8.3.3：速度 → 宽度比例（0~1）。v 为逻辑px/ms，baseWidth 为基础笔宽。
// 与 HHStrokesVaryWidthTime::velocityToWidth 等价：
//   Wmin = max(W/3, 3)，k = 1 - v/3.5，w = k*(W - Wmin) + Wmin。
static qreal hhWidthRatio(qreal v, qreal baseWidth)
{
    const qreal w = qMax(baseWidth, 1e-6);
    const qreal wMin = qMax(w / 3.0, 3.0);
    const qreal k = qBound(0.0, 1.0 - v / 3.5, 1.0);
    const qreal width = k * (w - wMin) + wMin;
    const qreal floorRatio = qMin(1.0, wMin / w);
    return qBound(floorRatio, width / w, 1.0);
}

// ==========================================================================
// 构造 / 配置
// ==========================================================================

InkInputHandlerImpl::InkInputHandlerImpl(lp::InkStore* store, lp::RenderWorker* worker,
                                         lp::PenSettings* settings)
    : m_store(store)
    , m_storeImpl(qobject_cast<InkStoreImpl*>(store))   // 原子追加用（同库实现）
    , m_worker(worker)
    , m_settings(settings)
{
}

InkInputHandlerImpl::~InkInputHandlerImpl() = default;

void InkInputHandlerImpl::setMode(lp::InkMode mode)
{
    // 只要【模式真的发生变化】就必须收尾全部活动笔迹（触摸 + 鼠标），
    // 收尾方式与 Released 一致：Pen 以最后平滑点入库（Released 位置不可得，
    // 同 TouchCancel 处理），Eraser 分段已实时回写 InkStore 无需再提交。
    //
    // 旧实现只在切到 None 时收尾，切换「批注 ↔ 橡皮」时进行中笔迹继续按
    // 落笔时锁定的角色演进，造成两个现场可复现的问题：
    //   1) 教师点【橡皮】后手指仍在幕上移动，实际仍在"书写"（与用户意图相反）；
    //   2) 未入库的笔迹只在页缓存里有像素，而橡皮擦除会清掉该脏区像素、再按
    //      矢量重绘 —— 矢量里没有这条进行中笔迹 → 画面上被擦掉的区域在翻页
    //      重建后会整笔"复活"（缓存与矢量分裂）。
    // 收尾后笔迹先入库，后续擦除/重绘都以矢量为准，两者始终一致。
    if (mode != m_mode && !m_active.isEmpty()) {
        const auto ids = m_active.keys();
        for (int id : ids) {
            // 用 find 迭代器直接取对象：不写 m_active[id] —— QHash::operator[]
            // 是非 const 接口，可能在持有迭代器期间触发 detach（隐式共享计数
            // 被外部持有时），使 it 悬空后继续解引用（未定义行为）
            auto it = m_active.find(id);
            if (it == m_active.end())
                continue;
            if (it->role == Role::Pen)
                finishPenStroke(*it, strokeCancelPoint(*it));
            clearEraserCursor(id);   // 橡皮笔迹被强制收尾：同步隐藏预览圆
            m_active.erase(it);
            if (id >= 0 && m_touchStrokes > 0)
                --m_touchStrokes;   // 下限保护：与 endStroke 防御风格一致
            LP_DEBUG("TOUCH", "切换工具强制结束笔迹 id=%d", id);
        }
        m_mousePenActive = false;   // 鼠标笔迹已随 m_active 一并收尾
        m_mouseEraseActive = false;
    }
    m_mode = mode;
    // 工具已切走（多指擦除中途又切换工具等）：预览圆不应继续跟随
    if (mode != InkMode::Eraser && m_eraserCursorId != -2) {
        m_eraserCursorId = -2;
        notifyEraserCursor(QPointF(), false);
    }
}

void InkInputHandlerImpl::setPage(int page)
{
    if (page >= 0)
        m_page = page;
}

void InkInputHandlerImpl::abortStrokesForPage(int page)
{
    // 清页联动：该页所有进行中笔迹直接丢弃（Pen 不 writeStrokeToStore，
    // Eraser 分段已实时回写、无收尾动作）。与 setMode(None) 的收尾不同：
    // 这里保留笔迹"已画像素将被 ClearPage 清掉"的一致性，不产生入库。
    const auto ids = m_active.keys();
    for (int id : ids) {
        const auto it = m_active.constFind(id);
        if (it == m_active.constEnd() || it->page != page)
            continue;
        clearEraserCursor(id);   // 清页丢弃橡皮笔迹：同步隐藏预览圆
        m_active.erase(it);
        if (id >= 0) {
            if (m_touchStrokes > 0)
                --m_touchStrokes;
        } else if (id == kMouseStrokeId) {
            m_mousePenActive = false;
            m_mouseEraseActive = false;
        }
        LP_DEBUG("TOUCH", "清页丢弃进行中笔迹 id=%d page=%d", id, page);
    }
}

void InkInputHandlerImpl::setClientRect(const QRect& clientRect)
{
    if (clientRect == m_clientRect)
        return;
    // 归一化基准即将改变：进行中的笔迹必须先收尾，否则同一笔内前后点会按
    // 两套基准换算，画面上表现为断笔或整体错位。
    finishAllStrokes();
    m_clientRect = clientRect;
}

void InkInputHandlerImpl::setDevicePixelRatio(qreal dpr)
{
    if (dpr <= 0.0 || qFuzzyCompare(dpr, m_dpr))
        return;
    finishAllStrokes();   // DPR 变化同样改变像素换算基准
    m_dpr = dpr;
}

void InkInputHandlerImpl::setStrokeBeginHandler(std::function<void()> handler)
{
    m_onStrokeBegin = std::move(handler);
}

void InkInputHandlerImpl::setEraserCursorHandler(
    std::function<void(const QPointF&, qreal, bool)> handler)
{
    m_onEraserCursor = std::move(handler);
}

void InkInputHandlerImpl::notifyEraserCursor(const QPointF& globalPos, bool visible)
{
    if (!m_onEraserCursor)
        return;
    // 直径直接取当前档位（与渲染层 ErasePath 的 task.diameter 同源），
    // 保证预览圆大小 = 实际擦除范围
    const qreal diameter = m_settings ? qreal(m_settings->eraserSize()) : 64.0;
    m_onEraserCursor(globalPos, diameter, visible);
}

void InkInputHandlerImpl::clearEraserCursor(int id)
{
    if (id != m_eraserCursorId)
        return;
    m_eraserCursorId = -2;
    // 多指并发擦除：把预览交给仍在进行中的另一条橡皮笔迹，避免"还按着手指擦
    // 但画面上没有任何位置提示"。各移除路径均在本笔迹 erase 之前调用本函数，
    // 因此扫描时要显式跳过正在结束的 id。
    if (!m_clientRect.isEmpty()) {
        for (auto it = m_active.cbegin(); it != m_active.cend(); ++it) {
            if (it.key() == id || it->role != Role::Eraser)
                continue;
            m_eraserCursorId = it.key();
            const QPointF g(m_clientRect.left() + it->lastEraseNorm.x() * m_clientRect.width(),
                            m_clientRect.top() + it->lastEraseNorm.y() * m_clientRect.height());
            notifyEraserCursor(g, true);
            return;
        }
    }
    notifyEraserCursor(QPointF(), false);
}

// ==========================================================================
// 坐标换算
// ==========================================================================

QSizeF InkInputHandlerImpl::physSize() const
{
    return QSizeF(m_clientRect.width() * m_dpr, m_clientRect.height() * m_dpr);
}

QPointF InkInputHandlerImpl::toNormalized(const QPointF& globalPos) const
{
    if (m_clientRect.isEmpty())
        return QPointF(0.5, 0.5);
    const qreal nx = (globalPos.x() - m_clientRect.left()) / qreal(m_clientRect.width());
    const qreal ny = (globalPos.y() - m_clientRect.top()) / qreal(m_clientRect.height());
    // 轻微越界（指尖压边）裁剪到 [0,1]，保证缓存坐标合法
    return QPointF(qBound(0.0, nx, 1.0), qBound(0.0, ny, 1.0));
}

// ==========================================================================
// TouchRouter：QTouchEvent 按触点 id 路由（每指独立一条活动笔迹）
// ==========================================================================

void InkInputHandlerImpl::onTouchEvent(QTouchEvent* event)
{
    if (!event)
        return;

    // TouchCancel：触摸序列被系统/窗口管理器取消（掌压策略、模式切换等），
    // 此时点状态不是 Released。必须结束全部活动触摸笔迹，否则
    // m_touchStrokes 永远 >0 导致鼠标输入被永久忽略，且触点复用时状态错乱。
    // 注意：必须先于模式门控处理 —— 切 None 时输入区域撤除常伴随系统
    // TouchCancel，若被门控拦截则活动笔迹状态永久残留。
    if (event->type() == QEvent::TouchCancel) {
        const auto ids = m_active.keys();
        for (int id : ids) {
            if (id < 0)
                continue;   // 鼠标笔迹不经此路径
            // 用非 const find 取可变迭代器：不得写 m_active[id] —— operator[] 是非
            // const 接口，持有迭代器期间触发 detach 会使 it 悬空，且 C++ 参数求值
            // 顺序未定义，可能先 detach 再解引用 it（未定义行为）
            auto it = m_active.find(id);
            if (it == m_active.end())
                continue;
            if (it->role == Role::Pen) {
                // 以最后真实位置收尾入库，避免已画像素丢失矢量数据
                finishPenStroke(*it, strokeCancelPoint(*it));
            }
            clearEraserCursor(id);   // 触摸序列取消：橡皮预览随之隐藏
            m_active.erase(it);
            if (m_touchStrokes > 0)
                --m_touchStrokes;   // 下限保护：与 endStroke 防御风格一致，杜绝变负
            LP_DEBUG("TOUCH", "TouchCancel 结束笔迹 id=%d", id);
        }
        return;
    }

    // 模式门控：None 时忽略全部触摸（事件穿透由 Task3 的输入区域控制）
    if (m_mode == InkMode::None)
        return;

    const int touchCount = event->points().size();   // 本事件同屏触点数
    const Role role = (m_mode == InkMode::Pen) ? Role::Pen : Role::Eraser;

    for (const QEventPoint& pt : event->points()) {
        // 压感通道：只采纳【触控笔】上报的压力。普通触摸屏的 pressure 多为
        // 接触面积推算的伪值，采信会破坏硬笔恒宽与软笔速度模型，故仍按 1.0。
        const qreal devPressure = pt.pressure();
        // Qt 6.2（目标机随包 Qt）的 QEventPoint 没有 pointerType()，
        // 经其 device() 取指针类型；未知设备按非触控笔处理（走速度模拟）。
        const QPointingDevice* dev = pt.device();
        const QPointingDevice::PointerType ptrType =
            dev ? dev->pointerType() : QPointingDevice::PointerType::Unknown;
        const bool stylus = ptrType == QPointingDevice::PointerType::Pen
                            || ptrType == QPointingDevice::PointerType::Eraser;
        const bool realPressure = stylus && devPressure > 0.0;
        const qreal pressure = realPressure
                                   ? qBound(kSoftRealPressureMin, devPressure, 1.0)
                                   : 1.0;
        const quint64 timestampMs = pt.timestamp();
        switch (pt.state()) {
        case QEventPoint::State::Pressed:
            beginStroke(pt.id(), pt.globalPosition(), pressure, timestampMs,
                        contactDiameter(pt), touchCount, role, realPressure);
            break;
        case QEventPoint::State::Updated:
            moveStroke(pt.id(), pt.globalPosition(), pressure, timestampMs);
            break;
        case QEventPoint::State::Released:
            endStroke(pt.id(), pt.globalPosition(), pressure, timestampMs);
            break;
        case QEventPoint::State::Stationary:
        default:
            break;
        }
    }
}

// ==========================================================================
// 笔迹生命周期（触摸/鼠标共用，role 决定书写或擦除）
// ==========================================================================

void InkInputHandlerImpl::beginStroke(int id, const QPointF& globalPos, qreal pressure,
                                      quint64 timestampMs, qreal contactDiameterPx,
                                      int touchCount, Role role, bool useRealPressure)
{
    if (!m_worker || m_clientRect.isEmpty())
        return;

    // PalmFilter 仅对触点生效（鼠标直径传 0 天然放行）
    if (id >= 0 && palmReject(globalPos, contactDiameterPx, touchCount)) {
        LP_DEBUG("TOUCH", "掌压过滤丢弃：id=%d 直径=%.1fpx 触点数=%d",
                 id, contactDiameterPx, touchCount);
        return;   // 误触点不产生笔迹：不入 m_active，后续 move/release 自动忽略
    }

    // 防御：驱动/Qt 异常重发同 id 的 Pressed 会静默覆盖旧活动笔迹，
    // 且 m_touchStrokes 虚增后永不归零 → 鼠标输入被永久忽略。
    // 按 TouchCancel 语义先收尾旧笔迹再新建。
    if (m_active.contains(id)) {
        auto old = m_active.find(id);
        if (old->role == Role::Pen)
            finishPenStroke(*old, strokeCancelPoint(*old));
        clearEraserCursor(id);   // 重复 Pressed：旧橡皮笔迹的预览圆先隐藏
        m_active.erase(old);
        if (id >= 0) {
            if (m_touchStrokes > 0)
                --m_touchStrokes;
        } else if (id == kMouseStrokeId) {
            m_mousePenActive = false;
            m_mouseEraseActive = false;
        }
        LP_DEBUG("TOUCH", "重复 Pressed：先收尾旧笔迹 id=%d", id);
    }

    ActiveStroke st;
    st.role = role;
    st.page = m_page;   // 笔画归属锁定为起始页：书写中翻页不改变其矢量入库目标
    st.pressNorm = toNormalized(globalPos);
    st.lastRawPos = st.pressNorm;
    st.lastAcceptedRaw = st.pressNorm;   // 速度/降采样起点与按下点一致

    if (role == Role::Pen) {
        st.kind = m_settings ? m_settings->penKind() : PenKind::Soft;
        st.baseWidth = m_settings ? m_settings->penWidth() : 5.0;
        st.color = m_settings ? m_settings->penColor() : QColor(0xE6, 0x00, 0x00);
        st.strokeId = m_nextStrokeId++;   // 全局唯一：触点 id 复用不会串到旧笔迹
        st.useRealPressure = useRealPressure && st.kind == PenKind::Soft;
        // 起笔权重：软笔有真实压感时取设备压力（带下限，防止被渲染层误判成
        // 收锋尖），否则满宽（"开头就是粗的"）；硬笔恒 1.0。
        const qreal pressWeight =
            st.useRealPressure ? qBound(kSoftRealPressureMin, pressure, 1.0) : 1.0;
        const InkPoint p0{st.pressNorm, pressWeight};
        st.smoothed.append(p0);   // 平滑点列以按下圆点开头
        st.lastEmitted = p0;
        st.rawPrev = p0;
        st.rawPrev2 = p0;   // 必须与 rawPrev 同步初始化：否则"按下→一次移动→抬起"
                            // 时 finishPenStroke 会拿默认 (0,0) 当贝塞尔控制点，
                            // 笔迹尾部被拉出一条指向左上角的杂线
        st.filtPos = st.pressNorm;   // 抑抖滤波状态从按下点起步
        st.rawCount = 1;
        // 软笔速度/宽度状态（硬笔不使用，但初始化无害）
        st.lastEventMs = timestampMs;
        st.softWeight = 1.0;
        st.arcS.append(0.0);
        st.pointMs.append(timestampMs);
        submitSegment(st, QVector<InkPoint>{p0});   // 单点 → 圆点（轻点也画点）
    } else {
        st.lastEraseNorm = st.pressNorm;
        st.hasLastErase = true;
        RenderTask task{};
        task.type = RenderTaskType::ErasePath;
        task.pageIndex = st.page;
        task.points.append(InkPoint{st.pressNorm, 1.0});   // 单点路径 → 圆形橡皮印
        task.diameter = m_settings ? qreal(m_settings->eraserSize()) : 64.0;   // 逻辑直径
        m_worker->submit(task);
    }

    m_active.insert(id, st);
    if (id >= 0)
        ++m_touchStrokes;
    if (role == Role::Eraser) {
        // 擦除开始：预览圆出现在按下位置并按当前档位显示大小；
        // 新橡皮笔迹接管光标（多指并发擦除时预览只跟随最近一条）
        m_eraserCursorId = id;
        notifyEraserCursor(globalPos, true);
    }
    LP_DEBUG("TOUCH", "开始笔迹 id=%d page=%d role=%s", id, m_page,
             role == Role::Pen ? "pen" : "eraser");
    // 笔迹已真正建立（掌压/重复 Pressed 等未走到这里的路径不会误触发）：
    // 通知装配层"教师开始批注/擦除"（Pen 与 Eraser 同一回调），由其决定是否自动收起二级面板
    if (m_onStrokeBegin)
        m_onStrokeBegin();
}

void InkInputHandlerImpl::moveStroke(int id, const QPointF& globalPos, qreal pressure,
                                     quint64 timestampMs)
{
    const auto it = m_active.find(id);
    if (it == m_active.end())
        return;   // 被掌压过滤的触点 / 未知触点：忽略
    ActiveStroke& st = *it;
    const QPointF npos = toNormalized(globalPos);
    if (st.role == Role::Pen) {
        appendPenMove(st, InkPoint{npos, pressure}, timestampMs);
    } else {
        // 预览圆先跟手（即使本段因最小步进被丢弃，光标仍应连续移动），
        // 再提交擦除分段
        if (id == m_eraserCursorId)
            notifyEraserCursor(globalPos, true);
        submitEraseSegment(st, npos);
    }
}

void InkInputHandlerImpl::endStroke(int id, const QPointF& globalPos, qreal pressure,
                                    quint64 timestampMs)
{
    const auto it = m_active.find(id);
    if (it == m_active.end())
        return;
    ActiveStroke& st = *it;
    const QPointF npos = toNormalized(globalPos);
    if (st.role == Role::Pen) {
        // 鸿合回锋按"末 100ms 时间窗"取点，不做抬笔前的速度衰减。
        // 把抬笔时间写入状态，供 applySoftEndTaper 判定回锋窗口。
        if (timestampMs > 0)
            st.lastEventMs = timestampMs;
        finishPenStroke(st, InkPoint{npos, pressure});   // 结束笔迹写入 InkStore
    } else {
        submitEraseSegment(st, npos);   // 橡皮分段已实时回写 InkStore，无需再入库
        clearEraserCursor(id);          // 抬起：隐藏预览圆（须在 erase(it) 前，st 随后失效）
    }
    m_active.erase(it);
    if (id >= 0 && m_touchStrokes > 0)
        --m_touchStrokes;
    LP_DEBUG("TOUCH", "结束笔迹 id=%d page=%d 剩余=%d", id, m_page, m_touchStrokes);
}

// ==========================================================================
// Pen：增量平滑（只算新增点）+ 提交
// ==========================================================================

void InkInputHandlerImpl::appendPenMove(ActiveStroke& st, const InkPoint& cur,
                                        quint64 timestampMs)
{
    if (!m_worker || m_clientRect.isEmpty())
        return;
    const QSizeF phys = physSize();
    st.lastRawPos = cur.pos;   // 取消收尾要用最新真实位置（含被降采样丢弃的事件）

    // 1) 低通滤波：先削掉手抖/事件量化带来的高频小幅抖动，再交给贝塞尔拟合。
    //    中点贝塞尔只做插值（曲线穿过原始点），不会消抖；不滤波时手抖会原样
    //    固化成笔画上的波浪。
    //    注意：滤波只作用于位置，不参与速度估计（见下）。
    InkPoint filtered = filterPoint(st, cur.pos, cur.pressure);

    // 2) 降采样阈值对齐鸿合 creating：0.1 逻辑px（换算到物理px 比较）。
    const qreal ds = BezierSmoother::distPx(st.lastAcceptedRaw, cur.pos, phys);
    const qreal dpr = m_dpr > 0.0 ? m_dpr : 1.0;
    if (ds < kHHMinSamplePx * dpr)
        return;
    st.lastAcceptedRaw = cur.pos;

    // 3) 宽度权重写进 InkPoint.pressure，渲染层与翻页重建共用同一份数据。
    //    两条通道，均走鸿合的 5 点加权平滑：
    //      a) 触控笔真实压力 → 压力值直接作为宽度比例（VaryWidthPressure）；
    //      b) 触摸/鼠标无压感 → 速度→宽度公式（VaryWidthTime）。
    if (st.kind == PenKind::Soft) {
        if (st.useRealPressure) {
            const qreal p = qBound(kSoftRealPressureMin, cur.pressure, 1.0);
            filtered.pressure = smoothWeight(st, p);
            evolveSoftWeight(st, ds, timestampMs);   // 仅推进时间戳/速度状态
        } else {
            filtered.pressure = evolveSoftWeight(st, ds, timestampMs);
        }
    } else {
        filtered.pressure = 1.0;
    }

    // 4) 增量平滑：只采样新增的贝塞尔段
    QVector<InkPoint> samples;
    if (st.rawCount == 1) {
        // 首个移动点：从按下圆点到中点的短直线段
        InkPoint m{(st.rawPrev.pos + filtered.pos) * 0.5,
                   (st.rawPrev.pressure + filtered.pressure) * 0.5};
        samples.append(m);
    } else {
        samples = BezierSmoother::smoothSegment(st.rawPrev2, st.rawPrev, filtered, phys);
    }
    if (samples.isEmpty())
        return;

    // 上一段末尾的笔尖补偿尾巴是临时点：先摘掉再续接。否则点列会出现
    // "前进到最新点 → 回到中点"的反向折返，重建时 WindingFill 的反向
    // 重叠会互相抵消，在折返段上形成镂空。
    if (st.hasTipTail) {
        st.smoothed.removeLast();
        if (!st.arcS.isEmpty())
            st.arcS.removeLast();
        st.hasTipTail = false;
    }

    // 笔尖补偿：中点法每段只画到 mid(p1,p2)，最新采样点本身永不落笔 ——
    // 笔尖恒定落后手指半个事件间隔（60Hz ≈8ms，空间滞后 = 0.5×事件步长，
    // 快写时可达十余像素，肉眼可见"笔迹追不上手"）。
    // 这里把当前滤波点追加到本段末尾，让笔尖本次就抵达手指位置；
    // 该点只是实时预览（下次移动前会被摘掉），不入矢量，保证点列不倒序。
    // 衔接点保持为本段原本的末点（mid），下一段曲线从它起笔，不会出现回退线。
    //
    // 仅在"步长大到肉眼可辨"时补偿：补偿尾巴与下一段会重叠填充，在抗锯齿
    // 边缘留下一次额外覆盖率叠加（R5 周期性叠加检测）。慢写（每事件 <4 逻辑px）
    // 的滞后本来只有 1~2px，不值得用画质换；快写时滞后达到十余像素，必须补偿。
    const bool tipCompensate = ds >= kTipCompMinStepPx * (m_dpr > 0.0 ? m_dpr : 1.0);
    const InkPoint segEnd = samples.last();
    if (tipCompensate)
        samples.append(filtered);

    // 软笔与硬笔统一：所有平滑点【立即提交】，不再扣留任何点。
    // 收锋所需的尾段权重回改在抬笔时进行，其像素由 EndStroke 的限定区域
    // 重绘修正（只清很小的收锋窗口，不会出现"清大区漏重绘"造成的虚线）。
    if (st.kind == PenKind::Soft) {
        const int before = st.smoothed.size();
        for (const InkPoint& p : samples)
            appendSoftSample(st, p, phys);
        // 零长度重复点会被 appendSoftSample 丢弃：只有真的追加了尾巴才置位，
        // 否则下一次 removeLast 会误删本段合法的末点
        st.hasTipTail = tipCompensate && st.smoothed.size() > before;
    } else {
        st.smoothed += samples;
        st.hasTipTail = tipCompensate;
    }
    QVector<InkPoint> chunk;
    chunk.reserve(samples.size() + 1);
    chunk.append(st.lastEmitted);   // 与上一段首尾相接，保证连线连续
    chunk += samples;
    submitSegment(st, chunk);
    st.lastEmitted = segEnd;        // 下一段从 mid 起笔（不是补偿尾巴的终点）

    st.rawPrev2 = st.rawPrev;
    st.rawPrev = filtered;
    ++st.rawCount;
}

void InkInputHandlerImpl::finishPenStroke(ActiveStroke& st, const InkPoint& release)
{
    QVector<InkPoint> taperWindow;   // 收锋回改的点（非空 → 抬笔需重绘该区域）
    // 末尾的笔尖补偿尾巴只是实时预览：入库前摘掉，保证矢量点列严格单调。
    // 它的像素由抬笔重绘窗口覆盖（下面把最后真实位置并入窗口包围盒）。
    const bool hadTipTail = st.hasTipTail;
    if (hadTipTail) {
        st.smoothed.removeLast();
        if (!st.arcS.isEmpty())
            st.arcS.removeLast();
        st.hasTipTail = false;
    }
    if (m_worker && !m_clientRect.isEmpty()) {
        const QSizeF phys = physSize();
        // 释放点不做抑抖滤波：滤波后的轨迹相对真实落点存在最多约 0.7×位移的滞后，
        // 短笔画（点、顿笔、短横）会被明显截短。端点必须落在用户抬笔的位置，
        // 最后一段的轻微抖动可接受。

        if (st.smoothed.size() == 1) {
            // 轻点：press+release 距离 <3px → 保留按下时已画的圆点笔迹
            if (BezierSmoother::distPx(st.pressNorm, release.pos, phys) < kTapDistPx) {
                writeStrokeToStore(st);
                submitEndStroke(st);
                return;
            }
            // 漂移（中间点全被降采样）：补一段直线连到释放点。
            // 这段先按"当前权重"提交（立即可见），随后由收锋逻辑回改释放点权重，
            // 像素交给抬笔的限定区域重绘。
            InkPoint r = release;
            r.pressure = (st.kind == PenKind::Soft)
                             ? (st.useRealPressure
                                    ? qBound(kSoftRealPressureMin, release.pressure, 1.0)
                                    : st.softWeight)
                             : 1.0;
            submitSegment(st, QVector<InkPoint>{st.lastEmitted, r});
            if (st.kind == PenKind::Soft) {
                appendSoftSample(st, r, phys);
                st.lastEmitted = r;
                if (applySoftEndTaper(st))
                    taperWindow = st.smoothed.mid(softTaperWindowStart(st));
            } else {
                st.smoothed.append(r);
            }
            writeStrokeToStore(st);
            submitEndStroke(st, taperWindow);
            return;
        }

        // 常规收尾：最后一段贝塞尔（以释放点为终点）+ 释放点连线
        QVector<InkPoint> samples;
        if (st.rawCount >= 2)
            samples = BezierSmoother::smoothSegment(st.rawPrev2, st.rawPrev, release, phys);
        // 释放点权重：硬笔恒 1.0（抬笔点绝不能被设备压力"压细"），
        // 软笔取真实压力或当前速度权重占位（收锋后再统一回改）。
        const qreal releaseWeight =
            (st.useRealPressure && st.kind == PenKind::Soft)
                ? qBound(kSoftRealPressureMin, release.pressure, 1.0)
                : ((st.kind == PenKind::Soft) ? st.softWeight : 1.0);
        if (st.kind == PenKind::Soft) {
            for (const InkPoint& p : samples)
                appendSoftSample(st, p, phys);
            InkPoint r = release;
            r.pressure = releaseWeight;
            appendSoftSample(st, r, phys);
        } else {
            st.smoothed += samples;
            st.smoothed.append(InkPoint{release.pos, 1.0});
        }
        // 释放段立即提交：抬笔瞬间笔迹不断尾（收锋前先按当前权重画出来）
        QVector<InkPoint> chunk;
        chunk.reserve(samples.size() + 2);
        chunk.append(st.lastEmitted);
        chunk += samples;
        chunk.append(st.smoothed.last());   // 软/硬笔都以入库末点为尾（硬笔权重=1.0）
        submitSegment(st, chunk);
        st.lastEmitted = chunk.last();

        if (st.kind == PenKind::Soft) {
            if (applySoftEndTaper(st))
                taperWindow = st.smoothed.mid(softTaperWindowStart(st));
        }
    }
    writeStrokeToStore(st);
    // 笔尖补偿尾巴的预览像素不在矢量里：把最后真实位置并入重绘窗口包围盒，
    // 抬笔时随收锋窗口一起清掉并按入库矢量重画（否则会留下一小段"幽灵"笔尖）。
    if (hadTipTail)
        taperWindow.append(InkPoint{st.lastRawPos, 1.0});
    // 收锋回改了窗口内点的宽度：只清这个很小的包围盒后按已入库矢量重绘。
    submitEndStroke(st, taperWindow);
}

// ==========================================================================
// 软笔宽度模型
// ==========================================================================

qreal InkInputHandlerImpl::smoothWeight(const ActiveStroke& st, qreal raw) const
{
    // 鸿合 getSmoothPressure：当前值权重 5，前 5 个点各权重 1（权重数组默认全 1）。
    qreal sum = raw * kHHSmoothCurWeight;
    qreal weightSum = kHHSmoothCurWeight;
    const int n = st.smoothed.size();
    const int from = qMax(0, n - kHHSmoothPrevCount);
    for (int i = from; i < n; ++i) {
        sum += st.smoothed[i].pressure;
        weightSum += 1.0;
    }
    return qBound(0.0, sum / weightSum, 1.0);
}

qreal InkInputHandlerImpl::evolveSoftWeight(ActiveStroke& st, qreal dsPx,
                                            quint64 timestampMs)
{
    // 事件间隔：优先事件时间戳；平台不提供（或重复）时按名义 8ms 兜底。
    qreal dtMs = kNominalEventMs;
    if (timestampMs > 0 && st.lastEventMs > 0 && timestampMs > st.lastEventMs)
        dtMs = qreal(timestampMs - st.lastEventMs);
    dtMs = qBound(1.0, dtMs, 50.0);   // 合并事件/停顿不能把速度算成 0 或无穷
    if (timestampMs > 0)
        st.lastEventMs = timestampMs;

    // 速度按逻辑像素计算（鸿合 creating 用设备/逻辑坐标，不乘 DPR）。
    const qreal dpr = m_dpr > 0.0 ? m_dpr : 1.0;
    const qreal dsLogical = dsPx / dpr;
    const qreal v = dsLogical / dtMs;

    st.speedEma = v;                       // 仅保留给调试日志，不再参与宽度
    st.pathLenLogical += dsLogical;        // 仅兼容既有字段，不参与宽度

    const qreal raw = hhWidthRatio(v, st.baseWidth);
    st.softWeight = smoothWeight(st, raw);
    return st.softWeight;
}

void InkInputHandlerImpl::appendSoftSample(ActiveStroke& st, const InkPoint& p,
                                           const QSizeF& phys)
{
    // 零长度重复点（按下/释放重合、TouchCancel 收尾）不重复入列：
    // 否则 arcS 出现重复弧长，收锋渐变会失真。
    qreal d = 0.0;
    if (!st.smoothed.isEmpty())
        d = BezierSmoother::distPx(st.smoothed.last().pos, p.pos, phys);
    if (st.smoothed.size() >= 2 && d < 1e-3)
        return;
    const qreal lastLen = st.arcS.isEmpty() ? 0.0 : st.arcS.last();
    st.smoothed.append(p);
    st.arcS.append(lastLen + d);
    // 回锋窗口按时间取点，逐点记录到达时间（同一事件内的采样点时间相同）。
    st.pointMs.append(st.lastEventMs);
}

// 回锋窗口起点：末尾 kHHTaperWindowMs 时间窗内的第一个点。
// 鸿合 BackwardTime::prepareBackwardPath 用 100ms 时间窗取点；
// 本实现用 pointMs 记录每个采样点的到达时间。平台不提供时间戳时
// 按名义 8ms/点估算窗口点数，保证回锋仍然生效。
int InkInputHandlerImpl::softTaperWindowStart(const ActiveStroke& st) const
{
    if (st.smoothed.isEmpty())
        return 0;
    const int n = st.smoothed.size();
    int i = n - 1;
    const bool hasTime = st.pointMs.size() == n && st.pointMs.last() > 0;
    if (hasTime) {
        const quint64 endMs = st.pointMs.last();
        while (i > 0) {
            const quint64 t = st.pointMs[i - 1];
            if (t == 0 || endMs <= t || qreal(endMs - t) > kHHTaperWindowMs)
                break;
            --i;
        }
    }
    if (i == n - 1) {
        const int maxPts = qMax(2, int(kHHTaperWindowMs / kNominalEventMs));
        i = qMax(0, n - maxPts);
    }
    return i;
}

bool InkInputHandlerImpl::applySoftEndTaper(ActiveStroke& st)
{
    // 真实压感（对应 VaryWidthPressure）没有回锋实现，抬笔不叠加。
    if (st.useRealPressure || st.smoothed.size() < 2)
        return false;
    const int i0 = softTaperWindowStart(st);
    if (i0 >= st.smoothed.size() - 1)
        return false;

    const QSizeF phys = physSize();
    if (phys.width() <= 0.0 || phys.height() <= 0.0)
        return false;

    const qreal dpr = m_dpr > 0.0 ? m_dpr : 1.0;
    const qreal baseW = qMax(st.baseWidth, 1e-6);

    // 末段距离（逻辑px）与单位方向。
    const QPointF p1 = st.smoothed.last().pos;
    const QPointF p0 = st.smoothed[st.smoothed.size() - 2].pos;
    const qreal dxPx = (p1.x() - p0.x()) * phys.width();
    const qreal dyPx = (p1.y() - p0.y()) * phys.height();
    const qreal lenPx = std::hypot(dxPx, dyPx);
    if (lenPx < 1e-6)
        return false;
    const qreal ux = dxPx / lenPx;
    const qreal uy = dyPx / lenPx;

    // 回锋长度用"窗口内累计距离"（对齐 BackwardTime 的 100ms 时间窗语义）：
    // 快写时窗口内走过更远，回锋更长；慢写回锋极短。
    qreal windowDist = 0.0;
    for (int i = st.smoothed.size() - 1; i > i0; --i) {
        const QPointF a = st.smoothed[i - 1].pos;
        const QPointF b = st.smoothed[i].pos;
        windowDist += std::hypot((b.x() - a.x()) * phys.width(),
                                 (b.y() - a.y()) * phys.height()) / dpr;
    }
    // 鸿合回锋长度：L = min(0.5*W, 0.05*d + 0.1)（逻辑px）。
    const qreal L = qMin(kHHTaperHalfWidth * baseW,
                         kHHTaperRatio * windowDist + kHHTaperMinPx);
    if (L <= kHHTaperStepPx)
        return false;

    // 从末端沿末段反方向回拖，权重从当前值线性降到 0（渲染层据此收成尖）。
    // 回退段与主路径同向叠加：渲染层逐段按当前方向取法线，绕向始终一致，
    // WindingFill 不会因折返互相抵消。
    const qreal startW = st.smoothed.last().pressure;
    const qreal endW = kSoftEndMinRatio;
    const int n = qMax(1, int(std::ceil(L / kHHTaperStepPx)));
    for (int i = 1; i <= n; ++i) {
        const qreal t = qreal(i) / qreal(n);
        const qreal s = L * t;
        InkPoint q;
        q.pos = QPointF(p1.x() - ux * s / phys.width(),
                        p1.y() - uy * s / phys.height());
        q.pressure = qBound(endW, startW + (endW - startW) * t, 1.0);
        st.smoothed.append(q);
        st.pointMs.append(st.lastEventMs);
        st.arcS.append(st.arcS.isEmpty() ? 0.0 : st.arcS.last() + s);
    }
    return true;
}

void InkInputHandlerImpl::submitSegment(ActiveStroke& st, const QVector<InkPoint>& points)
{
    if (!m_worker || points.isEmpty())
        return;
    RenderTask task{};
    task.type = RenderTaskType::AddSegment;
    task.pageIndex = st.page;
    task.color = st.color;      // 笔画锁定值：与入库 Stroke 同源
    task.baseWidth = st.baseWidth;
    task.strokeId = st.strokeId;
    task.points = points;
    m_worker->submit(task);
}

void InkInputHandlerImpl::submitEndStroke(const ActiveStroke& st,
                                          const QVector<InkPoint>& tailPoints)
{
    // 抬笔收尾：让渲染线程移除活动笔迹；tailPoints 非空时按其包围盒清区并
    // 从已入库矢量重绘（软笔收锋回改过权重，必须覆盖旧像素）。
    if (!m_worker || st.strokeId <= 0)
        return;
    RenderTask task{};
    task.type = RenderTaskType::EndStroke;
    task.pageIndex = st.page;
    task.strokeId = st.strokeId;
    task.color = st.color;
    task.baseWidth = st.baseWidth;
    task.points = tailPoints;
    m_worker->submit(task);
}

void InkInputHandlerImpl::finishAllStrokes()
{
    // 几何/DPR 变化前的收尾：同一笔迹内不得混用两套归一化基准（会断笔/错位）。
    // 与 Released 一致：Pen 以最新真实位置入库，Eraser 只需隐藏预览圆。
    if (m_active.isEmpty())
        return;
    const auto ids = m_active.keys();
    for (int id : ids) {
        auto it = m_active.find(id);
        if (it == m_active.end())
            continue;
        if (it->role == Role::Pen)
            finishPenStroke(*it, strokeCancelPoint(*it));
        clearEraserCursor(id);
        m_active.erase(it);
        if (id >= 0 && m_touchStrokes > 0)
            --m_touchStrokes;
        LP_DEBUG("TOUCH", "几何变化收尾进行中笔迹 id=%d", id);
    }
    m_mousePenActive = false;
    m_mouseEraseActive = false;
}

// 原始点低通滤波：以位移作"平滑强度"代理（物理px）的自适应 EMA。
// 手抖是高频率、小幅度噪声：慢速时 alpha 最小，被强烈平滑；
// 快速运笔时位移大、alpha→1，几乎不产生滞后（拐角不会被"拖圆"）。
// 注意：本函数只输出滤波后的位置，不参与速度估计（速度用原始点位移）。
InkPoint InkInputHandlerImpl::filterPoint(ActiveStroke& st, const QPointF& pos,
                                          qreal pressure)
{
    if (m_clientRect.isEmpty())
        return InkPoint{pos, pressure};
    // 参考位移按 DPR 放大：同一只手在同一距离上的抖动，像素位移随 DPR 等比放大，
    // 阈值不跟着放大就会在 HiDPI 屏上"相对变弱"（平滑被削弱、笔画发毛）
    const qreal refPx = kFilterRefPx * (m_dpr > 0.0 ? m_dpr : 1.0);
    const qreal d = BezierSmoother::distPx(st.filtPos, pos, physSize());
    const qreal alpha = qBound(kFilterMinAlpha, d / refPx, 1.0);
    st.filtPos += (pos - st.filtPos) * alpha;
    return InkPoint{st.filtPos, pressure};
}

InkPoint InkInputHandlerImpl::strokeCancelPoint(const ActiveStroke& st) const
{
    // 硬笔：沿用 lastEmitted（与旧行为一致，避免改变已验收的收尾形态）。
    // 软笔：必须用最新原始位置，且带上当前宽度权重。软笔尾段（≤8px）仍在
    // smoothed 中未提交，若拿 lastEmitted / smoothed.last() 当释放点，会从
    // 尾端反向补一段回退线；用 lastRawPos 则始终朝书写方向收尾。
    if (st.kind == PenKind::Soft) {
        InkPoint p = st.rawPrev;
        p.pos = st.lastRawPos;
        p.pressure = st.softWeight;
        return p;
    }
    return st.smoothed.isEmpty() ? st.lastEmitted : st.smoothed.last();
}

void InkInputHandlerImpl::writeStrokeToStore(const ActiveStroke& st)
{
    if (!m_store || st.smoothed.isEmpty())
        return;
    Stroke s;
    s.points = st.smoothed;
    s.baseWidth = st.baseWidth;
    s.color = st.color;
    s.erased = false;
    s.strokeId = st.strokeId;   // 渲染线程据此识别并跳过"仍由活动表绘制"的副本
    recomputeStrokeBBox(s);     // 终态点列：一次算好包围盒，供橡皮/局部重绘 O(1) 剔除
    if (m_storeImpl) {
        m_storeImpl->appendStroke(st.page, s);   // 锁内原子追加，避免与渲染线程回写并发丢更新
    } else {
        // 兜底：非同库实现时退化为读-改-写（InkStore 内部互斥保证单步原子）
        QVector<Stroke> strokes = m_store->pageStrokes(st.page);
        strokes.append(s);
        m_store->replacePage(st.page, strokes);
    }
}

// ==========================================================================
// Eraser：分段提交橡皮路径（胶囊体首尾相接），擦除由渲染线程实时回写 InkStore
// ==========================================================================

void InkInputHandlerImpl::submitEraseSegment(ActiveStroke& st, const QPointF& newNorm)
{
    if (!m_worker || m_clientRect.isEmpty())
        return;
    if (st.hasLastErase) {
        if (BezierSmoother::distPx(st.lastEraseNorm, newNorm, physSize()) < kEraseMinDistPx)
            return;
        RenderTask task{};
        task.type = RenderTaskType::ErasePath;
        task.pageIndex = st.page;
        task.points.append(InkPoint{st.lastEraseNorm, 1.0});   // 首点=上一段末尾，保证连续
        task.points.append(InkPoint{newNorm, 1.0});
        task.diameter = m_settings ? qreal(m_settings->eraserSize()) : 64.0;
        m_worker->submit(task);
    }
    st.lastEraseNorm = newNorm;
    st.hasLastErase = true;
}

// ==========================================================================
// PalmFilter：掌压误触过滤
// ==========================================================================

qreal InkInputHandlerImpl::contactDiameter(const QEventPoint& pt) const
{
    // Qt6 QEventPoint 仅提供椭圆直径（major/minor）；部分设备上报 0 表示未知
    const QSizeF d = pt.ellipseDiameters();
    return qMax(d.width(), d.height());   // 逻辑px；0=设备未报告接触尺寸
}

qreal InkInputHandlerImpl::mmToLogicalPx() const
{
    // 使用客户区所在屏的 DPI：多显示器异 DPI 下放映屏常在副屏，
    // 固定用主屏会使掌压毫米阈值的实际含义漂移
    const QScreen* screen = m_clientRect.isNull()
                                ? QGuiApplication::primaryScreen()
                                : QGuiApplication::screenAt(m_clientRect.center());
    const qreal dpi = screen ? screen->logicalDotsPerInch() : 96.0;
    return dpi / 25.4;
}

bool InkInputHandlerImpl::palmReject(const QPointF& globalPos, qreal contactDiameterPx,
                                     int touchCount) const
{
    if (contactDiameterPx <= 0.0)
        return false;   // 设备未报告接触尺寸：无法判定，放行
    const qreal diaMm = contactDiameterPx / mmToLogicalPx();

    // 规则1：单点接触直径超阈值（默认 28mm）→ 掌压
    if (diaMm > kPalmDiameterMm)
        return true;

    // 规则2：同屏触点数 >3 时的大触点（阈值更宽松，拦多指误触）
    if (touchCount > kMultiTouchThreshold && diaMm > kMultiTouchPalmMm)
        return true;

    // 规则3：客户区（屏幕）边缘 24px 区域内起点的大面积触点
    if (m_clientRect.isValid()) {
        const QRectF r(m_clientRect);
        const qreal edgeDist = std::min({globalPos.x() - r.left(), r.right() - globalPos.x(),
                                         globalPos.y() - r.top(), r.bottom() - globalPos.y()});
        if (edgeDist < kEdgeZonePx && diaMm > kEdgePalmMm)
            return true;
    }
    return false;
}

// ==========================================================================
// 鼠标兼容：左键=Pen 书写；Eraser 模式左键=擦除；右键=任意模式擦除
// ==========================================================================

void InkInputHandlerImpl::onMouseEvent(QMouseEvent* event)
{
    if (!event || m_mode == InkMode::None)
        return;
    // 触摸笔迹进行中忽略鼠标（双保险：Task3 叠加窗口接受触摸事件后，
    // Qt 不再合成鼠标事件；此处再拦一次以防窗口未正确接受触摸）
    if (m_touchStrokes > 0)
        return;

    const QPointF g = event->globalPosition();
    const quint64 timestampMs = event->timestamp();   // 鼠标事件同样用于软笔速度模型
    switch (event->type()) {
    case QEvent::MouseButtonPress:
        if (m_mousePenActive || m_mouseEraseActive)
            break;
        if (event->button() == Qt::LeftButton && m_mode == InkMode::Pen) {
            beginStroke(kMouseStrokeId, g, 1.0, timestampMs, 0.0, 1, Role::Pen);
            // 仅在笔迹确实建立后标记激活：beginStroke 在客户区未就绪时静默
            // return，此时置位会造成 m_active 空而标志残留、后续 move/release
            // 走空 id 分支（无害但状态不实）
            m_mousePenActive = m_active.contains(kMouseStrokeId);
        } else if (event->button() == Qt::RightButton ||
                   (event->button() == Qt::LeftButton && m_mode == InkMode::Eraser)) {
            beginStroke(kMouseStrokeId, g, 1.0, timestampMs, 0.0, 1, Role::Eraser);
            m_mouseEraseActive = m_active.contains(kMouseStrokeId);
        }
        // 记录启动按钮：右键擦除中另一键的释放不应误中断擦除
        if (m_active.contains(kMouseStrokeId))
            m_active[kMouseStrokeId].startButton = event->button();
        break;
    case QEvent::MouseMove:
        if (m_mousePenActive || m_mouseEraseActive)
            moveStroke(kMouseStrokeId, g, 1.0, timestampMs);   // 鼠标无压感，恒 1.0
        break;
    case QEvent::MouseButtonRelease: {
        // 仅匹配启动笔迹的按钮，避免掌缘误触另一键导致擦除/书写被中断
        const Qt::MouseButton startedWith =
            m_active.contains(kMouseStrokeId)
                ? m_active[kMouseStrokeId].startButton : event->button();
        if (event->button() == Qt::LeftButton && m_mousePenActive
            && startedWith == Qt::LeftButton) {
            m_mousePenActive = false;
            endStroke(kMouseStrokeId, g, 1.0, timestampMs);
        } else if (m_mouseEraseActive && startedWith == event->button()
                   && (event->button() == Qt::RightButton
                       || event->button() == Qt::LeftButton)) {
            m_mouseEraseActive = false;
            endStroke(kMouseStrokeId, g, 1.0, timestampMs);
        }
        break;
    }
    default:
        break;
    }
}

} // namespace lp
