// ============================================================================
// AboutPage.cpp —— 关于页实现
// ============================================================================

#include "ui/AboutPage.h"

#include "ui/Icons.h"

#include <QCoreApplication>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSysInfo>
#include <QVBoxLayout>

namespace lp {

namespace {

QLabel* makeLabel(const QString& text, const char* role)
{
    auto* label = new QLabel(text);
    label->setProperty("role", role);
    label->setWordWrap(true);
    return label;
}

QFrame* makeCard(const QString& title, const QString& objectName, QWidget* parent)
{
    auto* card = new QFrame(parent);
    card->setObjectName(objectName);
    card->setProperty("role", "card");
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);
    layout->addWidget(makeLabel(title, "cardTitle"));
    return card;
}

} // namespace

AboutPage::AboutPage(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("aboutPage"));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);

    auto* scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("aboutScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* content = new QWidget;
    content->setObjectName(QStringLiteral("aboutContent"));
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(16);

    const QString version = QCoreApplication::applicationVersion().isEmpty()
                                ? QStringLiteral("—")
                                : QCoreApplication::applicationVersion();

    // —— 品牌区 ——
    auto* brand = new QHBoxLayout;
    brand->setSpacing(16);
    auto* icon = new QLabel;
    icon->setPixmap(icons::penIcon(64).pixmap(64, 64));
    icon->setFixedSize(64, 64);
    brand->addWidget(icon);

    auto* brandText = new QVBoxLayout;
    brandText->setSpacing(4);
    brandText->addWidget(makeLabel(QStringLiteral("loongpen"), "pageTitle"));
    auto* subtitle = makeLabel(QStringLiteral("WPS 全屏放映批注工具"), "pageSubtitle");
    subtitle->setWordWrap(false);   // 避免副标题在品牌区被挤成两行
    brandText->addWidget(subtitle);
    brand->addLayout(brandText);
    brand->addStretch();

    auto* versionBadge = new QLabel(QStringLiteral("v%1").arg(version));
    versionBadge->setProperty("role", "badge");
    versionBadge->setProperty("level", "ok");
    versionBadge->setAlignment(Qt::AlignCenter);
    brand->addWidget(versionBadge, 0, Qt::AlignTop);
    layout->addLayout(brand);

    // —— 版本信息 ——
    auto* infoCard = new QFrame;
    infoCard->setObjectName(QStringLiteral("aboutInfoCard"));
    infoCard->setProperty("role", "card");
    auto* infoLayout = new QVBoxLayout(infoCard);
    infoLayout->setContentsMargins(16, 16, 16, 16);
    infoLayout->setSpacing(12);
    infoLayout->addWidget(makeLabel(QStringLiteral("版本信息"), "cardTitle"));

    auto* infoGrid = new QGridLayout;
    infoGrid->setHorizontalSpacing(12);
    infoGrid->setVerticalSpacing(8);
    auto addRow = [&](int row, const QString& key, const QString& value,
                      const char* objectName) {
        infoGrid->addWidget(makeLabel(key, "fieldLabel"), row, 0);
        auto* valueLabel = makeLabel(value, "fieldValue");
        valueLabel->setObjectName(QString::fromLatin1(objectName));
        valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        infoGrid->addWidget(valueLabel, row, 1);
    };
    addRow(0, QStringLiteral("版本"), version, "aboutVersion");
    addRow(1, QStringLiteral("Qt 运行时"), QString::fromLatin1(qVersion()), "aboutQtVersion");
    addRow(2, QStringLiteral("系统架构"), QSysInfo::currentCpuArchitecture(), "aboutArch");
    addRow(3, QStringLiteral("界面平台"), QGuiApplication::platformName(), "aboutPlatform");
    infoGrid->setColumnStretch(1, 1);
    infoLayout->addLayout(infoGrid);
    layout->addWidget(infoCard);

    // —— 更新占位 ——
    auto* updateCard = new QFrame;
    updateCard->setObjectName(QStringLiteral("aboutUpdateCard"));
    updateCard->setProperty("role", "card");
    auto* updateLayout = new QVBoxLayout(updateCard);
    updateLayout->setContentsMargins(16, 16, 16, 16);
    updateLayout->setSpacing(12);
    updateLayout->addWidget(makeLabel(QStringLiteral("更新"), "cardTitle"));

    auto* updateRow = new QHBoxLayout;
    updateRow->setSpacing(16);
    updateRow->addWidget(makeLabel(QStringLiteral("当前版本 %1").arg(version), "fieldValue"));
    updateRow->addWidget(makeLabel(QStringLiteral("最新版本 —"), "muted"));
    updateRow->addStretch();
    auto* updateButton = new QPushButton(QStringLiteral("检查更新"));
    updateButton->setObjectName(QStringLiteral("aboutUpdateButton"));
    updateRow->addWidget(updateButton);
    updateLayout->addLayout(updateRow);

    auto* updateStatus = makeLabel(QString(), "muted");
    updateStatus->setObjectName(QStringLiteral("aboutUpdateStatus"));
    updateStatus->setVisible(false);
    updateLayout->addWidget(updateStatus);
    connect(updateButton, &QPushButton::clicked, this, [updateStatus, version]() {
        updateStatus->setText(
            QStringLiteral("更新功能开发中，当前版本 %1").arg(version));
        updateStatus->setVisible(true);
    });
    layout->addWidget(updateCard);

    // —— 第三方组件 ——
    auto* thirdParty = makeCard(QStringLiteral("第三方组件"),
                                QStringLiteral("aboutThirdPartyCard"), content);
    auto* thirdPartyLayout = static_cast<QVBoxLayout*>(thirdParty->layout());
    thirdPartyLayout->addWidget(makeLabel(QStringLiteral("Qt 6：LGPLv3"), "muted"));
    thirdPartyLayout->addWidget(
        makeLabel(QStringLiteral("图标风格参考 Lucide（ISC）"), "muted"));
    layout->addWidget(thirdParty);

    layout->addStretch();
    scroll->setWidget(content);
    root->addWidget(scroll);
}

} // namespace lp
