// ============================================================================
// AboutPage.cpp —— 关于页实现
// ============================================================================

#include "ui/AboutPage.h"

#include "ink/PenSettingsImpl.h"

#include <QCoreApplication>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSizePolicy>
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

AboutPage::AboutPage(const UpdateHooks& hooks, QWidget* parent)
    : QWidget(parent),
      m_hooks(hooks)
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
    // 品牌图标：与菜单/启动器同一张位图（内嵌资源，见 src/CMakeLists.txt）
    icon->setPixmap(QIcon(QStringLiteral(":/icons/loongpen.png")).pixmap(64, 64));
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
    // 标题行右侧：「硬笔/软笔」切换 + 「重置」（重置与下方按钮右对齐）
    auto* infoHead = new QHBoxLayout;
    infoHead->setSpacing(8);
    infoHead->addWidget(makeLabel(QStringLiteral("版本信息"), "cardTitle"));
    infoHead->addStretch();
    m_penKindButton = new QPushButton;
    m_penKindButton->setObjectName(QStringLiteral("aboutPenKindButton"));
    m_penKindButton->setToolTip(QStringLiteral("切换放映时默认批注笔型（立即生效并记住）"));
    infoHead->addWidget(m_penKindButton);
    m_resetButton = new QPushButton(QStringLiteral("重置"));
    m_resetButton->setObjectName(QStringLiteral("aboutResetButton"));
    infoHead->addWidget(m_resetButton);
    infoLayout->addLayout(infoHead);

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

    // —— 自动更新 ——
    auto* updateCard = new QFrame;
    updateCard->setObjectName(QStringLiteral("aboutUpdateCard"));
    updateCard->setProperty("role", "card");
    auto* updateLayout = new QVBoxLayout(updateCard);
    updateLayout->setContentsMargins(16, 16, 16, 16);
    updateLayout->setSpacing(12);
    updateLayout->addWidget(makeLabel(QStringLiteral("更新"), "cardTitle"));

    auto* updateRow = new QHBoxLayout;
    updateRow->setSpacing(16);
    m_currentLabel = makeLabel(QStringLiteral("当前版本 %1").arg(version), "fieldValue");
    m_currentLabel->setObjectName(QStringLiteral("aboutUpdateCurrent"));
    m_latestLabel = makeLabel(QStringLiteral("最新版本 —"), "muted");
    m_latestLabel->setObjectName(QStringLiteral("aboutUpdateLatest"));
    updateRow->addWidget(m_currentLabel);
    updateRow->addWidget(m_latestLabel);
    updateRow->addStretch();
    m_checkButton = new QPushButton(QStringLiteral("检查更新"));
    m_checkButton->setObjectName(QStringLiteral("aboutUpdateButton"));
    updateRow->addWidget(m_checkButton);
    m_toggleButton = new QPushButton(QStringLiteral("关闭自动更新"));
    m_toggleButton->setObjectName(QStringLiteral("aboutUpdateToggle"));
    updateRow->addWidget(m_toggleButton);
    updateLayout->addLayout(updateRow);

    m_statusLabel = makeLabel(QString(), "muted");
    m_statusLabel->setObjectName(QStringLiteral("aboutUpdateStatus"));
    m_statusLabel->setVisible(false);
    updateLayout->addWidget(m_statusLabel);

    m_notesLabel = makeLabel(QString(), "muted");
    m_notesLabel->setObjectName(QStringLiteral("aboutUpdateNotes"));
    m_notesLabel->setVisible(false);
    updateLayout->addWidget(m_notesLabel);

    m_lastCheckLabel = makeLabel(QString(), "muted");
    m_lastCheckLabel->setObjectName(QStringLiteral("aboutUpdateLastCheck"));
    m_lastCheckLabel->setVisible(false);
    updateLayout->addWidget(m_lastCheckLabel);

    auto* installRow = new QHBoxLayout;
    installRow->setSpacing(10);
    m_progress = new QProgressBar(updateCard);
    m_progress->setObjectName(QStringLiteral("aboutUpdateProgress"));
    m_progress->setRange(0, 100);
    m_progress->setTextVisible(false);   // 百分比用独立文字展示，避免压在色块上
    m_progress->setVisible(false);
    installRow->addWidget(m_progress, 1);
    m_progressText = makeLabel(QString(), "muted");
    m_progressText->setObjectName(QStringLiteral("aboutUpdatePercent"));
    m_progressText->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_progressText->setFixedWidth(40);
    m_progressText->setVisible(false);
    installRow->addWidget(m_progressText);
    m_installButton = new QPushButton(QStringLiteral("立即更新"));
    m_installButton->setObjectName(QStringLiteral("aboutUpdateInstall"));
    // 尺寸跟随文字（与上方「检查更新」一致），右对齐且不因进度条隐藏而拉伸
    m_installButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_installButton->setVisible(false);
    installRow->addWidget(m_installButton, 0, Qt::AlignRight);
    updateLayout->addLayout(installRow);

    connect(m_checkButton, &QPushButton::clicked, this, [this]() {
        if (m_hooks.check)
            m_hooks.check();
    });
    connect(m_installButton, &QPushButton::clicked, this, [this]() {
        if (m_hooks.install)
            m_hooks.install();
    });
    connect(m_toggleButton, &QPushButton::clicked, this, [this]() {
        if (m_hooks.toggleEnabled)
            m_hooks.toggleEnabled();
    });
    // 默认笔型切换：点击即在硬笔/软笔之间切换，写入 pen.ini 立即生效并持久化
    connect(m_penKindButton, &QPushButton::clicked, this, [this]() {
        auto* settings = PenSettingsImpl::instance();
        settings->setPenKind(settings->penKind() == PenKind::Hard ? PenKind::Soft
                                                                  : PenKind::Hard);
        updatePenKindButton();
    });
    // 放映中从画笔面板改笔型时，本页按钮文案保持同步
    connect(PenSettingsImpl::instance(), &PenSettingsImpl::penKindChanged, this,
            [this](PenKind) { updatePenKindButton(); });
    updatePenKindButton();

    connect(m_resetButton, &QPushButton::clicked, this, [this]() {
        if (!m_hooks.reset)
            return;

        QMessageBox box(this);
        box.setIcon(QMessageBox::Question);
        box.setWindowTitle(QStringLiteral("重置"));
        box.setText(QStringLiteral("将软件恢复到初始状态？"));
        box.setInformativeText(QStringLiteral(
            "将清除自动更新设置与已下载的更新包，重新安装 WPS 加载项，"
            "并把服务开关恢复为开启。"));
        QPushButton* confirm =
            box.addButton(QStringLiteral("重置"), QMessageBox::AcceptRole);
        QPushButton* cancel =
            box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
        box.setDefaultButton(cancel);   // 破坏性操作默认落在「取消」
        box.exec();
        if (box.clickedButton() != confirm)
            return;

        m_hooks.reset();
        // 立即用最新状态刷新本页，不必等设置窗的 1s 轮询
        if (m_hooks.status)
            setUpdateView(m_hooks.status());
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

// 按钮显示"点击后将切换到的笔型"：当前软笔时显示「硬笔」，当前硬笔时显示「软笔」
void AboutPage::updatePenKindButton()
{
    if (!m_penKindButton)
        return;
    const PenKind kind = PenSettingsImpl::instance()->penKind();
    m_penKindButton->setText(kind == PenKind::Hard ? QStringLiteral("软笔")
                                                   : QStringLiteral("硬笔"));
}

void AboutPage::setUpdateView(const UpdateView& view)
{
    const QString current = view.currentVersion.isEmpty()
                                ? QCoreApplication::applicationVersion()
                                : view.currentVersion;
    m_currentLabel->setText(QStringLiteral("当前版本 %1").arg(
        current.isEmpty() ? QStringLiteral("—") : current));

    m_latestLabel->setText(view.latestVersion.isEmpty()
                               ? QStringLiteral("最新版本 —")
                               : QStringLiteral("最新版本 %1").arg(view.latestVersion));

    QString status = view.stateText;
    if (!view.detail.isEmpty())
        status = status.isEmpty() ? view.detail
                                  : status + QStringLiteral("\n") + view.detail;
    m_statusLabel->setText(status);
    m_statusLabel->setVisible(!status.isEmpty());

    m_notesLabel->setText(view.notes);
    m_notesLabel->setVisible(!view.notes.isEmpty());
    syncNotesHeight();

    m_lastCheckLabel->setText(view.lastCheck.isEmpty()
                                  ? QString()
                                  : QStringLiteral("最近检查：%1").arg(view.lastCheck));
    m_lastCheckLabel->setVisible(!view.lastCheck.isEmpty());

    if (view.progress >= 0) {
        const int value = qBound(0, view.progress, 100);
        m_progress->setValue(value);
        m_progress->setVisible(true);
        m_progressText->setText(QStringLiteral("%1%").arg(value));
        m_progressText->setVisible(true);
    } else {
        m_progress->setVisible(false);
        m_progressText->setVisible(false);
    }

    m_checkButton->setEnabled(view.enabled && !view.busy && view.canCheck);
    m_toggleButton->setText(view.enabled ? QStringLiteral("关闭自动更新")
                                         : QStringLiteral("开启自动更新"));
    m_toggleButton->setEnabled(!view.busy);
    m_installButton->setText(view.actionText.isEmpty() ? QStringLiteral("立即更新")
                                                       : view.actionText);
    m_installButton->setVisible(view.enabled && view.canInstall);
    m_installButton->setEnabled(view.enabled && view.canInstall && !view.busy);
    if (m_resetButton)
        m_resetButton->setEnabled(!view.busy);
}

// QLabel 开启 wordWrap 后自动高度常算少，末尾行会被裁掉；
// 按当前宽度用 QFontMetrics 精确计算换行高度并写入最小高度。
void AboutPage::syncNotesHeight()
{
    if (!m_notesLabel)
        return;
    if (m_notesLabel->text().isEmpty()) {
        m_notesLabel->setMinimumHeight(0);
        return;
    }
    const int width = m_notesLabel->width();
    if (width <= 0)
        return;   // 尚未完成首次排版，等 resizeEvent 再算
    const QFontMetrics fm(m_notesLabel->font());
    const QRect bound = fm.boundingRect(QRect(0, 0, width, QWIDGETSIZE_MAX),
                                        Qt::TextWordWrap | Qt::AlignLeft,
                                        m_notesLabel->text());
    m_notesLabel->setMinimumHeight(bound.height() + 2);
}

void AboutPage::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    syncNotesHeight();
}

} // namespace lp
