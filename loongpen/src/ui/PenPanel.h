#pragma once
// ============================================================================
// PenPanel.h —— 画笔参数面板（独立子组件）
// 固定逻辑宽 220px，高度内容自适应；内容：笔型切换（硬笔/软笔，40×40）、
// 六色选色方块、粗细滑块（1~20）、右上角收起按钮。
// 直接读写 PenSettingsImpl 单例并连接其 changed 信号实现左右双向同步。
// ============================================================================

#include <QWidget>
#include <QVector>

class QSlider;
class QLabel;
class QPushButton;

namespace lp {

class PenPanel : public QWidget {
    Q_OBJECT
public:
    explicit PenPanel(QWidget* parent = nullptr);

    // 打开面板前先 adjustSize，由 SidebarWidget 摆位并做客户区边界校验
    QSize panelSize() const;

signals:
    // 显隐统一由 SidebarState/SidebarWidget 的单一数据源驱动：
    // 本面板只上报"用户点了收起"，由装配层完成重摆与穿透区域重算。
    void panelClosed();               // 右上角收起按钮

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void buildUi();
    void syncFromSettings();          // PenSettings 变化时刷新（左右同步）
    int colorIndex(const QColor& c) const;

    QVector<QPushButton*> m_colorBtns;   // 六色方块（checkable）
    QPushButton* m_hardBtn = nullptr;    // 硬笔（40×40，与色块同规格）
    QPushButton* m_softBtn = nullptr;    // 软笔（40×40）
    QLabel* m_hardLabel = nullptr;       // 硬笔文字
    QLabel* m_softLabel = nullptr;       // 软笔文字
    QSlider* m_widthSlider = nullptr;    // 1~20
    QLabel* m_widthValue = nullptr;      // 当前粗细数值
};

} // namespace lp
