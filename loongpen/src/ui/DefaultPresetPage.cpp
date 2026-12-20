// ============================================================================
// DefaultPresetPage.cpp —— 设置窗「全局默认」页实现
// ============================================================================

#include "ui/DefaultPresetPage.h"

#include "ink/PenSettingsImpl.h"

#include <QButtonGroup>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QVBoxLayout>

namespace lp {

namespace {

QLabel* makeLabel(const QString& text, const char* role, bool wrap = false)
{
    auto* label = new QLabel(text);
    label->setProperty("role", role);
    label->setWordWrap(wrap);
    return label;
}

QPushButton* makeChoice(const QString& text, const QString& objectName,
                        QButtonGroup* group, QWidget* parent)
{
    auto* button = new QPushButton(text, parent);
    button->setObjectName(objectName);
    button->setProperty("role", "choice");
    button->setCheckable(true);
    if (group)
        group->addButton(button);
    return button;
}

QString modeLabel(const QString& mode)
{
    if (mode == QLatin1String("pen"))
        return QStringLiteral("批注");
    if (mode == QLatin1String("eraser"))
        return QStringLiteral("橡皮");
    return QStringLiteral("不启用");
}

QString kindLabel(PenKind kind)
{
    return kind == PenKind::Hard ? QStringLiteral("硬笔") : QStringLiteral("软笔");
}

QString colorLabel(const QString& name)
{
    if (name == QLatin1String("black")) return QStringLiteral("黑色");
    if (name == QLatin1String("white")) return QStringLiteral("白色");
    if (name == QLatin1String("red")) return QStringLiteral("红色");
    if (name == QLatin1String("yellow")) return QStringLiteral("黄色");
    if (name == QLatin1String("green")) return QStringLiteral("绿色");
    if (name == QLatin1String("blue")) return QStringLiteral("蓝色");
    return QStringLiteral("红色");
}

} // namespace

DefaultPresetPage::DefaultPresetPage(QWidget* parent)
    : QWidget(parent)
{
    buildUi();
    reload();
}

void DefaultPresetPage::buildUi()
{
    setObjectName(QStringLiteral("defaultPresetPage"));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);

