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

// —— 软笔（笔型 2）：末尾时间窗回锋（鸿合 HHStrokesVaryWidthBackwardTime）——
// 真正的软笔实现不在采集层，而在 StrokesAlgorithm.dll 的
// HHStrokesVaryWidthBackwardTime（笔型 2 = createFitStroke(2)）：
//   · 行笔恒为满宽（权重 1.0），线的大部分位置宽度固定；
//   · 只有末尾收锋：endCreate/prepareBackwardPath(0x10015eb0) 从末点向前
//     累计"时间差 <= this+0xb0(=100.0ms)"的点，得到回锋窗口；
//   · 窗口内按累计弧长把半宽从 0.5W 线性降到 0.25W
//     （setPointsPressureInfo：pressure = 半宽*2/W，即 1.0 → 0.5，半宽圆头）；
//   · 窗口内累计弧长 <= 1e-6 → 不生成回锋（末尾停留 → 满宽钝圆头）；
//   · 起笔圆半径 = W/10（startCreate 0x10013680 的 addEllipse(width/10)），
//     即直径 0.2W，随后第一个移动点作为窗口起点回到满宽。
// 由此快写尾迹长（100ms 走的距离长）、慢写尾迹短、末尾停留则钝圆。
constexpr qreal kHHMinSamplePx        = 0.1;   // 采样最小距离（硬笔/软笔共用，鸿合 0.1）
constexpr double kHHBackwardWindowMs  = 100.0; // 回锋时间窗（鸿合 this+0xb0）
constexpr qreal kHHTailWidthRatio     = 0.5;   // 末点权重（1.0 → 0.5，半宽圆头）
constexpr qreal kHHStartDiameterRatio = 0.2;   // 起笔圆直径 / 笔宽（半径 W/10）

// 笔尖补偿的最小事件步长（逻辑px）：低于该步长时半段滞后仅 1~2px，
// 不值得为它引入与下一段的抗锯齿边缘叠加；超过时才画"补偿尾巴"到最新点。
// 阈值对齐鸿合 HHStrokesFixWidth::creating（笔型 1/2 共用）：相邻点距 >=7.0
// 走 creatingExtend，<7.0 走 creatingContract。
constexpr qreal kTipCompMinStepPx   = 7.0;
// 收笔最小段长（逻辑px）：释放点与上一采样点距离小于该值时不追加末点
//（鸿合 FixWidthFill/VaryWidthBackwardTime::endCreate 的 1.0 判定）。
constexpr qreal kHHReleaseMinPx     = 1.0;
} // namespace

