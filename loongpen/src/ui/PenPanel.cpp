// ============================================================================
// PenPanel.cpp —— 软笔参数面板实现
// ============================================================================

#include "ui/PenPanel.h"
#include "ui/Icons.h"
#include "ink/PenSettingsImpl.h"

#include <QPainter>
#include <QGridLayout>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QButtonGroup>
#include <QLabel>
#include <QSlider>
#include <QPushButton>
#include <QToolButton>
#include <QVariant>

namespace lp {

static constexpr int kPanelWidth = 220;  // spec：固定逻辑宽 220px

PenPanel::PenPanel(QWidget* parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint
                        | Qt::X11BypassWindowManagerHint)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_X11DoNotAcceptFocus);    // 纯鼠标 UI：不夺 WPS 键盘焦点
    setAttribute(Qt::WA_ShowWithoutActivating);
    setFixedWidth(kPanelWidth);
    buildUi();
    syncFromSettings();

    // 左右双向同步：任何一侧改参数，本面板打开时实时刷新显示
    auto* ps = PenSettingsImpl::instance();
    connect(ps, &PenSettingsImpl::penColorChanged, this, [this]() { syncFromSettings(); });
    connect(ps, &PenSettingsImpl::penWidthChanged, this, [this]() { syncFromSettings(); });
    connect(ps, &PenSettingsImpl::penKindChanged, this, [this]() { syncFromSettings(); });
}

void PenPanel::buildUi()
{
    // 紧凑面板：外边距 12/10/12/12 → 10/8/10/10，行距 12 → 10，
    // 头部 32 → 28、色块间距 10 → 8（色块 40 热区不变）
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 10);
    root->setSpacing(10);

    // —— 第一行：面板标题（笔型在下方切换） + 右上角收起 ——
    auto* head = new QHBoxLayout();
    auto* tipIcon = new QLabel();
    tipIcon->setPixmap(icons::penTipIcon(24).pixmap(24, 24));
    tipIcon->setFixedSize(28, 28);
    auto* tipText = new QLabel(QStringLiteral("画笔"));
    tipText->setStyleSheet("color:#1A4B8C; font-size:15px; font-weight:600;");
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
    head->addWidget(tipIcon);
    head->addWidget(tipText);
    head->addStretch();
    head->addWidget(closeBtn);
    root->addLayout(head);

    // —— 笔型切换：色块上方一行，两个 40×40 按钮（与色块同规格） ——
    // 互斥且不可取消：笔型必须有值；点击即写入单例，左右面板经
    // penKindChanged 同步。书写中切换只影响下一笔（笔画在落笔时锁定）。
    const QString typeBtnStyle = QStringLiteral(
        "QPushButton{background:#FFFFFF; border:3px solid #BBBBBB;"
        " border-radius:6px; padding:0;}"
        "QPushButton:checked{border:3px solid #1A4B8C; background:#EAF1FA;}");
    auto* typeRow = new QHBoxLayout();
    typeRow->setSpacing(16);   // 两组之间（与色块间距接近，保持节奏一致）

    auto* hardOpt = new QHBoxLayout();
    hardOpt->setSpacing(4);
    m_hardBtn = new QPushButton();
    m_hardBtn->setCheckable(true);
    m_hardBtn->setFixedSize(40, 40);   // spec：与六色方块同规格
    m_hardBtn->setIcon(icons::hardPenSampleIcon(32));
    m_hardBtn->setIconSize(QSize(32, 32));
    m_hardBtn->setStyleSheet(typeBtnStyle);
    m_hardBtn->setToolTip(QStringLiteral("硬笔：恒定粗细"));
    m_hardLabel = new QLabel(QStringLiteral("硬笔"));
    hardOpt->addWidget(m_hardBtn);
    hardOpt->addWidget(m_hardLabel);

    auto* softOpt = new QHBoxLayout();
    softOpt->setSpacing(4);
    m_softBtn = new QPushButton();
    m_softBtn->setCheckable(true);
    m_softBtn->setFixedSize(40, 40);
    m_softBtn->setIcon(icons::softPenSampleIcon(32));
    m_softBtn->setIconSize(QSize(32, 32));
    m_softBtn->setStyleSheet(typeBtnStyle);
    m_softBtn->setToolTip(QStringLiteral("软笔：起笔饱满，快写收锋"));
    m_softLabel = new QLabel(QStringLiteral("软笔"));
    softOpt->addWidget(m_softBtn);
    softOpt->addWidget(m_softLabel);

    // QButtonGroup 互斥：再点已选中按钮保持选中（不会变成"无笔型"）
    auto* typeGroup = new QButtonGroup(this);
    typeGroup->setExclusive(true);
    typeGroup->addButton(m_hardBtn);
    typeGroup->addButton(m_softBtn);
    connect(m_hardBtn, &QPushButton::clicked, this, []() {
        PenSettingsImpl::instance()->setPenKind(PenKind::Hard);
    });
    connect(m_softBtn, &QPushButton::clicked, this, []() {
        PenSettingsImpl::instance()->setPenKind(PenKind::Soft);
    });

    typeRow->addStretch();
    typeRow->addLayout(hardOpt);
    typeRow->addLayout(softOpt);
    typeRow->addStretch();
    root->addLayout(typeRow);

    // —— 六色选色方块：两行三列，每块 40×40（大热区） ——
    const QColor colors[6] = {
        QColor(0x00, 0x00, 0x00),  // 黑
        QColor(0xFF, 0xFF, 0xFF),  // 白
        QColor(0xE6, 0x00, 0x00),  // 红
        QColor(0xF2, 0xC2, 0x00),  // 黄
        QColor(0x00, 0xA6, 0x51),  // 绿
        QColor(0x00, 0x72, 0xC6),  // 蓝
    };
    auto* grid = new QGridLayout();
    grid->setSpacing(8);
    for (int i = 0; i < 6; ++i) {
        auto* btn = new QPushButton();
        btn->setCheckable(true);
        btn->setFixedSize(40, 40);
        // 白色方块需要浅灰描边才能看见；选中统一深蓝描边
        btn->setStyleSheet(QStringLiteral(
            "QPushButton{background:%1; border-radius:6px;"
            " border:3px solid %2;}"
            "QPushButton:checked{border:3px solid #1A4B8C;}")
            .arg(colors[i].name(),
                 colors[i] == QColor(0xFF, 0xFF, 0xFF) ? QStringLiteral("#BBBBBB")
                                                       : QStringLiteral("transparent")));
        const QColor c = colors[i];
        btn->setProperty("inkColor", c);   // 供 colorIndex 精确比较，免样式表字符串匹配
        connect(btn, &QPushButton::clicked, this, [this, c]() {
            PenSettingsImpl::instance()->setPenColor(c);
            // 再点当前已选颜色：setPenColor 判定"值未变"而跳过发信号，但按钮自身
            // 的 clicked 已把它取消勾选 → 面板会显示"没有任何颜色被选中"。
            // 这里按单例值重新渲染一次，保证再次点击当前颜色仍保留选中边框。
            syncFromSettings();
        });
        m_colorBtns.append(btn);
        grid->addWidget(btn, i / 3, i % 3);
    }
    // 面板宽度按 spec 固定 220，六色块（3×40 + 2×8 = 136）居中摆放，
    // 避免整块偏左、右侧留下一大块不对称白边（与橡皮面板的三档圆点居中对齐）
    auto* gridRow = new QHBoxLayout();
    gridRow->addStretch();
    gridRow->addLayout(grid);
    gridRow->addStretch();
    root->addLayout(gridRow);

    // —— 粗细滑块（1~20）+ 当前值 ——
    auto* row = new QHBoxLayout();
    auto* label = new QLabel(QStringLiteral("粗细"));
    label->setStyleSheet("color:#1A4B8C; font-size:14px;");
    m_widthSlider = new QSlider(Qt::Horizontal);
    m_widthSlider->setRange(1, 20);
    m_widthSlider->setMinimumHeight(44);  // 大热区
    m_widthValue = new QLabel();
    m_widthValue->setFixedWidth(28);
    m_widthValue->setStyleSheet("color:#1A4B8C; font-size:14px;");
    connect(m_widthSlider, &QSlider::valueChanged, this, [this](int v) {
        PenSettingsImpl::instance()->setPenWidth(v);
        m_widthValue->setNum(v);
    });
    row->addWidget(label);
    row->addWidget(m_widthSlider, 1);
    row->addWidget(m_widthValue);
    root->addLayout(row);

    adjustSize();
}

