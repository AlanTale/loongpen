// ============================================================================
// SettingsDialog.cpp —— 设置窗与主页实现
// ============================================================================

#include "ui/SettingsDialog.h"

#include "ui/AboutPage.h"
#include "ui/DefaultPresetPage.h"
#include "ui/Theme.h"
#include "ui/TutorialPage.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QSizePolicy>
#include <QStackedWidget>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

#include <utility>

namespace lp {

namespace {

QLabel* makeLabel(const QString& text, const char* role)
{
    auto* label = new QLabel(text);
    label->setProperty("role", role);
    return label;
}

void repolish(QWidget* widget)
{
    if (!widget)
        return;
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

void setTone(QLabel* label, const char* tone)
{
    if (!label)
        return;
    label->setProperty("tone", tone);
    repolish(label);
}

QString formatDuration(qint64 seconds)
{
    if (seconds < 0)
        seconds = 0;
    const qint64 days = seconds / 86400;
    seconds %= 86400;
    const qint64 hours = seconds / 3600;
    seconds %= 3600;
    const qint64 minutes = seconds / 60;
    const qint64 secs = seconds % 60;
    const QString hms = QStringLiteral("%1:%2:%3")
                            .arg(hours, 2, 10, QChar('0'))
                            .arg(minutes, 2, 10, QChar('0'))
                            .arg(secs, 2, 10, QChar('0'));
    return days > 0 ? QStringLiteral("%1天 %2").arg(days).arg(hms) : hms;
}

} // namespace

SettingsDialog::SettingsDialog(SnapshotFn snapshot, RecheckFn recheck,
                               AddonActionFn reinstall, AddonActionFn uninstall,
                               ServiceToggleFn toggleService, QuitFn quit,
                               UpdateHooks update, CollabHooks collab,
                               QWidget* parent)
    : QDialog(parent),
      m_snapshot(std::move(snapshot)),
      m_recheck(std::move(recheck)),
      m_reinstall(std::move(reinstall)),
      m_uninstall(std::move(uninstall)),
      m_toggleService(std::move(toggleService)),
      m_quit(std::move(quit)),
      m_update(std::move(update)),
      m_collab(std::move(collab))
{
    setWindowTitle(QStringLiteral("loongpen 设置"));
    setWindowModality(Qt::NonModal);
    setSizeGripEnabled(true);
    resize(760, 540);
    setMinimumSize(680, 480);
    setStyleSheet(theme::dialogStyleSheet());

    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    m_nav = new QListWidget(this);
    m_nav->setObjectName(QStringLiteral("settingsNav"));
    m_nav->setFixedWidth(168);
    m_nav->setFrameShape(QFrame::NoFrame);
    m_nav->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_nav->addItem(QStringLiteral("主页"));
    m_nav->addItem(QStringLiteral("全局默认"));
    m_nav->addItem(QStringLiteral("教程"));
    m_nav->addItem(QStringLiteral("关于"));

    m_stack = new QStackedWidget(this);
    m_stack->setObjectName(QStringLiteral("settingsStack"));
    m_stack->addWidget(buildHomePage());
    m_stack->addWidget(new DefaultPresetPage(m_stack));
    m_stack->addWidget(new TutorialPage(m_stack));
    m_aboutPage = new AboutPage(m_update, m_stack);
    m_stack->addWidget(m_aboutPage);

    root->addWidget(m_nav);
    root->addWidget(m_stack, 1);

    connect(m_nav, &QListWidget::currentRowChanged,
            m_stack, &QStackedWidget::setCurrentIndex);
    m_nav->setCurrentRow(0);

    m_refreshTimer = new QTimer(this);
    m_refreshTimer->setInterval(1000);
    connect(m_refreshTimer, &QTimer::timeout, this, &SettingsDialog::refreshNow);

    if (m_recheckButton) {
        connect(m_recheckButton, &QPushButton::clicked,
                this, &SettingsDialog::handleRecheck);
    }
    if (m_reinstallButton) {
        connect(m_reinstallButton, &QPushButton::clicked, this, [this]() {
            handleAddonAction(m_reinstallButton, QStringLiteral("重新安装中…"),
                              m_reinstall);
        });
    }
    if (m_uninstallButton) {
        connect(m_uninstallButton, &QPushButton::clicked, this, [this]() {
            handleAddonAction(m_uninstallButton, QStringLiteral("卸载中…"),
                              m_uninstall);
        });
    }
    if (m_serviceButton) {
        connect(m_serviceButton, &QPushButton::clicked, this, [this]() {
            if (!m_toggleService)
                return;
            const bool enabled = m_toggleService();
            m_serviceButton->setText(enabled ? QStringLiteral("关闭服务")
                                             : QStringLiteral("开启服务"));
        });
    }
    if (m_quitButton) {
        connect(m_quitButton, &QPushButton::clicked, this, [this]() {
            if (m_quit)
                m_quit();
        });
    }
    if (m_collabChooseDirButton) {
        connect(m_collabChooseDirButton, &QPushButton::clicked, this,
                &SettingsDialog::handleCollabChooseDir);
    }
    if (m_collabRecheckButton) {
        connect(m_collabRecheckButton, &QPushButton::clicked, this, [this]() {
            handleCollabAction(m_collabRecheckButton, QStringLiteral("检测中…"),
                               m_collab.recheck);
        });
    }
    if (m_collabReinstallButton) {
        connect(m_collabReinstallButton, &QPushButton::clicked, this, [this]() {
            handleCollabAction(m_collabReinstallButton, QStringLiteral("重新安装中…"),
                               m_collab.reinstall);
        });
    }
    if (m_collabUninstallButton) {
        connect(m_collabUninstallButton, &QPushButton::clicked, this, [this]() {
            handleCollabAction(m_collabUninstallButton, QStringLiteral("卸载中…"),
                               m_collab.uninstall);
        });
    }
}

QWidget* SettingsDialog::buildHomePage()
{
    auto* page = new QWidget(m_stack);
    page->setObjectName(QStringLiteral("homePage"));

    auto* pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 0, 0);