// 软笔行笔恒为满宽 1.0，仅末尾 100ms 时间窗内收锋；硬笔恒为满宽 1.0。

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
        // 接触面积推算的伪值，采信会破坏硬笔恒宽与软笔满宽行笔，故仍按 1.0。
        // 笔型 2 的宽度不取压力（鸿合 setPointsPressureInfo 强制满宽），
        // 因此这里不再读取设备压力，统一按 1.0 传入。
        const qreal pressure = 1.0;
        const bool realPressure = false;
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
        st.useRealPressure = false;   // 触屏/鼠标无压感，走固定权重模型
        // 起笔：硬笔满宽 1.0；软笔起笔圆直径 = 0.2W（鸿合 startCreate 的
        // addEllipse 半径 W/10），第一个移动点成为回锋窗口起点后回到满宽。
        InkPoint p0{st.pressNorm, 1.0};
        if (st.kind == PenKind::Soft) {
            p0.pressure = kHHStartDiameterRatio;
            st.pointMs.append(timestampMs);
            st.softTaperFrom = 0;
        }
        st.smoothed.append(p0);   // 平滑点列以按下圆点开头
        st.lastEmitted = p0;
        st.rawPrev = p0;
        st.rawPrev2 = p0;   // 必须与 rawPrev 同步初始化：否则"按下→一次移动→抬起"
                            // 时 finishPenStroke 会拿默认 (0,0) 当贝塞尔控制点，
                            // 笔迹尾部被拉出一条指向左上角的杂线
        st.filtPos = st.pressNorm;   // 抑抖滤波状态从按下点起步
        st.rawCount = 1;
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
        // 抬笔时间参与软笔回锋窗口：停留后抬手（时间差大）→ 窗口内几乎无
        // 位移 → 不收锋，末点保持满宽（钝圆头，对应鸿合实测图三）。
        finishPenStroke(st, InkPoint{npos, pressure}, timestampMs);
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

    // 2) 降采样：硬笔/软笔均为 0.1 逻辑px（鸿合 creating 的 0.1 判定）。
    //    软笔不再用 2px 采样：回锋窗口按时间窗取点，采样过稀会让窗口内
    //    的点数不足，尾部收窄变形成折线。
    const qreal ds = BezierSmoother::distPx(st.lastAcceptedRaw, cur.pos, phys);
    const qreal dpr = m_dpr > 0.0 ? m_dpr : 1.0;
    if (ds < kHHMinSamplePx * dpr)
        return;
    st.lastAcceptedRaw = cur.pos;

    // 3) 行笔权重恒为满宽；软笔只在末尾时间窗内收锋（applyBackwardTaper 改写）。
    filtered.pressure = 1.0;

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
        if (!st.pointMs.isEmpty())
            st.pointMs.removeLast();
        st.hasTipTail = false;
    }

    const InkPoint segEnd = samples.last();

    if (st.kind == PenKind::Soft) {
        // 软笔：整段替换尾部而非追加。回锋窗口会持续改写最近 100ms 内
        // 已提交点的权重（窗口前移时旧点恢复满宽、新点进入窗口收窄），
        // 增量追加无法表达这种改写。
        // 因此不走笔尖补偿尾巴：末点就是当前滤波点，替换后立即显示。
        for (const InkPoint& p : samples)
            appendSoftSample(st, p, phys, timestampMs);
        const int endIdx = st.smoothed.size() - 1;
        const int winStart = applyBackwardTaper(st);
        // 替换起点取"上次窗口起点"与"本次窗口起点"的较小者：正常情况下二者
        // 相同或本次更大；时间戳乱序使窗口回退时，必须从更早处重新提交，
        // 否则被改回满宽的点只会更新矢量、实时像素保持不变。
        const int from = qBound(0, qMin(st.softTaperFrom, winStart), endIdx);
        submitSegment(st, st.smoothed.mid(from, endIdx - from + 1), from);
        st.lastEmitted = st.smoothed.last();
        st.softTaperFrom = winStart;

        st.rawPrev2 = st.rawPrev;
        st.rawPrev = filtered;
        ++st.rawCount;
        return;
    }

    // 笔尖补偿：中点法每段只画到 mid(p1,p2)，最新采样点本身永不落笔 ——
    // 笔尖恒定落后手指半个事件间隔（60Hz ≈8ms，空间滞后 = 0.5×事件步长，
    // 快写时可达十余像素，肉眼可见"笔迹追不上手"）。
    // 这里把当前滤波点追加到本段末尾，让笔尖本次就抵达手指位置；
    // 该点只是实时预览（下次移动前会被摘掉），不入矢量，保证点列不倒序。
    // 衔接点保持为本段原本的末点（mid），下一段曲线从它起笔，不会出现回退线。
    //
    // 仅在"步长大到肉眼可辨"时补偿：补偿尾巴与下一段会重叠填充，在抗锯齿
    // 边缘留下一次额外覆盖率叠加（R5 周期性叠加检测）。慢写（每事件 <7 逻辑px）
    // 的滞后本来只有 1~3px，不值得用画质换；快写时滞后达到十余像素，必须补偿。
    const bool tipCompensate = ds >= kTipCompMinStepPx * dpr;
    if (tipCompensate)
        samples.append(filtered);

    // 硬笔：所有平滑点立即提交，宽度恒 1.0。
    st.smoothed += samples;
    st.hasTipTail = tipCompensate;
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