QSize PenPanel::panelSize() const
{
    return QSize(kPanelWidth, sizeHint().height());
}

int PenPanel::colorIndex(const QColor& c) const
{
    for (int i = 0; i < m_colorBtns.size(); ++i) {
        // 直接用按钮属性记录的颜色值比较，避免样式表字符串匹配的脆弱性。
        // 用 qvariant_cast 而非 QVariant::toColor()：后者在部分 Qt6 版本的头文件
        // 布局下可能不可用，qvariant_cast 跨版本更可靠（语义等价）
        if (qvariant_cast<QColor>(m_colorBtns[i]->property("inkColor")) == c)
            return i;
    }
    return -1;
}

void PenPanel::syncFromSettings()
{
    auto* ps = PenSettingsImpl::instance();
    const QColor cur = ps->penColor();
    for (int i = 0; i < m_colorBtns.size(); ++i) {
        QSignalBlocker block(m_colorBtns[i]);  // 避免回环
        m_colorBtns[i]->setChecked(i == colorIndex(cur));
    }
    const int w = qRound(ps->penWidth());
    QSignalBlocker block(m_widthSlider);
    m_widthSlider->setValue(w);
    m_widthValue->setNum(w);

    // 笔型：互斥勾选 + 文字高亮（不做 QSignalBlocker：互斥组的自动取消
    // 依赖按钮自身的 toggled 信号，屏蔽后另一个按钮不会跟着取消）。
    // 本面板只连 clicked，程序化 setChecked 不会回环到 setPenKind。
    const PenKind kind = ps->penKind();
    m_hardBtn->setChecked(kind == PenKind::Hard);
    m_softBtn->setChecked(kind == PenKind::Soft);
    const QString selectedStyle =
        QStringLiteral("color:#1A4B8C; font-size:14px; font-weight:600;");
    const QString normalStyle = QStringLiteral("color:#5B6472; font-size:14px;");
    m_hardLabel->setStyleSheet(kind == PenKind::Hard ? selectedStyle : normalStyle);
    m_softLabel->setStyleSheet(kind == PenKind::Soft ? selectedStyle : normalStyle);
}

void PenPanel::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    // 纯白圆角面板 + 浅描边（轻微阴影用半透明外圈模拟，保持扁平）
    QRectF body = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    p.setPen(QPen(QColor(0x1A, 0x4B, 0x8C, 90), 1.5));
    p.setBrush(QColor(255, 255, 255, 248));
    p.drawRoundedRect(body, 10, 10);
}

} // namespace lp
