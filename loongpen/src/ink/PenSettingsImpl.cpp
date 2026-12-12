// ============================================================================
// PenSettingsImpl.cpp —— 全局软笔/橡皮参数单例实现
// ============================================================================

#include "ink/PenSettingsImpl.h"

namespace lp {

namespace {
constexpr qreal kDefaultColorRed   = 0xE6;
constexpr qreal kDefaultColorGreen = 0x00;
constexpr qreal kDefaultColorBlue  = 0x00;
constexpr qreal kDefaultPenWidth   = 5.0;   // 默认笔记粗细 5（原 4，板书观感更饱满）
constexpr int   kDefaultEraserSize = 64;
// 默认软笔：行笔恒为满宽，只在末尾按 100ms 时间窗收锋（快写尾长、慢写
// 尾短、末尾停留则钝圆），与鸿合 HHStrokesVaryWidthBackwardTime 一致。
constexpr PenKind kDefaultPenKind  = PenKind::Soft;
} // namespace

const QVector<int>& PenSettingsImpl::eraserSizes()
{
    // 三档橡皮直径（逻辑px）：小/中/大。唯一事实来源，见头文件说明。
    // 本轮调整：原「大(64)」→ 中、原「中(32)」→ 小，并新增更大的 128 作为
    // 大档 —— 三档整体上移一档，每个档位都大于旧版同档。
    static const QVector<int> kSteps{ 32, 64, 128 };
    return kSteps;
}

PenSettingsImpl::PenSettingsImpl(QObject* parent)
    : PenSettings(parent)
    , m_color(int(kDefaultColorRed), int(kDefaultColorGreen), int(kDefaultColorBlue))
    , m_width(kDefaultPenWidth)
    , m_eraser(kDefaultEraserSize)
    , m_kind(kDefaultPenKind)
{
}

PenSettingsImpl* PenSettingsImpl::instance()
{
    static PenSettingsImpl s_instance;
    return &s_instance;
}

QColor PenSettingsImpl::penColor() const
{
    QMutexLocker locker(&m_mutex);
    return m_color;
}

qreal PenSettingsImpl::penWidth() const
{
    QMutexLocker locker(&m_mutex);
    return m_width;
}

int PenSettingsImpl::eraserSize() const
{
    QMutexLocker locker(&m_mutex);
    return m_eraser;
}

PenKind PenSettingsImpl::penKind() const
{
    QMutexLocker locker(&m_mutex);
    return m_kind;
}

void PenSettingsImpl::setPenKind(PenKind kind)
{
    {
        QMutexLocker locker(&m_mutex);
        if (kind == m_kind)
            return;
        m_kind = kind;
    }
    emit penKindChanged(kind);   // 左右侧边栏双向同步
}

void PenSettingsImpl::setPenColor(const QColor& color)
{
    if (!color.isValid())
        return;
    {
        QMutexLocker locker(&m_mutex);
        if (color == m_color)
            return;
        m_color = color;
    }
    emit penColorChanged(color);   // 左右侧边栏双向同步
}

void PenSettingsImpl::setPenWidth(qreal width)
{
    // NaN/Inf 防护：qFuzzyCompare 对 NaN 恒为 false，NaN 会穿透 qBound 写入
    if (!qIsFinite(width))
        return;
    const qreal w = qBound(1.0, width, 20.0);   // 契约范围 1~20
    {
        QMutexLocker locker(&m_mutex);
        if (qFuzzyCompare(w, m_width))
            return;
        m_width = w;
    }
    emit penWidthChanged(w);
}

void PenSettingsImpl::reset()
{
    // 放映会话不保留任何参数：走 setter 以复用范围钳制与 changed 信号
    // （值未变时 setter 自身会跳过发信号，不会产生多余刷新）
    setPenColor(QColor(int(kDefaultColorRed), int(kDefaultColorGreen),
                       int(kDefaultColorBlue)));
    setPenWidth(kDefaultPenWidth);
    setEraserSize(kDefaultEraserSize);
    setPenKind(kDefaultPenKind);
}

void PenSettingsImpl::setEraserSize(int size)
{
    // 先把输入钳制到档位区间再求最近档位：直接计算 size - steps[i] 时，
    // INT_MIN 附近（以及 INT_MAX 减去档位值）的输入会触发有符号整数溢出
    // （UBSan 可复现：-2147483648 - 32 cannot be represented in type 'int'）。
    // 钳制到 [32,128] 后最近档位结果与原意一致（过小 → 32、过大 → 128），
    // 但不再有未定义行为。
    const QVector<int>& steps = eraserSizes();
    const int lo = steps.first();
    const int hi = steps.last();
    const int clamped = qBound(lo, size, hi);
    int best = lo;
    int bestDiff = qAbs(clamped - best);
    for (int i = 1; i < steps.size(); ++i) {
        const int diff = qAbs(clamped - steps[i]);
        if (diff < bestDiff) {
            best = steps[i];
            bestDiff = diff;
        }
    }
    {
        QMutexLocker locker(&m_mutex);
        if (best == m_eraser)
            return;
        m_eraser = best;
    }
    emit eraserSizeChanged(best);
}

} // namespace lp
