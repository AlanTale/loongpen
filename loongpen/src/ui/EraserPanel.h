#pragma once
// ============================================================================
// EraserPanel.h —— 橡皮参数面板（独立子组件）
// 固定逻辑宽 180px；内容：三档尺寸圆点按钮（32/64/128）、【清页】按钮、
// 右上角收起按钮。档位读写 PenSettingsImpl 单例（左右双向同步）。
// ============================================================================

#include <QWidget>
#include <QVector>

class QPushButton;

namespace lp {

class EraserPanel : public QWidget {
    Q_OBJECT
public:
    explicit EraserPanel(QWidget* parent = nullptr);
    QSize panelSize() const;

signals:
    void clearPageClicked();           // 【清页】单次点击直接清本页（无二次确认）
    // 显隐统一由 SidebarState/SidebarWidget 的单一数据源驱动：
    // 本面板只上报"用户点了收起"，由装配层完成重摆与穿透区域重算。
    void panelClosed();                // 右上角收起

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void buildUi();
    void syncFromSettings();

    QVector<QPushButton*> m_sizeBtns;  // 三档圆点按钮（checkable）
};

} // namespace lp
