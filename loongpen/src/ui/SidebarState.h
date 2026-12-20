#pragma once
// ============================================================================
// SidebarState.h —— 双侧边栏共享状态（单一数据源）
//
// 左右两套侧边栏镜像同一份「激活工具 + 面板显隐 + 收起/展开」，任一侧的交互都
// 写入本对象，两侧同时据其渲染，从根本上消除"各端独立维护状态"导致的错位：
//   · 任一侧点批注/橡皮 → 两侧按钮同时高亮、同时弹出箭头；
//   · 任一侧点箭头/收起    → 两侧面板同时显隐；
//   · 任一侧点「收起/展开」 → 两侧侧边栏同时收起/展开（含箭头与面板同步显隐）；
//   · 再点已选按钮         → 两侧同时取消激活。
// AppController 据此单源状态推导全局批注模式（Pen/Eraser/None），不再由两侧
// 各自上报的 toggled 信号做"最近激活者生效"式重算。
//
// 全部状态（激活工具 / 面板显隐 / 收起展开 / 垂直位置）只在本次放映内有效，
// **不做任何本地持久化**：每次进入放映由 AppController 调用 reset()，
// 两侧一律从「无激活工具、展开、居中」的初始状态开始。
// ============================================================================

#include <QObject>
#include <QStringList>

namespace lp {

class SidebarState : public QObject {
    Q_OBJECT
public:
    // 取值与侧边栏按钮序号一致（2=批注 3=橡皮），便于直接映射
    enum Tool { NoTool = -1, Pen = 2, Eraser = 3 };

    explicit SidebarState(QObject* parent = nullptr);

    Tool activeTool() const { return m_activeTool; }
    bool panelVisible() const { return m_panelVisible; }
    bool collapsed() const { return m_collapsed; }
    // 批注快捷选色：功能开关与从上至下 3 个颜色名（六色调色板内）
    bool quickColorEnabled() const { return m_quickColorEnabled; }
    QStringList quickColors() const { return m_quickColors; }

    // 本次放映内的垂直位置：以「栏中心占客户区高度的比例」表示
    // （0=客户区顶端，1=底端，0.5=居中）。用中心而不是顶边，是为了让
    // 收起/展开切换栏高时视觉锚点不动——按顶边比例会让整条栏明显跳位。
    // 仅内存保存：退出/重入放映（reset）后回到居中。
    qreal barCenterRatio() const { return m_barCenterRatio; }
    void setBarCenterRatio(qreal ratio);

    // 点批注/橡皮：再点已选 → 取消激活；否则切换到该工具（并收起面板）
    void toggleTool(Tool tool);
    // 点箭头：仅切换面板显隐（不改变激活工具）
    void togglePanel();
    // 面板右上角收起
    void closePanel();
    // 点「收起/展开」：切换侧边栏折叠态（仅本次放映有效，不做持久化）
    void toggleCollapsed();
    // 教师开始批注或擦除（笔迹真正建立）时调用：仅收起已展开的二级参数面板，
    // 主侧边栏保持展开（激活工具与箭头均不变），再次点箭头即可重新弹出面板。
    void closePanelForAnnotating();
    // 橡皮面板【清页】后调用：收起二级菜单并切回「批注」选中态。
    // 已是批注时不取消选中（与 toggleTool 的 toggle 语义不同），保证幂等。
    void switchToPenAfterClear();
    // 退出/进入放映复位：激活工具/面板显隐/收起态/垂直位置全部回到初始
    void reset();
    // 按课程预设直接设定折叠态与激活工具（面板一律隐藏；tool 仅 Pen/Eraser
    // 合法，其余归 NoTool）。仅在 reset() 之后、UI 已构建好时调用；
    // 视觉状态有变化才发 changed，折叠态有变化才发 collapsedChanged。
    void applyPreset(bool collapsed, Tool tool);
    // 由当前会话的全局默认 / 单科预设下发快捷选色配置（仅本次放映有效）；
    // 自动补齐/校验为 3 个合法调色板颜色，有变化才发 changed。
    void applyQuickColors(bool enabled, const QStringList& colors);

signals:
    void changed();            // 激活工具或面板显隐变化（两侧据此重绘）
    void collapsedChanged();   // 收起/展开变化（栏高改变，AppController 需重排布局）

private:
    Tool m_activeTool = NoTool;
    bool m_panelVisible = false;
    bool m_collapsed = false;   // 默认展开（仅内存，不持久化）
    qreal m_barCenterRatio = 0.5;   // 栏中心占客户区高度的比例（仅内存，不持久化）
    bool m_quickColorEnabled = false;   // 快捷选色默认关闭（随预设下发，仅内存）
    QStringList m_quickColors = { QStringLiteral("red"), QStringLiteral("blue"),
                                  QStringLiteral("green") };
};

} // namespace lp
