#pragma once
// ============================================================================
// DefaultPreset.h —— 全局默认批注预设（设置页「全局默认」与协作兜底共用）
//
// 进入放映时首先应用本预设；ClassIsland 为当前课程下发的独立预设随后覆盖。
// 持久化于 ~/.config/loongpen/pen.ini：[default] 分组保存除笔型外的参数，
// 笔型沿用既有 [pen] kind（与侧边栏笔型选择、设置页「重置」保持一致）。
// ============================================================================

#include "common/Contracts.h"

#include <QColor>
#include <QString>
#include <QStringList>

namespace lp {

struct DefaultPreset {
    bool collapsed = false;                    // 侧边栏初始状态：展开 / 收起
    QString mode = QStringLiteral("none");     // 初始批注模式：none | pen | eraser
    PenKind penKind = PenKind::Soft;           // 笔型：软笔 / 硬笔
    int penWidth = 5;                          // 笔迹大小 1~20（逻辑 px）
    QColor penColor = QColor(0xE6, 0x00, 0x00); // 笔迹颜色：默认红色
    int eraserSize = 64;                       // 橡皮尺寸：32 | 64 | 128

    // 批注快捷选色：默认关闭；开启后点击批注，在侧栏批注按钮下方展开
    // 从上至下 3 个快捷色块。quickColors 恒为 3 个六色调色板颜色名。
    bool quickColorEnabled = false;
    QStringList quickColors = { QStringLiteral("red"), QStringLiteral("blue"),
                                QStringLiteral("green") };

    // 把非法字段归一化为出厂默认（模式非法回退 none、宽度钳制 1~20、
    // 橡皮吸附到最近档位、颜色非法回退红色、快捷色缺位/非法逐位回退默认）
    void normalize();

    static DefaultPreset load();
    void save() const;

    // 六色调色板名称映射（black/white/red/yellow/green/blue）
    static QColor colorFromName(const QString& name);
    static QString colorName(const QColor& color);
    static bool isPaletteColor(const QString& name);
    static QStringList defaultQuickColors();
};

} // namespace lp