void InkInputHandlerImpl::finishPenStroke(ActiveStroke& st, const InkPoint& release,
                                         quint64 timestampMs)
{
    QVector<InkPoint> taperWindow;   // 末段权重回改的点（非空 → 抬笔需重绘该区域）
    // 末尾的笔尖补偿尾巴只是实时预览：入库前摘掉，保证矢量点列严格单调。
    // 它的像素由抬笔重绘窗口覆盖（下面把最后真实位置并入窗口包围盒）。
    const bool hadTipTail = st.hasTipTail;
    if (hadTipTail) {
        st.smoothed.removeLast();
        if (!st.pointMs.isEmpty())
            st.pointMs.removeLast();
        st.hasTipTail = false;
    }
    if (m_worker && !m_clientRect.isEmpty()) {
        const QSizeF phys = physSize();
        // 释放点不做抑抖滤波：滤波后的轨迹相对真实落点存在最多约 0.7×位移的滞后，
        // 短笔画（点、顿笔、短横）会被明显截短。端点必须落在用户抬笔的位置，
        // 最后一段的轻微抖动可接受。
        const qreal dprNow = m_dpr > 0.0 ? m_dpr : 1.0;

        if (st.smoothed.size() == 1) {
            // 轻点：press+release 距离 <3px → 保留按下时已画的圆点笔迹
            if (BezierSmoother::distPx(st.pressNorm, release.pos, phys) < kTapDistPx) {
                writeStrokeToStore(st);
                submitEndStroke(st);
                return;
            }
            // 漂移（中间点全被降采样）：补一段直线连到释放点。
            // 宽度保持满宽：鸿合只有 startCreate 的起笔圆是 W/10 半径，
            // creating 阶段产生的点一律满宽（本笔没有足够点算回锋窗口）。
            InkPoint r = release;
            r.pressure = 1.0;
            submitSegment(st, QVector<InkPoint>{st.lastEmitted, r});
            if (st.kind == PenKind::Soft)
                appendSoftSample(st, r, phys, timestampMs);
            else
                st.smoothed.append(r);
            st.lastEmitted = r;
            writeStrokeToStore(st);
            submitEndStroke(st);
            return;
        }

        if (st.kind == PenKind::Soft) {
            // 软笔：释放点按鸿合 endCreate 的 1.0 判定追加。
            // 末尾是否收锋、收多长，完全由"末点向前 100ms 时间窗"决定：
            //   快写 → 窗口内行程长 → 长收尾（图一）；
            //   慢写 → 窗口内行程短 → 短收尾（图二）；
            //   末尾停留 → 抬手时间把窗口推后，窗口内几乎无位移 → 不收锋（图三）。
            const quint64 relMs =
                timestampMs > 0
                    ? timestampMs
                    : (st.pointMs.isEmpty() ? 0 : st.pointMs.last() + 8);
            const qreal releaseDistPx =
                BezierSmoother::distPx(st.lastAcceptedRaw, release.pos, phys) / dprNow;
            if (releaseDistPx >= kHHReleaseMinPx) {
                // 只补释放点本身（鸿合 endCreate 的语义）。不能像硬笔那样补
                // 一段贝塞尔插值点：这些点的时刻都是"抬手瞬间"，会让末尾停留
                // 被稀释成"窗口内有位移"，收不出钝圆头。
                appendSoftSample(st, InkPoint{release.pos, 1.0}, phys, relMs);
            }
            const int endIdx = st.smoothed.size() - 1;
            const int from = qBound(0, qMin(st.softTaperFrom, endIdx), endIdx);
            applyBackwardTaper(st);
            submitSegment(st, st.smoothed.mid(from, endIdx - from + 1), from);
            st.lastEmitted = st.smoothed.last();
            writeStrokeToStore(st);
            // 抬笔兜底：按整笔包围盒清区，并从入库矢量整笔重绘一次。
            // 书写中的尾段替换是增量任务，若渲染线程积压/索引错位漏帧，
            // 这里一次性纠正，保证最终像素与矢量严格一致（一笔一次，成本可接受）。
            submitEndStroke(st, st.smoothed);
            return;
        }

        // 硬笔：释放点与末点距离 <1px 不追加（鸿合 endCreate 的 1.0 判定）。
        // 用 lastAcceptedRaw（原始点）而非 rawPrev（滤波点），避免滤波滞后误判。
        const qreal releaseDistPx =
            BezierSmoother::distPx(st.lastAcceptedRaw, release.pos, phys) / dprNow;
        if (releaseDistPx >= kHHReleaseMinPx) {
            QVector<InkPoint> samples;
            if (st.rawCount >= 2)
                samples = BezierSmoother::smoothSegment(st.rawPrev2, st.rawPrev, release, phys);
            st.smoothed += samples;
            st.smoothed.append(InkPoint{release.pos, 1.0});
            // 释放段立即提交：抬笔瞬间笔迹不断尾
            QVector<InkPoint> chunk;
            chunk.reserve(samples.size() + 2);
            chunk.append(st.lastEmitted);
            chunk += samples;
            chunk.append(st.smoothed.last());
            submitSegment(st, chunk);
            st.lastEmitted = chunk.last();
        }
    }
    writeStrokeToStore(st);
    // 笔尖补偿尾巴的预览像素不在矢量里：把最后真实位置并入重绘窗口包围盒，
    // 抬笔时清掉并按入库矢量重画（否则会留下一小段"幽灵"笔尖）。
    if (hadTipTail)
        taperWindow.append(InkPoint{st.lastRawPos, 1.0});
    submitEndStroke(st, taperWindow);
}

