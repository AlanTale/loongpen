// ============================================================================
// TutorialPage.cpp —— 教程页实现
// ============================================================================

#include "ui/TutorialPage.h"

#include "ui/Icons.h"

#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QScrollArea>
#include <QStringList>
#include <QVBoxLayout>
#include <QVector>

namespace lp {

namespace {

QLabel* makeLabel(const QString& text, const char* role)
{
    auto* label = new QLabel(text);
    label->setProperty("role", role);
    label->setWordWrap(true);
    return label;
}

QFrame* makeCard(const QString& title, const QString& objectName,
                 QWidget* parent, QVBoxLayout** outLayout)
{
    auto* card = new QFrame(parent);
    card->setObjectName(objectName);
    card->setProperty("role", "card");
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);
    layout->addWidget(makeLabel(title, "cardTitle"));
    *outLayout = layout;
    return card;
}

} // namespace

TutorialPage::TutorialPage(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("tutorialPage"));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);

    auto* scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("tutorialScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* content = new QWidget;
    content->setObjectName(QStringLiteral("tutorialContent"));
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(16);

    auto* head = new QVBoxLayout;
    head->setSpacing(4);
    head->addWidget(makeLabel(QStringLiteral("教程"), "pageTitle"));
    head->addWidget(makeLabel(QStringLiteral("使用说明与工具栏速查"), "pageSubtitle"));
    layout->addLayout(head);

    // —— 快速开始：与托盘原 usageText() 的 4 步逐字一致 ——
    QVBoxLayout* quickLayout = nullptr;
    auto* quickCard = makeCard(QStringLiteral("快速开始"),
                               QStringLiteral("tutorialQuickStart"),
                               content, &quickLayout);
    auto* quickGrid = new QGridLayout;
    quickGrid->setHorizontalSpacing(12);
    quickGrid->setVerticalSpacing(10);
    const QString steps[4] = {
        QStringLiteral("打开 WPS 并播放 PPT（进入全屏放映）"),
        QStringLiteral("屏幕左右两侧自动浮现批注工具栏"),
        QStringLiteral("点【批注】书写、【橡皮】擦除"),
        QStringLiteral("本程序随系统后台驻留，无需窗口操作"),
    };
    for (int i = 0; i < 4; ++i) {
        auto* index = new QLabel(QString::number(i + 1));
        index->setProperty("role", "stepIndex");
        index->setAlignment(Qt::AlignCenter);
        auto* text = makeLabel(steps[i], "bodyText");
        text->setObjectName(QStringLiteral("tutorialStep%1").arg(i + 1));
        text->setTextInteractionFlags(Qt::TextSelectableByMouse);
        quickGrid->addWidget(index, i, 0, Qt::AlignTop);
        quickGrid->addWidget(text, i, 1);
    }
    quickGrid->setColumnStretch(1, 1);
    quickLayout->addLayout(quickGrid);
    layout->addWidget(quickCard);

    // —— 工具栏速查 ——
    QVBoxLayout* toolbarLayout = nullptr;
    auto* toolbarCard = makeCard(QStringLiteral("工具栏速查"),
                                 QStringLiteral("tutorialToolbar"),
                                 content, &toolbarLayout);
    auto* toolbarGrid = new QGridLayout;
    toolbarGrid->setHorizontalSpacing(12);
    toolbarGrid->setVerticalSpacing(10);

    struct ToolRow {
        QIcon icon;
        QString name;
        QString description;
    };
    const QVector<ToolRow> tools = {
        {icons::prevPageIcon(20), QStringLiteral("上一页"),
         QStringLiteral("由 WPS 加载项执行官方翻页")},
        {icons::nextPageIcon(20), QStringLiteral("下一页"),
         QStringLiteral("由 WPS 加载项执行官方翻页")},
        {icons::penIcon(20), QStringLiteral("批注"),
         QStringLiteral("进入书写模式；未批注时触控穿透给 WPS")},
        {icons::eraserIcon(20), QStringLiteral("橡皮"),
         QStringLiteral("三档尺寸 32 / 64 / 128 逻辑像素")},
        {icons::exitIcon(20), QStringLiteral("退出"),
         QStringLiteral("结束放映并清空本次笔迹")},
        {icons::collapseIcon(20, true), QStringLiteral("收起 / 展开"),
         QStringLiteral("收合侧边栏，工具与笔迹保留")},
    };
    for (int i = 0; i < tools.size(); ++i) {
        auto* iconLabel = new QLabel;
        iconLabel->setPixmap(tools[i].icon.pixmap(20, 20));
        iconLabel->setFixedSize(24, 24);
        iconLabel->setAlignment(Qt::AlignCenter);
        auto* name = makeLabel(tools[i].name, "fieldValue");
        name->setWordWrap(false);
        auto* description = makeLabel(tools[i].description, "muted");
        toolbarGrid->addWidget(iconLabel, i, 0);
        toolbarGrid->addWidget(name, i, 1);
        toolbarGrid->addWidget(description, i, 2);
    }
    toolbarGrid->setColumnStretch(2, 1);
    toolbarLayout->addLayout(toolbarGrid);
    layout->addWidget(toolbarCard);

    // —— 注意事项 ——
    QVBoxLayout* notesLayout = nullptr;
    auto* notesCard = makeCard(QStringLiteral("注意事项"),
                               QStringLiteral("tutorialNotes"),
                               content, &notesLayout);
    const QStringList notes = {
        QStringLiteral("只有 WPS 加载项报告“放映中”才会浮现工具栏；加载项未安装时不会弹出。"),
        QStringLiteral("页码按物理页取值，页内动画步进不会切换批注页。"),
        QStringLiteral("退出批注即清空全部笔迹，笔迹不跨放映保留。"),
        QStringLiteral("仅支持 X11；Wayland 下窗口跟踪与翻页不可用，需 QT_QPA_PLATFORM=xcb。"),
        QStringLiteral("放映进行中不能打开设置，需先退出放映。"),
    };
    for (const QString& note : notes) {
        auto* item = makeLabel(QStringLiteral("• ") + note, "bodyText");
        item->setTextInteractionFlags(Qt::TextSelectableByMouse);
        notesLayout->addWidget(item);
    }
    layout->addWidget(notesCard);

    layout->addStretch();
    scroll->setWidget(content);
    root->addWidget(scroll);
}

} // namespace lp
