#pragma once
// ============================================================================
// AboutPage.h —— 设置窗关于页
//
// 品牌区、版本信息（默认笔型切换 / 重置）、自动更新（检查 / 下载 / 安装）、
// 第三方组件说明。更新交互通过 UpdateHooks 注入，UI 只负责展示与转发点击。
// ============================================================================

#include <QWidget>

#include "ui/SettingsStatus.h"

class QLabel;
class QProgressBar;
class QPushButton;

namespace lp {

class AboutPage : public QWidget {
    Q_OBJECT
public:
    explicit AboutPage(const UpdateHooks& hooks, QWidget* parent = nullptr);

    void setUpdateView(const UpdateView& view);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void syncNotesHeight();
    // 「硬笔/软笔」切换按钮文案 = 点击后将切换到的笔型（软笔时显示"硬笔"）
    void updatePenKindButton();

    UpdateHooks m_hooks;

    QLabel* m_currentLabel = nullptr;
    QLabel* m_latestLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_notesLabel = nullptr;
    QLabel* m_lastCheckLabel = nullptr;
    QLabel* m_progressText = nullptr;
    QProgressBar* m_progress = nullptr;
    QPushButton* m_checkButton = nullptr;
    QPushButton* m_toggleButton = nullptr;
    QPushButton* m_installButton = nullptr;
    QPushButton* m_penKindButton = nullptr;
    QPushButton* m_resetButton = nullptr;
};

} // namespace lp
