#pragma once
// ============================================================================
// ArrowBubble.h —— 凸出的磁吸贴片（独立子组件）
// 20×48（与 48px 按钮等高），与侧边栏之间留约 1px 背景缝隙：
// 四周 1px 中性浅灰描边 + 小圆角，像一块独立吸附在栏外的白色贴片。
// 内部为 chevron 展开图标（与栏内上一页/下一页同一笔触语言）。
// 点击仅控制参数面板显隐，不切换批注/橡皮模式（spec 规定）。
// ============================================================================

#include <QWidget>

namespace lp {

class ArrowBubble : public QWidget {
    Q_OBJECT
public:
    // 几何常量：SidebarWidget 摆放时直接引用，避免尺寸在两处分别写死而错位
    static constexpr int kWidth  = 20;   // 贴片宽
    static constexpr int kHeight = 48;   // 贴片高（与按钮同高，上下与按钮对齐）
    // 与侧边栏窗口的间隙：栏体描边内缩 1.5px，故窗口边贴齐时可见缝隙约 1px
    //（1x 下即一条细缝），既保留"独立贴片吸附"的观感，又不脱离按钮的对应关系
    static constexpr int kGap    = 0;
    static constexpr int kRadius = 5;    // 圆角介于按钮 8 与小圆角 4 之间，避免胶囊感

    // pointRight：true=箭头指向右侧（左侧栏用），false=指向左侧（右侧栏用）
    explicit ArrowBubble(bool pointRight, QWidget* parent = nullptr);
    void setPointRight(bool pointRight);

signals:
    void clicked();  // 触控/鼠标点击（热区 = 整个标签矩形）

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

private:
    bool m_pointRight;
};

} // namespace lp
