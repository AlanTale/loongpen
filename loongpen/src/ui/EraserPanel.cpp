// ============================================================================
// EraserPanel.cpp —— 橡皮参数面板实现
// ============================================================================

#include "ui/EraserPanel.h"
#include "ink/PenSettingsImpl.h"

#include <QPainter>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>

namespace lp {

static constexpr int kPanelWidth = 180;  // spec：固定逻辑宽 180px

// 三档橡皮圆点按钮：48×48 热区，内部圆点直径不同以示档位
class EraserDotButton : public QPushButton {
public:
    explicit EraserDotButton(int dotDiameter, QWidget* parent = nullptr)
        : QPushButton(parent), m_dot(dotDiameter)
    {
        setCheckable(true);
        setFixedSize(48, 48);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        // 内部圆点（深蓝空心圆示意橡皮印大小）
        QRectF dot = QRectF(0, 0, m_dot, m_dot);
        dot.moveCenter(rect().center());
        QPen pen(iconsInkColor(), 2.2);
        pen.setCapStyle(Qt::RoundCap);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(dot);
        // 选中态：外圈深蓝描边
        if (isChecked()) {
            QRectF ring = QRectF(rect()).adjusted(2, 2, -2, -2);
            p.setPen(QPen(iconsInkColor(), 3.0));
            p.drawEllipse(ring);
        }
    }

private:
    int m_dot;
    static QColor iconsInkColor() { return QColor(0x1A, 0x4B, 0x8C); }
};

EraserPanel::EraserPanel(QWidget* parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint
                        | Qt::X11BypassWindowManagerHint)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_X11DoNotAcceptFocus);    // 纯鼠标 UI：不夺 WPS 键盘焦点
    setAttribute(Qt::WA_ShowWithoutActivating);
    setFixedWidth(kPanelWidth);
    buildUi();
    syncFromSettings();

    // 左右双向同步：另一侧改档位时本面板实时刷新
    connect(PenSettingsImpl::instance(), &PenSettingsImpl::eraserSizeChanged,
            this, [this]() { syncFromSettings(); });
}

void EraserPanel::buildUi()
{
    // 紧凑面板：外边距 12/10/12/12 → 10/8/10/10，行距 14 → 10，
    // 关闭按钮 32 → 28（三档圆点与【清页】的 48 热区不变）
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 10);
    root->setSpacing(10);

    // —— 第一行：标题 + 右上角收起 ——
    auto* head = new QHBoxLayout();
    auto* title = new QLabel(QStringLiteral("橡皮"));
    title->setStyleSheet("color:#1A4B8C; font-size:15px; font-weight:600;");
    auto* closeBtn = new QToolButton();
    closeBtn->setText(QStringLiteral("\u2715"));  // ✕
    closeBtn->setFixedSize(28, 28);
    closeBtn->setStyleSheet(
        "QToolButton{color:#1A4B8C; font-size:15px; border:none;}"
        "QToolButton:pressed{color:#888888;}");
    connect(closeBtn, &QToolButton::clicked, this, [this]() {
        hide();
        emit panelClosed();
    });
    head->addWidget(title);
    head->addStretch();
    head->addWidget(closeBtn);
    root->addLayout(head);

    // —— 三档尺寸圆点按钮（32/64/128 逻辑直径，圆点视觉大小按档位递增） ——
    // 圆点只做"档位示意"：真实直径 128 若直接映射会超出 48×48 热区，因此按
    // 档位序号在 18~40 之间线性取值（三档视觉可区分且不溢出热区）。
    const QVector<int>& sizes = PenSettingsImpl::eraserSizes();
    auto* row = new QHBoxLayout();
    row->setSpacing(6);
    row->addStretch();
    for (int i = 0; i < sizes.size(); ++i) {
        const int dot = 18 + (40 - 18) * i / qMax(1, int(sizes.size()) - 1);
        auto* btn = new EraserDotButton(dot);
        const int sz = sizes[i];
        connect(btn, &QPushButton::clicked, this, [this, sz]() {
            PenSettingsImpl::instance()->setEraserSize(sz);
            // 再点当前档位：值为无变化、不发信号，但按钮已被 clicked 取消勾选
            // → 面板会显示"没有任何档位被选中"。按单例值重渲染以保留选中圆圈。
            syncFromSettings();
        });
        m_sizeBtns.append(btn);
        row->addWidget(btn);
    }
    row->addStretch();
    root->addLayout(row);

    // —— 【清页】按钮：大热区，单次点击直接清（spec 确认无二次确认） ——
    auto* clearBtn = new QPushButton(QStringLiteral("清 页"));
    clearBtn->setMinimumHeight(48);
    clearBtn->setStyleSheet(
        "QPushButton{color:#FFFFFF; background:#1A4B8C; border-radius:8px;"
        " font-size:16px; font-weight:600;}"
        "QPushButton:pressed{background:#123A70;}");
    connect(clearBtn, &QPushButton::clicked, this, &EraserPanel::clearPageClicked);
    root->addWidget(clearBtn);

    adjustSize();
}

QSize EraserPanel::panelSize() const
{
    return QSize(kPanelWidth, sizeHint().height());
}

void EraserPanel::syncFromSettings()
{
    const int cur = PenSettingsImpl::instance()->eraserSize();
    const QVector<int>& sizes = PenSettingsImpl::eraserSizes();
    for (int i = 0; i < m_sizeBtns.size() && i < sizes.size(); ++i) {
        QSignalBlocker block(m_sizeBtns[i]);
        m_sizeBtns[i]->setChecked(sizes[i] == cur);
    }
}

void EraserPanel::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    QRectF body = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    p.setPen(QPen(QColor(0x1A, 0x4B, 0x8C, 90), 1.5));
    p.setBrush(QColor(255, 255, 255, 248));
    p.drawRoundedRect(body, 10, 10);
}

} // namespace lp