    auto* scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("defaultPresetScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* content = new QWidget;
    content->setObjectName(QStringLiteral("defaultPresetContent"));
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(16);

    // —— 页头：标题、说明、协作插件引导语与「恢复出厂设置」 ——
    auto* head = new QHBoxLayout;
    head->setSpacing(12);
    auto* headText = new QVBoxLayout;
    headText->setSpacing(4);
    headText->addWidget(makeLabel(QStringLiteral("全局默认"), "pageTitle"));
    headText->addWidget(makeLabel(QStringLiteral("进入放映时应用的默认批注预设，未单独配置的课程生效"),
                                  "pageSubtitle", true));
    auto* collabTip = makeLabel(
        QStringLiteral("若想为单科个性化预设，请安装并转到Classisland协作插件"), "muted", true);
    collabTip->setObjectName(QStringLiteral("defaultPresetCollabTip"));
    headText->addWidget(collabTip);
    head->addLayout(headText, 1);

    m_resetButton = new QPushButton(QStringLiteral("恢复出厂设置"));
    m_resetButton->setObjectName(QStringLiteral("defaultResetButton"));
    m_resetButton->setProperty("role", "headerAction");
    head->addWidget(m_resetButton, 0, Qt::AlignTop);
    layout->addLayout(head);

    // —— 卡片：预设参数 ——
    auto* presetCard = new QFrame;
    presetCard->setObjectName(QStringLiteral("defaultPresetCard"));
    presetCard->setProperty("role", "card");
    auto* presetLayout = new QVBoxLayout(presetCard);
    presetLayout->setContentsMargins(16, 16, 16, 16);
    presetLayout->setSpacing(12);
    presetLayout->addWidget(makeLabel(QStringLiteral("批注预设"), "cardTitle"));

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(10);
    grid->setColumnMinimumWidth(0, 104);

    // 侧边栏初始状态
    auto* collapsedRow = new QHBoxLayout;
    collapsedRow->setSpacing(8);
    m_collapsedGroup = new QButtonGroup(this);
    m_collapsedExpanded = makeChoice(QStringLiteral("展开"), QStringLiteral("defaultCollapsedExpanded"),
                                     m_collapsedGroup, presetCard);
    m_collapsedCollapsed = makeChoice(QStringLiteral("收起"), QStringLiteral("defaultCollapsedCollapsed"),
                                      m_collapsedGroup, presetCard);
    collapsedRow->addWidget(m_collapsedExpanded);
    collapsedRow->addWidget(m_collapsedCollapsed);
    collapsedRow->addStretch();
    grid->addWidget(makeLabel(QStringLiteral("侧边栏初始状态"), "fieldLabel"), 0, 0);
    grid->addLayout(collapsedRow, 0, 1);

    // 初始批注模式
    auto* modeRow = new QHBoxLayout;
    modeRow->setSpacing(8);
    m_modeGroup = new QButtonGroup(this);
    m_modeNone = makeChoice(QStringLiteral("不启用"), QStringLiteral("defaultModeNone"),
                            m_modeGroup, presetCard);
    m_modePen = makeChoice(QStringLiteral("批注"), QStringLiteral("defaultModePen"),
                           m_modeGroup, presetCard);
    m_modeEraser = makeChoice(QStringLiteral("橡皮"), QStringLiteral("defaultModeEraser"),
                              m_modeGroup, presetCard);
    modeRow->addWidget(m_modeNone);
    modeRow->addWidget(m_modePen);
    modeRow->addWidget(m_modeEraser);
    modeRow->addStretch();
    grid->addWidget(makeLabel(QStringLiteral("初始批注模式"), "fieldLabel"), 1, 0);
    grid->addLayout(modeRow, 1, 1);

    m_modeNote = makeLabel(QString(), "muted", true);
    m_modeNote->setObjectName(QStringLiteral("defaultModeNote"));
    grid->addWidget(m_modeNote, 2, 1);

    // 笔迹类型
    auto* kindRow = new QHBoxLayout;
    kindRow->setSpacing(8);
    m_kindGroup = new QButtonGroup(this);
    m_kindSoft = makeChoice(QStringLiteral("软笔"), QStringLiteral("defaultKindSoft"),
                            m_kindGroup, presetCard);
    m_kindHard = makeChoice(QStringLiteral("硬笔"), QStringLiteral("defaultKindHard"),
                            m_kindGroup, presetCard);
    kindRow->addWidget(m_kindSoft);
    kindRow->addWidget(m_kindHard);
    kindRow->addStretch();
    grid->addWidget(makeLabel(QStringLiteral("笔迹类型"), "fieldLabel"), 3, 0);
    grid->addLayout(kindRow, 3, 1);

    // 笔迹大小
    auto* widthRow = new QHBoxLayout;
    widthRow->setSpacing(10);
    m_widthSlider = new QSlider(Qt::Horizontal, presetCard);
    m_widthSlider->setObjectName(QStringLiteral("defaultWidthSlider"));
    m_widthSlider->setRange(1, 20);
    m_widthSlider->setSingleStep(1);
    m_widthSlider->setPageStep(1);
    m_widthSlider->setMinimumWidth(180);
    m_widthSlider->setMaximumWidth(240);
    m_widthValue = makeLabel(QStringLiteral("5 px"), "fieldValue");
    m_widthValue->setObjectName(QStringLiteral("defaultWidthValue"));
    m_widthValue->setMinimumWidth(44);
    widthRow->addWidget(m_widthSlider);
    widthRow->addWidget(m_widthValue);
    widthRow->addStretch();
    grid->addWidget(makeLabel(QStringLiteral("笔迹大小"), "fieldLabel"), 4, 0);
    grid->addLayout(widthRow, 4, 1);

    // 笔迹颜色
    auto* colorRow = new QHBoxLayout;
    colorRow->setSpacing(8);
    struct SwatchDef { const char* name; const char* objectName; QRgb rgb; };
    const SwatchDef swatchDefs[] = {
        { "black", "defaultSwatchBlack", 0xFF000000 },
        { "white", "defaultSwatchWhite", 0xFFFFFFFF },
        { "red", "defaultSwatchRed", 0xFFE60000 },
        { "yellow", "defaultSwatchYellow", 0xFFF2C200 },
        { "green", "defaultSwatchGreen", 0xFF00A651 },
        { "blue", "defaultSwatchBlue", 0xFF0072C6 },
    };
    for (const SwatchDef& def : swatchDefs) {
        auto* button = new QPushButton(presetCard);
        button->setObjectName(QString::fromLatin1(def.objectName));
        button->setFixedSize(28, 28);
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        const QString name = QString::fromLatin1(def.name);
        m_swatches.append({ button, name, colorLabel(name), QColor(def.rgb) });
        colorRow->addWidget(button);
    }
    colorRow->addSpacing(4);
    m_colorName = makeLabel(QStringLiteral("红色"), "fieldValue");
    m_colorName->setObjectName(QStringLiteral("defaultColorName"));
    colorRow->addWidget(m_colorName);
    colorRow->addStretch();
    grid->addWidget(makeLabel(QStringLiteral("笔迹颜色"), "fieldLabel"), 5, 0);
    grid->addLayout(colorRow, 5, 1);

    // 橡皮尺寸
    auto* eraserRow = new QHBoxLayout;
    eraserRow->setSpacing(8);
    m_eraserGroup = new QButtonGroup(this);
    m_eraser32 = makeChoice(QStringLiteral("小 32px"), QStringLiteral("defaultEraser32"),
                            m_eraserGroup, presetCard);
    m_eraser64 = makeChoice(QStringLiteral("中 64px"), QStringLiteral("defaultEraser64"),
                            m_eraserGroup, presetCard);
    m_eraser128 = makeChoice(QStringLiteral("大 128px"), QStringLiteral("defaultEraser128"),
                             m_eraserGroup, presetCard);
    eraserRow->addWidget(m_eraser32);
    eraserRow->addWidget(m_eraser64);
    eraserRow->addWidget(m_eraser128);
    eraserRow->addStretch();
    grid->addWidget(makeLabel(QStringLiteral("橡皮尺寸"), "fieldLabel"), 6, 0);
    grid->addLayout(eraserRow, 6, 1);

    // 批注快捷颜色：点击批注后，在侧边栏批注按钮下方展开 3 个色块（从上至下）
    auto* quickRow = new QHBoxLayout;
    quickRow->setSpacing(8);
    m_quickGroup = new QButtonGroup(this);
    m_quickOff = makeChoice(QStringLiteral("关闭"), QStringLiteral("defaultQuickColorOff"),
                            m_quickGroup, presetCard);
    m_quickOn = makeChoice(QStringLiteral("开启"), QStringLiteral("defaultQuickColorOn"),
                           m_quickGroup, presetCard);
    quickRow->addWidget(m_quickOff);
    quickRow->addWidget(m_quickOn);
    quickRow->addStretch();
    grid->addWidget(makeLabel(QStringLiteral("快捷颜色"), "fieldLabel"), 7, 0);
    grid->addLayout(quickRow, 7, 1);

    auto* quickNote = makeLabel(
        QStringLiteral("开启后点击批注，在侧边栏批注按钮下方展开 3 个快捷色块（从上至下），点选即可换色"),
        "muted", true);
    quickNote->setObjectName(QStringLiteral("defaultQuickColorNote"));
    grid->addWidget(quickNote, 8, 1);

    m_quickSlotsBox = new QWidget(presetCard);
    m_quickSlotsBox->setObjectName(QStringLiteral("defaultQuickSlots"));
    auto* quickSlotsLayout = new QVBoxLayout(m_quickSlotsBox);
    quickSlotsLayout->setContentsMargins(0, 0, 0, 0);
    quickSlotsLayout->setSpacing(8);
    const char* slotLabels[3] = { "上", "中", "下" };
    for (int slot = 0; slot < 3; ++slot) {
        auto* slotRow = new QHBoxLayout;
        slotRow->setSpacing(8);
        auto* slotLabel = makeLabel(QString::fromUtf8(slotLabels[slot]), "muted");
        slotLabel->setMinimumWidth(18);
        slotRow->addWidget(slotLabel);
        for (const SwatchDef& def : swatchDefs) {
            auto* button = new QPushButton(m_quickSlotsBox);
            const QString name = QString::fromLatin1(def.name);
            QString cap = name;
            cap[0] = cap.at(0).toUpper();
            button->setObjectName(QStringLiteral("defaultQuickSlot%1%2")
                                      .arg(slot + 1).arg(cap));
            button->setFixedSize(28, 28);
            button->setCheckable(true);
            button->setCursor(Qt::PointingHandCursor);
            button->setToolTip(QStringLiteral("快捷颜色 %1：%2")
                                   .arg(slot + 1).arg(colorLabel(name)));
            connect(button, &QPushButton::clicked, this, [this, slot, name]() {
                while (m_preset.quickColors.size() < 3)
                    m_preset.quickColors.append(QStringLiteral("red"));
                m_preset.quickColors[slot] = name;
                commit();
            });
            m_quickSwatches.append({ button, slot, name, QColor(def.rgb) });
            slotRow->addWidget(button);
        }
        slotRow->addStretch();
        quickSlotsLayout->addLayout(slotRow);
    }
    auto* quickOrderLabel = makeLabel(QStringLiteral("快捷色顺序"), "fieldLabel");
    grid->addWidget(quickOrderLabel, 9, 0, Qt::AlignTop);
    grid->addWidget(m_quickSlotsBox, 9, 1);

    grid->setColumnStretch(1, 1);
    presetLayout->addLayout(grid);

    m_summaryLabel = makeLabel(QString(), "muted", true);
    m_summaryLabel->setObjectName(QStringLiteral("defaultSummaryLabel"));
    presetLayout->addWidget(m_summaryLabel);
    layout->addWidget(presetCard);

    // —— 底部说明 ——
    auto* hint = makeLabel(
        QStringLiteral("提示：在 ClassIsland 的「课程批注协作」中为某门课程开启独立配置后，"
                       "该课程下发的预设会覆盖这里的全局默认；「恢复出厂设置」会同时把默认笔型恢复为软笔。"),
        "muted", true);
    hint->setObjectName(QStringLiteral("defaultPresetHint"));
    layout->addWidget(hint);
    layout->addStretch();

    scroll->setWidget(content);
    root->addWidget(scroll);

    // —— 交互：每次改动立即保存 ——
    connect(m_resetButton, &QPushButton::clicked, this, [this]() {
        // 恢复出厂设置：清空 pen.ini 中的默认预设与默认笔型，并刷新为出厂参数
        PenSettingsImpl::instance()->resetToFactory();
        reload();
    });
    connect(m_collapsedExpanded, &QPushButton::clicked, this, [this]() {
        m_preset.collapsed = false;
        commit();
    });
    connect(m_collapsedCollapsed, &QPushButton::clicked, this, [this]() {
        m_preset.collapsed = true;
        commit();
    });
    connect(m_modeNone, &QPushButton::clicked, this, [this]() {
        m_preset.mode = QStringLiteral("none");
        commit();
    });
    connect(m_modePen, &QPushButton::clicked, this, [this]() {
        m_preset.mode = QStringLiteral("pen");
        commit();
    });
    connect(m_modeEraser, &QPushButton::clicked, this, [this]() {
        m_preset.mode = QStringLiteral("eraser");
        commit();
    });
    connect(m_kindSoft, &QPushButton::clicked, this, [this]() {
        m_preset.penKind = PenKind::Soft;
        PenSettingsImpl::instance()->setPenKind(PenKind::Soft);
        commit();
    });
    connect(m_kindHard, &QPushButton::clicked, this, [this]() {
        m_preset.penKind = PenKind::Hard;
        PenSettingsImpl::instance()->setPenKind(PenKind::Hard);
        commit();
    });
    connect(m_widthSlider, &QSlider::valueChanged, this, [this](int value) {
        if (m_updating)
            return;
        m_preset.penWidth = value;
        commit();
    });
    for (const Swatch& swatch : m_swatches) {
        const QColor color = swatch.color;
        connect(swatch.button, &QPushButton::clicked, this, [this, color]() {
            m_preset.penColor = color;
            commit();
        });
    }
    connect(m_eraser32, &QPushButton::clicked, this, [this]() {
        m_preset.eraserSize = 32;
        commit();
    });
    connect(m_eraser64, &QPushButton::clicked, this, [this]() {
        m_preset.eraserSize = 64;
        commit();
    });
    connect(m_eraser128, &QPushButton::clicked, this, [this]() {
        m_preset.eraserSize = 128;
        commit();
    });
    connect(m_quickOff, &QPushButton::clicked, this, [this]() {
        m_preset.quickColorEnabled = false;
        commit();
    });
    connect(m_quickOn, &QPushButton::clicked, this, [this]() {
        m_preset.quickColorEnabled = true;
        commit();
    });
}

void DefaultPresetPage::reload()
{
    m_preset = DefaultPreset::load();
    updateControls();
}

void DefaultPresetPage::showEvent(QShowEvent* event)
{
    reload();
    QWidget::showEvent(event);
}

void DefaultPresetPage::commit()
{
    if (m_updating)
        return;
    m_preset.normalize();
    m_preset.save();
    // 同步内存默认笔型，避免写盘值与 PenSettingsImpl::m_defaultKind 漂移
    // （否则后续退出/进入放映的 reset() 会恢复旧笔型并与 pen.ini 不一致）。
    PenSettingsImpl::instance()->syncDefaultPenKind(m_preset.penKind);
    updateControls();
}

void DefaultPresetPage::updateControls()
{
    m_updating = true;
    const QSignalBlocker blockWidth(m_widthSlider);

    m_collapsedExpanded->setChecked(!m_preset.collapsed);
    m_collapsedCollapsed->setChecked(m_preset.collapsed);
    m_modeNone->setChecked(m_preset.mode == QLatin1String("none"));
    m_modePen->setChecked(m_preset.mode == QLatin1String("pen"));
    m_modeEraser->setChecked(m_preset.mode == QLatin1String("eraser"));
    m_kindSoft->setChecked(m_preset.penKind == PenKind::Soft);
    m_kindHard->setChecked(m_preset.penKind == PenKind::Hard);
    m_eraser32->setChecked(m_preset.eraserSize == 32);
    m_eraser64->setChecked(m_preset.eraserSize == 64);
    m_eraser128->setChecked(m_preset.eraserSize == 128);
    m_quickOff->setChecked(!m_preset.quickColorEnabled);
    m_quickOn->setChecked(m_preset.quickColorEnabled);
    m_quickSlotsBox->setEnabled(m_preset.quickColorEnabled);

    m_widthSlider->setValue(m_preset.penWidth);
    m_widthValue->setText(QStringLiteral("%1 px").arg(m_preset.penWidth));

    const QString selectedColor = DefaultPreset::colorName(m_preset.penColor);
    for (Swatch& swatch : m_swatches) {
        const bool selected = swatch.name == selectedColor;
        swatch.button->setChecked(selected);
        if (selected)
            m_colorName->setText(swatch.label);
    }
    updateSwatchStyles();
    updateQuickSwatchStyles();

    if (m_preset.mode == QLatin1String("pen")) {
        m_modeNote->setText(QStringLiteral("进入放映后直接处于批注（画笔）状态"));
    } else if (m_preset.mode == QLatin1String("eraser")) {
        m_modeNote->setText(QStringLiteral("进入放映后直接处于橡皮状态"));
    } else {
        m_modeNote->setText(QStringLiteral("进入放映时不自动启用任何工具，仅应用侧边栏状态与笔迹参数"));
    }

    updateSummary();
    m_updating = false;
}

void DefaultPresetPage::updateSwatchStyles()
{
    const QString selectedColor = DefaultPreset::colorName(m_preset.penColor);
    for (Swatch& swatch : m_swatches) {
        const bool selected = swatch.name == selectedColor;
        swatch.button->setStyleSheet(
            QStringLiteral("QPushButton { min-width: 28px; max-width: 28px; min-height: 28px; "
                           "max-height: 28px; padding: 0; border-radius: 14px; "
                           "background-color: %1; border: 2px solid %2; }")
                .arg(swatch.color.name(),
                     selected ? QStringLiteral("#1A4B8C") : QStringLiteral("#C7CDD6")));
    }
}

void DefaultPresetPage::updateQuickSwatchStyles()
{
    const QStringList defaults = DefaultPreset::defaultQuickColors();
    for (QuickSwatch& swatch : m_quickSwatches) {
        const QString name = swatch.slot < m_preset.quickColors.size()
                                 ? m_preset.quickColors.at(swatch.slot)
                                 : defaults.at(swatch.slot);
        const bool selected = (name == swatch.name);
        swatch.button->setChecked(selected);
        swatch.button->setStyleSheet(
            QStringLiteral("QPushButton { min-width: 28px; max-width: 28px; min-height: 28px; "
                           "max-height: 28px; padding: 0; border-radius: 6px; "
                           "background-color: %1; border: 2px solid %2; }"
                           "QPushButton:disabled { background-color: #E3E6EB; "
                           "border-color: #E3E6EB; }")
                .arg(swatch.color.name(),
                     selected ? QStringLiteral("#1A4B8C") : QStringLiteral("#C7CDD6")));
    }
}

void DefaultPresetPage::updateSummary()
{
    QString summary =
        QStringLiteral("当前预设：%1 · %2 · %3 %4px · %5 · 橡皮 %6px")
            .arg(m_preset.collapsed ? QStringLiteral("收起") : QStringLiteral("展开"),
                 modeLabel(m_preset.mode),
                 kindLabel(m_preset.penKind))
            .arg(m_preset.penWidth)
            .arg(colorLabel(DefaultPreset::colorName(m_preset.penColor)))
            .arg(m_preset.eraserSize);
    if (m_preset.quickColorEnabled && m_preset.quickColors.size() >= 3) {
        summary += QStringLiteral(" · 快捷颜色 %1/%2/%3")
                       .arg(colorLabel(m_preset.quickColors.at(0)),
                            colorLabel(m_preset.quickColors.at(1)),
                            colorLabel(m_preset.quickColors.at(2)));
    }
    m_summaryLabel->setText(summary);
}

} // namespace lp
