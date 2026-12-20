// ============================================================================
// PenSettingsImpl.cpp —— 全局软笔/橡皮参数单例实现
// ============================================================================

#include "ink/PenSettingsImpl.h"

#include <QFile>
#include <QSettings>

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

// 默认笔型的持久化位置：与 update.ini 同目录（~/.config/loongpen/pen.ini）。
// 只存用户显式选择的笔型；无文件/无键时按出厂软笔。
constexpr char kKindKey[] = "pen/kind";
} // namespace

PenKind PenSettingsImpl::loadKindSetting()
{
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("loongpen"), QStringLiteral("pen"));
    const QString value = settings.value(QString::fromLatin1(kKindKey)).toString().trimmed();
    return value.compare(QStringLiteral("hard"), Qt::CaseInsensitive) == 0
               ? PenKind::Hard
               : kDefaultPenKind;
}

void PenSettingsImpl::saveKindSetting(PenKind kind)
{
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("loongpen"), QStringLiteral("pen"));
    settings.setValue(QString::fromLatin1(kKindKey),
                      kind == PenKind::Hard ? QStringLiteral("hard")
                                            : QStringLiteral("soft"));
    settings.sync();
}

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
    // 上次选择的默认笔型（无配置时为软笔）：进程启动即沿用，
    // 之后每次进入放映的 reset() 也回到这个值。
    m_defaultKind = loadKindSetting();
    m_kind = m_defaultKind;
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
        if (kind == m_kind && kind == m_defaultKind)
            return;
        m_kind = kind;
        m_defaultKind = kind;   // 用户选择即成为下次放映的默认笔型
    }
    saveKindSetting(kind);      // 持久化（设置页「硬笔/软笔」按钮与画笔面板共用）
    emit penKindChanged(kind);  // 左右侧边栏双向同步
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
    // （值未变时 setter 自身会跳过发信号，不会产生多余刷新）。
    // 笔型例外：回到配置里的默认值（无配置即软笔），用户选择可跨放映保留。
    // 注意：这里只恢复运行时 m_kind，绝不调用 setPenKind()——后者会持久化写
    // pen.ini 并改写 m_defaultKind，导致课程预设退出放映时覆盖教师保存的默认笔型。
    setPenColor(QColor(int(kDefaultColorRed), int(kDefaultColorGreen),
                       int(kDefaultColorBlue)));
    setPenWidth(kDefaultPenWidth);
    setEraserSize(kDefaultEraserSize);
    bool kindChanged = false;
    PenKind kind = kDefaultPenKind;
    {
        QMutexLocker locker(&m_mutex);
        kind = m_defaultKind;
        if (m_kind != kind) {
            m_kind = kind;
            kindChanged = true;
        }
    }
    if (kindChanged)
        emit penKindChanged(kind);
}

void PenSettingsImpl::syncDefaultPenKind(PenKind kind)
{
    QMutexLocker locker(&m_mutex);
    m_defaultKind = kind;
}

void PenSettingsImpl::applySessionPreset(PenKind kind, qreal width,
                                         const QColor& color, int eraserSize)
{
    // 先设笔型：只改运行时 m_kind，绝不调用 setPenKind（那会持久化并改
    // m_defaultKind）。锁内比较、锁外发信号，与其它 setter 线程语义一致。
    bool kindChanged = false;
    {
        QMutexLocker locker(&m_mutex);
        if (kind != m_kind) {
            m_kind = kind;
            kindChanged = true;
        }
    }
    if (kindChanged)
        emit penKindChanged(kind);

    // 其余参数复用既有 setter（自带范围钳制/档位吸附与值未变跳信号）
    setPenColor(color);
    setPenWidth(width);
    setEraserSize(eraserSize);
}

void PenSettingsImpl::resetToFactory()
{
    // 设置页「重置」：删除默认笔型配置，内存回到出厂软笔（不再写回文件）
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("loongpen"), QStringLiteral("pen"));
    settings.clear();
    settings.sync();
    QFile::remove(settings.fileName());

    bool changed = false;
    {
        QMutexLocker locker(&m_mutex);
        m_defaultKind = kDefaultPenKind;
        if (m_kind != kDefaultPenKind) {
            m_kind = kDefaultPenKind;
            changed = true;
        }
    }
    if (changed)
        emit penKindChanged(kDefaultPenKind);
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