    // 最小窗口下加载项详情可能升高，主页也放进滚动区，避免文字被裁切
    auto* scroll = new QScrollArea(page);
    scroll->setObjectName(QStringLiteral("homeScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* content = new QWidget;
    content->setObjectName(QStringLiteral("homeContent"));
    auto* root = new QVBoxLayout(content);
    root->setContentsMargins(24, 24, 24, 24);
    root->setSpacing(16);

    auto* head = new QVBoxLayout;
    head->setSpacing(4);
    head->addWidget(makeLabel(QStringLiteral("主页"), "pageTitle"));
    head->addWidget(makeLabel(QStringLiteral("运行状态、WPS 加载项与 ClassIsland 协作"), "pageSubtitle"));
    root->addLayout(head);

    // —— 卡片 A：运行状态 ——
    auto* runCard = new QFrame(page);
    runCard->setObjectName(QStringLiteral("card"));
    auto* runLayout = new QVBoxLayout(runCard);
    runLayout->setContentsMargins(16, 16, 16, 16);
    runLayout->setSpacing(12);

    auto* runHead = new QHBoxLayout;
    runHead->setSpacing(8);
    m_stateDot = new QLabel(runCard);
    m_stateDot->setObjectName(QStringLiteral("statusDot"));
    m_stateDot->setFixedSize(8, 8);
    m_stateDot->setProperty("state", "idle");
    m_stateText = makeLabel(QStringLiteral("待机中"), "cardTitle");
    m_stateText->setObjectName(QStringLiteral("slideStateLabel"));
    m_pageLabel = makeLabel(QStringLiteral("—"), "muted");
    m_pageLabel->setObjectName(QStringLiteral("pageLabel"));
    m_pageLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    runHead->addWidget(m_stateDot);
    runHead->addWidget(m_stateText);
    runHead->addStretch();
    runHead->addWidget(m_pageLabel);
    runLayout->addLayout(runHead);

    auto* runGrid = new QGridLayout;
    runGrid->setHorizontalSpacing(12);
    runGrid->setVerticalSpacing(8);
    auto addRow = [&](int row, const QString& key, QLabel*& value,
                      const char* objectName) {
        value = makeLabel(QStringLiteral("—"), "fieldValue");
        value->setObjectName(QString::fromLatin1(objectName));
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        runGrid->addWidget(makeLabel(key, "fieldLabel"), row, 0);
        runGrid->addWidget(value, row, 1);
    };
    addRow(0, QStringLiteral("运行时长"), m_uptimeLabel, "uptimeLabel");
    addRow(1, QStringLiteral("平台"), m_platformLabel, "platformLabel");
    addRow(2, QStringLiteral("版本"), m_versionLabel, "versionLabel");
    runGrid->setColumnStretch(1, 1);
    runLayout->addLayout(runGrid);

    // 服务开关与退出：与「重新检测」同一样式，右下角排列
    auto* runActions = new QHBoxLayout;
    runActions->addStretch();
    m_serviceButton = new QPushButton(QStringLiteral("关闭服务"), runCard);
    m_serviceButton->setObjectName(QStringLiteral("serviceButton"));
    runActions->addWidget(m_serviceButton);
    m_quitButton = new QPushButton(QStringLiteral("退出应用"), runCard);
    m_quitButton->setObjectName(QStringLiteral("quitButton"));
    runActions->addWidget(m_quitButton);
    runLayout->addLayout(runActions);

    root->addWidget(runCard);

    // —— 卡片 B：WPS 加载项 ——
    auto* addonCard = new QFrame(page);
    addonCard->setObjectName(QStringLiteral("card"));
    auto* addonLayout = new QVBoxLayout(addonCard);
    addonLayout->setContentsMargins(16, 16, 16, 16);
    addonLayout->setSpacing(12);

    auto* addonHead = new QHBoxLayout;
    addonHead->setSpacing(8);
    addonHead->addWidget(makeLabel(QStringLiteral("WPS 加载项"), "cardTitle"));
    addonHead->addStretch();
    m_addonBadge = new QLabel(QStringLiteral("检测中"));
    m_addonBadge->setObjectName(QStringLiteral("addonBadge"));
    m_addonBadge->setProperty("role", "badge");
    m_addonBadge->setProperty("level", "warning");
    m_addonBadge->setAlignment(Qt::AlignCenter);
    m_addonBadge->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    addonHead->addWidget(m_addonBadge);
    addonLayout->addLayout(addonHead);

    auto* addonGrid = new QGridLayout;
    addonGrid->setHorizontalSpacing(12);
    addonGrid->setVerticalSpacing(8);
    auto addAddonRow = [&](int row, const QString& key, QLabel*& value,
                           const char* objectName) {
        value = makeLabel(QStringLiteral("—"), "fieldValue");
        value->setObjectName(QString::fromLatin1(objectName));
        addonGrid->addWidget(makeLabel(key, "fieldLabel"), row, 0);
        addonGrid->addWidget(value, row, 1);
    };
    addAddonRow(0, QStringLiteral("连接状态"), m_bridgeStateLabel, "bridgeStateLabel");
    addAddonRow(1, QStringLiteral("命令通道"), m_commandChannelLabel, "commandChannelLabel");
    addAddonRow(2, QStringLiteral("页码来源"), m_pageSourceLabel, "pageSourceLabel");
    addAddonRow(3, QStringLiteral("桥端口"), m_bridgePortLabel, "bridgePortLabel");
    addonGrid->setColumnStretch(1, 1);
    addonLayout->addLayout(addonGrid);

    m_addonDetail = makeLabel(QString(), "muted");
    m_addonDetail->setObjectName(QStringLiteral("addonDetail"));
    m_addonDetail->setWordWrap(true);
    m_addonDetail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_addonDetail->setVisible(false);
    addonLayout->addWidget(m_addonDetail);

    auto* actions = new QHBoxLayout;
    actions->addStretch();
    m_reinstallButton = new QPushButton(QStringLiteral("重新安装 WPS 加载项"), addonCard);
    m_reinstallButton->setObjectName(QStringLiteral("reinstallButton"));
    actions->addWidget(m_reinstallButton);
    m_uninstallButton = new QPushButton(QStringLiteral("卸载 WPS 加载项"), addonCard);
    m_uninstallButton->setObjectName(QStringLiteral("uninstallButton"));
    actions->addWidget(m_uninstallButton);
    m_recheckButton = new QPushButton(QStringLiteral("重新检测"), addonCard);
    m_recheckButton->setObjectName(QStringLiteral("recheckButton"));
    actions->addWidget(m_recheckButton);
    addonLayout->addLayout(actions);
    root->addWidget(addonCard);

    // —— 卡片 C：ClassIsland 协作 ——
    auto* collabCard = new QFrame(page);
    collabCard->setObjectName(QStringLiteral("card"));
    auto* collabLayout = new QVBoxLayout(collabCard);
    collabLayout->setContentsMargins(16, 16, 16, 16);
    collabLayout->setSpacing(12);

    auto* collabHead = new QHBoxLayout;
    collabHead->setSpacing(8);
    collabHead->addWidget(makeLabel(QStringLiteral("ClassIsland 协作"), "cardTitle"));
    collabHead->addStretch();
    m_collabBadge = new QLabel(QStringLiteral("检测中"));
    m_collabBadge->setObjectName(QStringLiteral("collabBadge"));
    m_collabBadge->setProperty("role", "badge");
    m_collabBadge->setProperty("level", "warning");
    m_collabBadge->setAlignment(Qt::AlignCenter);
    m_collabBadge->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    collabHead->addWidget(m_collabBadge);
    collabLayout->addLayout(collabHead);

    auto* collabGrid = new QGridLayout;
    collabGrid->setHorizontalSpacing(12);
    collabGrid->setVerticalSpacing(8);
    auto addCollabRow = [&](int row, const QString& key, QLabel*& value,
                            const char* objectName) {
        value = makeLabel(QStringLiteral("—"), "fieldValue");
        value->setObjectName(QString::fromLatin1(objectName));
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        collabGrid->addWidget(makeLabel(key, "fieldLabel"), row, 0);
        collabGrid->addWidget(value, row, 1);
    };
    addCollabRow(0, QStringLiteral("版本"), m_collabVersionLabel, "collabVersionLabel");
    addCollabRow(1, QStringLiteral("目标路径"), m_collabTargetLabel, "collabTargetLabel");
    collabGrid->setColumnStretch(1, 1);
    collabLayout->addLayout(collabGrid);

    m_collabDetail = makeLabel(QString(), "muted");
    m_collabDetail->setObjectName(QStringLiteral("collabDetail"));
    m_collabDetail->setWordWrap(true);
    m_collabDetail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_collabDetail->setVisible(false);
    collabLayout->addWidget(m_collabDetail);

    auto* collabActions = new QHBoxLayout;
    m_collabChooseDirButton = new QPushButton(QStringLiteral("选择目录…"), collabCard);
    m_collabChooseDirButton->setObjectName(QStringLiteral("collabChooseDirButton"));
    collabActions->addWidget(m_collabChooseDirButton);
    collabActions->addStretch();
    m_collabReinstallButton = new QPushButton(QStringLiteral("重新安装插件"), collabCard);
    m_collabReinstallButton->setObjectName(QStringLiteral("collabReinstallButton"));
    collabActions->addWidget(m_collabReinstallButton);
    m_collabUninstallButton = new QPushButton(QStringLiteral("卸载插件"), collabCard);
    m_collabUninstallButton->setObjectName(QStringLiteral("collabUninstallButton"));
    collabActions->addWidget(m_collabUninstallButton);
    m_collabRecheckButton = new QPushButton(QStringLiteral("自动检测"), collabCard);
    m_collabRecheckButton->setObjectName(QStringLiteral("collabRecheckButton"));
    collabActions->addWidget(m_collabRecheckButton);
    collabLayout->addLayout(collabActions);
    root->addWidget(collabCard);

    root->addStretch();
    scroll->setWidget(content);
    pageLayout->addWidget(scroll);
    return page;
}

void SettingsDialog::refreshNow()
{
    if (m_snapshot)
        applyStatus(m_snapshot());
    if (m_aboutPage && m_update.status)
        m_aboutPage->setUpdateView(m_update.status());
}

void SettingsDialog::applyStatus(const SettingsStatus& status)
{
    const bool playing = status.slideshowActive;
    m_stateText->setText(playing ? QStringLiteral("放映中") : QStringLiteral("待机中"));
    m_stateDot->setProperty("state", playing ? "playing" : "idle");
    repolish(m_stateDot);

    m_uptimeLabel->setText(formatDuration(status.uptimeSec));

    if (status.wayland) {
        m_platformLabel->setText(QStringLiteral("Wayland（受限）"));
    } else if (status.platformName.compare(QStringLiteral("xcb"), Qt::CaseInsensitive) == 0) {
        m_platformLabel->setText(QStringLiteral("X11（xcb）"));
    } else {
        m_platformLabel->setText(status.platformName.isEmpty()
                                     ? QStringLiteral("—")
                                     : status.platformName);
    }

    m_versionLabel->setText(status.version.isEmpty() ? QStringLiteral("—")
                                                    : status.version);

    // 按钮文本表示"点击后将执行的动作"：服务关闭时显示「开启服务」
    if (m_serviceButton) {
        m_serviceButton->setText(status.serviceEnabled
                                     ? QStringLiteral("关闭服务")
                                     : QStringLiteral("开启服务"));
    }

    if (status.page > 0 && status.totalPages > 0) {
        m_pageLabel->setText(QStringLiteral("%1 / %2")
                                 .arg(status.page)
                                 .arg(status.totalPages));
    } else if (status.page > 0) {
        m_pageLabel->setText(QString::number(status.page));
    } else {
        m_pageLabel->setText(QStringLiteral("—"));
    }

    updateAddonCard(status.addon);
    updateCollabCard(status.collab);

    m_bridgeStateLabel->setText(status.bridgeOnline ? QStringLiteral("在线")
                                                    : QStringLiteral("离线"));
    setTone(m_bridgeStateLabel, status.bridgeOnline ? "ok" : "muted");

    m_commandChannelLabel->setText(status.commandChannelSeen
                                       ? QStringLiteral("可用")
                                       : QStringLiteral("不可用"));
    setTone(m_commandChannelLabel, status.commandChannelSeen ? "ok" : "muted");

    const QString source = status.pageSource.isEmpty()
                               ? QStringLiteral("—")
                               : status.pageSource;
    m_pageSourceLabel->setText(source);
    setTone(m_pageSourceLabel,
            (status.pageSource.isEmpty() || status.pageSource == QStringLiteral("无"))
                ? "warning"
                : "ok");

    m_bridgePortLabel->setText(status.bridgePort == 0
                                   ? QStringLiteral("—")
                                   : QString::number(status.bridgePort));
}

void SettingsDialog::updateAddonCard(const AddonStatusView& view)
{
    m_addonBadge->setText(view.badge.isEmpty() ? QStringLiteral("检测中")
                                               : view.badge);
    const char* level = "warning";
    if (view.level == AddonStatusView::Level::Ok)
        level = "ok";
    else if (view.level == AddonStatusView::Level::Error)
        level = "error";
    m_addonBadge->setProperty("level", level);
    repolish(m_addonBadge);

    m_addonDetail->setText(view.detail);
    m_addonDetail->setVisible(!view.detail.isEmpty());
}

void SettingsDialog::updateCollabCard(const CollabInstallView& view)
{
    if (!m_collabBadge)
        return;
    m_collabBadge->setText(view.badge.isEmpty() ? QStringLiteral("检测中")
                                                : view.badge);
    const char* level = "warning";
    if (view.level == AddonStatusView::Level::Ok)
        level = "ok";
    else if (view.level == AddonStatusView::Level::Error)
        level = "error";
    m_collabBadge->setProperty("level", level);
    repolish(m_collabBadge);

    if (m_collabVersionLabel) {
        m_collabVersionLabel->setText(view.version.isEmpty() ? QStringLiteral("—")
                                                             : view.version);
    }
    if (m_collabTargetLabel) {
        m_collabTargetLabel->setText(view.targetPath.isEmpty()
                                         ? QStringLiteral("—")
                                         : view.targetPath);
    }
    if (m_collabDetail) {
        QString detail = view.detail;
        if (view.restartNeeded && !detail.contains(QStringLiteral("重启 ClassIsland"))) {
            if (!detail.isEmpty())
                detail += QStringLiteral("；");
            detail += QStringLiteral("检测到 ClassIsland 正在运行，重启 ClassIsland 后生效");
        }
        m_collabDetail->setText(detail);
        m_collabDetail->setProperty(
            "tone", view.level == AddonStatusView::Level::Error ? "error" : "muted");
        repolish(m_collabDetail);
        m_collabDetail->setVisible(!detail.isEmpty());
    }
}

void SettingsDialog::handleCollabAction(QPushButton* button,
                                        const QString& runningText,
                                        const std::function<CollabInstallView()>& action)
{
    if (!button || !action)
        return;

    const QString normalText = button->text();
    button->setEnabled(false);
    button->setText(runningText);
    button->repaint();

    updateCollabCard(action());

    button->setText(normalText);
    button->setEnabled(true);
}

void SettingsDialog::handleCollabChooseDir()
{
    if (!m_collab.setDataDir || !m_collabChooseDirButton)
        return;

    // 起始目录优先用已探测到的 ClassIsland 数据目录（而非插件目标子目录），
    // 未探测到时回退到用户家目录。
    QString startDir = lp::detectClassIslandDataDir();
    if (startDir.isEmpty() || !QFileInfo(startDir).isDir())
        startDir = QDir::homePath();
    const QString dir = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择 ClassIsland 数据目录"), startDir,
        QFileDialog::ShowDirsOnly);
    if (dir.isEmpty())
        return;

    const QString normalText = m_collabChooseDirButton->text();
    m_collabChooseDirButton->setEnabled(false);
    m_collabChooseDirButton->setText(QStringLiteral("检测中…"));
    m_collabChooseDirButton->repaint();

    updateCollabCard(m_collab.setDataDir(dir));

    m_collabChooseDirButton->setText(normalText);
    m_collabChooseDirButton->setEnabled(true);
}

void SettingsDialog::handleRecheck()
{
    if (!m_recheck || !m_recheckButton)
        return;

    m_recheckButton->setEnabled(false);
    m_recheckButton->setText(QStringLiteral("检测中…"));
    m_recheckButton->repaint();

    const AddonStatusView view = m_recheck();
    updateAddonCard(view);

    m_recheckButton->setText(QStringLiteral("重新检测"));
    m_recheckButton->setEnabled(true);
}

void SettingsDialog::handleAddonAction(QPushButton* button,
                                       const QString& runningText,
                                       const AddonActionFn& action)
{
    if (!button || !action)
        return;

    const QString normalText = button->text();
    button->setEnabled(false);
    button->setText(runningText);
    button->repaint();

    updateAddonCard(action());

    button->setText(normalText);
    button->setEnabled(true);
}

void SettingsDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    if (m_nav)
        m_nav->setCurrentRow(0);
    refreshNow();
    if (m_refreshTimer)
        m_refreshTimer->start();
}

void SettingsDialog::hideEvent(QHideEvent* event)
{
    if (m_refreshTimer)
        m_refreshTimer->stop();
    QDialog::hideEvent(event);
}

} // namespace lp