// ==========================================================================
// 软笔末尾时间窗回锋
// ==========================================================================

void InkInputHandlerImpl::appendSoftSample(ActiveStroke& st, const InkPoint& p,
                                           const QSizeF& phys, quint64 timestampMs)
{
    // 零长度重复点（按下/释放重合、TouchCancel 收尾）不重复入列：它们既不
    // 贡献弧长也不会改变尾部形状，反而会稀释时间窗内的点距。
    qreal d = 0.0;
    if (!st.smoothed.isEmpty())
        d = BezierSmoother::distPx(st.smoothed.last().pos, p.pos, phys);
    if (st.smoothed.size() >= 2 && d < 1e-3)
        return;
    st.smoothed.append(p);
    st.pointMs.append(timestampMs);
}

int InkInputHandlerImpl::applyBackwardTaper(ActiveStroke& st)
{
    const int n = st.smoothed.size();
    if (n <= 0)
        return 0;
    // 时间窗：从末点向前收集"时间差 <= 100ms"的点（鸿合 prepareBackwardPath
    // 0x10015eb0：末点时间 - 当前点时间 > this+0xb0(100.0) 即停止）。
    const quint64 tLast = st.pointMs.isEmpty() ? 0 : st.pointMs.last();
    int start = n - 1;
    while (start > 0 && st.pointMs.size() > start
           && tLast >= st.pointMs[start - 1]
           && double(tLast - st.pointMs[start - 1]) <= kHHBackwardWindowMs) {
        --start;
    }
    // 窗口外一律满宽。窗口通常随时间单调前移，只需处理"上次窗口起点 ↔
    // 本次窗口起点"这段增量（避免每帧 O(整笔)）；时间戳乱序导致窗口回退时，
    // 同一段循环同样把回退出来的点恢复满宽。
    const int prevFrom = qBound(0, st.softTaperFrom, n - 1);
    for (int i = qMin(prevFrom, start); i < qMax(prevFrom, start); ++i)
        st.smoothed[i].pressure = 1.0;

    const QSizeF phys = physSize();
    // 窗口内累计弧长（与单位无关，只用于比例）。
    qreal total = 0.0;
    for (int i = start; i + 1 < n; ++i)
        total += BezierSmoother::distPx(st.smoothed[i].pos, st.smoothed[i + 1].pos, phys);
    if (total <= 1e-6) {
        // 窗口内没有位移（末尾停留）：不生成回锋，整段保持满宽 → 钝圆头。
        for (int i = start; i < n; ++i)
            st.smoothed[i].pressure = 1.0;
        return start;
    }
    // 窗口起点 1.0 → 末点 0.5（半宽圆头），按累计弧长线性过渡。
    // 鸿合 setPointsPressureInfo：pressure = 半宽*2/W，窗口起点 0.5W → 1.0，
    // 末点 0.25W → 0.5。
    qreal acc = 0.0;
    st.smoothed[start].pressure = 1.0;
    for (int i = start + 1; i < n; ++i) {
        acc += BezierSmoother::distPx(st.smoothed[i - 1].pos, st.smoothed[i].pos, phys);
        const qreal t = qBound(0.0, acc / total, 1.0);
        st.smoothed[i].pressure = 1.0 - (1.0 - kHHTailWidthRatio) * t;
    }
    return start;
}

void InkInputHandlerImpl::submitSegment(ActiveStroke& st, const QVector<InkPoint>& points,
                                        int replaceFrom)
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
    task.replaceFrom = replaceFrom;
    m_worker->submit(task);
}

void InkInputHandlerImpl::submitEndStroke(const ActiveStroke& st,
                                          const QVector<InkPoint>& tailPoints)
{
    // 抬笔收尾：让渲染线程移除活动笔迹；tailPoints 非空时按其包围盒清区并
    // 从已入库矢量重绘（软笔末段权重被回锋窗口回改，必须覆盖旧像素）。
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
        // 取消收尾不重算回锋窗口：沿用末点当前权重（末尾通常仍是满宽）。
        p.pressure = st.smoothed.isEmpty() ? 1.0 : st.smoothed.last().pressure;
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
    const quint64 timestampMs = event->timestamp();   // 鼠标事件同样用于软笔回锋时间窗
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
