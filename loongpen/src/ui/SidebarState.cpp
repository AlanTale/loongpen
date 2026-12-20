// ============================================================================
// SidebarState.cpp —— 双侧边栏共享状态实现
// ============================================================================

#include "ui/SidebarState.h"
#include "ink/DefaultPreset.h"
#include "common/DebugLog.h"

namespace lp {

SidebarState::SidebarState(QObject* parent)
    : QObject(parent)
{
}

void SidebarState::toggleTool(Tool tool)
{
    if (tool != Pen && tool != Eraser)
        return;
    if (m_activeTool == tool) {
        // 再点已选按钮 → 两侧同时取消激活（收箭头收面板）
        m_activeTool = NoTool;
        m_panelVisible = false;
        LP_DEBUG("UI", "侧栏状态：取消激活");
    } else {
        // 切换激活（关旧开新）；点按钮只弹箭头，不弹面板
        m_activeTool = tool;
        m_panelVisible = false;
        LP_DEBUG("UI", "侧边栏激活工具 btnId=%d", static_cast<int>(tool));
    }
    emit changed();
}

void SidebarState::togglePanel()
{
    m_panelVisible = !m_panelVisible;
    emit changed();
}

void SidebarState::closePanel()
{
    if (!m_panelVisible)
        return;
    m_panelVisible = false;
    emit changed();
}

void SidebarState::toggleCollapsed()
{
    m_collapsed = !m_collapsed;
    // 收起态只在本次放映内有效，不写入任何本地存储（重入放映回到展开）
    LP_DEBUG("UI", "侧栏状态：%s", m_collapsed ? "收起" : "展开");
    emit changed();            // 两侧同步刷新：按钮显隐/图标文案/栏高
    emit collapsedChanged();   // 栏高变化 → AppController 重排（重新居中）
}

void SidebarState::closePanelForAnnotating()
{
    // 仅在二级参数面板展开（教师刚完成颜色/粗细/档位选择）时触发；书写与擦除
    // 走同一入口。无面板时不重复动作，避免每次落笔都发信号重绘。
    // 关键：只关二级菜单，主侧边栏的收起态与栏高一律不动。
    if (!m_panelVisible)
        return;
    m_panelVisible = false;
    LP_DEBUG("UI", "教师开始批注/擦除：收起二级面板（主侧边栏保持展开）");
    emit changed();   // 两侧同步：隐藏参数面板，保留激活工具与箭头
}

void SidebarState::switchToPenAfterClear()
{
    // 清页是擦除的终点动作，随后通常继续书写：收起橡皮二级菜单并切到「批注」。
    // 这里不能复用 toggleTool(Pen)——批注已激活时它会取消选中；本方法始终
    // 落在「批注选中、面板关闭」，重复调用无副作用。
    if (m_activeTool == Pen && !m_panelVisible)
        return;
    m_activeTool = Pen;
    m_panelVisible = false;
    LP_DEBUG("UI", "清页：收起二级面板并切回批注选中态");
    emit changed();
}

void SidebarState::setBarCenterRatio(qreal ratio)
{
    // 这里不发信号：拖动方紧接着会发 SidebarWidget::interactiveGeometryChanged，
    // 由装配层统一完成"两侧摆放 + 箭头/面板重摆 + 穿透区域重算"。
    // 单独再发一条位置信号只会让同一次拖动被处理两遍。
    const qreal r = qBound(qreal(0.0), ratio, qreal(1.0));
    if (qAbs(m_barCenterRatio - r) < 1e-6)
        return;
    m_barCenterRatio = r;
}

void SidebarState::reset()
{
    const bool toolChanged = (m_activeTool != NoTool) || m_panelVisible;
    m_activeTool = NoTool;
    m_panelVisible = false;

    // 收起态与垂直位置同样只在本次放映有效：退出/重入放映一律回到
    // 初始外观（展开、居中），不做任何跨会话保存。
    const bool collapseChanged = m_collapsed;
    m_collapsed = false;
    m_barCenterRatio = 0.5;

    // 快捷选色属于会话预设：复位到出厂默认（关闭 + 红/蓝/绿）
    const QStringList defaultQuick = DefaultPreset::defaultQuickColors();
    const bool quickChanged = m_quickColorEnabled || m_quickColors != defaultQuick;
    m_quickColorEnabled = false;
    m_quickColors = defaultQuick;

    // 收起态影响按钮显隐/图标/栏高，属视觉状态：与工具态一样走 changed
    // （SidebarWidget 的 applyState 内会重算收起视觉；纯 collapsedChanged
    // 只通知 AppController 重排布局，不刷新侧栏内容）
    if (toolChanged || collapseChanged || quickChanged)
        emit changed();
    if (collapseChanged)
        emit collapsedChanged();
}

void SidebarState::applyQuickColors(bool enabled, const QStringList& colors)
{
    const QStringList defaults = DefaultPreset::defaultQuickColors();
    QStringList normalized;
    for (int i = 0; i < 3; ++i) {
        QString candidate = i < colors.size() ? colors.at(i).trimmed().toLower()
                                              : QString();
        if (!DefaultPreset::isPaletteColor(candidate))
            candidate = defaults.at(i);
        normalized.append(candidate);
    }
    if (m_quickColorEnabled == enabled && m_quickColors == normalized)
        return;
    m_quickColorEnabled = enabled;
    m_quickColors = normalized;
    LP_DEBUG("UI", "侧栏快捷颜色：enabled=%d colors=%s,%s,%s",
             m_quickColorEnabled ? 1 : 0,
             normalized.at(0).toUtf8().constData(),
             normalized.at(1).toUtf8().constData(),
             normalized.at(2).toUtf8().constData());
    emit changed();
}

void SidebarState::applyPreset(bool collapsed, Tool tool)
{
    // 仅 Pen/Eraser 合法，其他（含已有枚举外的值）一律归 NoTool
    if (tool != Pen && tool != Eraser)
        tool = NoTool;
    const bool visualChanged =
        (m_activeTool != tool) || m_panelVisible || (m_collapsed != collapsed);
    const bool collapseChanged = (m_collapsed != collapsed);
    m_activeTool = tool;
    m_panelVisible = false;   // 预设不展开二级参数面板
    m_collapsed = collapsed;
    if (!visualChanged)
        return;
    LP_DEBUG("UI", "侧栏状态：应用课程预设 tool=%d collapsed=%d",
             static_cast<int>(m_activeTool), m_collapsed ? 1 : 0);
    emit changed();            // 两侧同步刷新：按钮显隐/图标/选中态/栏高
    if (collapseChanged)
        emit collapsedChanged();   // 折叠态变化 → AppController 重排布局
}

} // namespace lp
