#pragma once
// ============================================================================
// DefaultPresetPage.h —— 设置窗「全局默认」页
//
// 维护进入放映时应用的全局默认批注预设（侧边栏初始状态、初始批注模式、
// 软/硬笔、笔迹大小、六色、橡皮尺寸）与「恢复出厂设置」。参数来自 ClassIsland
// 插件原「全局默认」设置，现由 loongpen 自带设置页维护并持久化到 pen.ini。
// 页面每次改动立即保存；切换显示时从磁盘重新加载，保证与「重置」等操作同步。
// ============================================================================

#include <QWidget>
#include <QVector>

#include "ink/DefaultPreset.h"

class QButtonGroup;
class QLabel;
class QPushButton;
class QSlider;

namespace lp {

class DefaultPresetPage : public QWidget {
    Q_OBJECT
public:
    explicit DefaultPresetPage(QWidget* parent = nullptr);

    // 从 pen.ini 重新加载全局默认预设并刷新控件
    void reload();

protected:
    void showEvent(QShowEvent* event) override;

private:
    struct Swatch {
        QPushButton* button = nullptr;
        QString name;
        QString label;
        QColor color;
    };
    struct QuickSwatch {
        QPushButton* button = nullptr;
        int slot = 0;      // 0=上 1=中 2=下
        QString name;
        QColor color;
    };

    void buildUi();
    void updateControls();
    void updateSwatchStyles();
    void updateQuickSwatchStyles();
    void updateSummary();
    void commit();

    DefaultPreset m_preset;
    bool m_updating = false;

    QPushButton* m_resetButton = nullptr;
    QButtonGroup* m_collapsedGroup = nullptr;
    QButtonGroup* m_modeGroup = nullptr;
    QButtonGroup* m_kindGroup = nullptr;
    QButtonGroup* m_eraserGroup = nullptr;
    QPushButton* m_collapsedExpanded = nullptr;
    QPushButton* m_collapsedCollapsed = nullptr;
    QPushButton* m_modeNone = nullptr;
    QPushButton* m_modePen = nullptr;
    QPushButton* m_modeEraser = nullptr;
    QPushButton* m_kindSoft = nullptr;
    QPushButton* m_kindHard = nullptr;
    QPushButton* m_eraser32 = nullptr;
    QPushButton* m_eraser64 = nullptr;
    QPushButton* m_eraser128 = nullptr;
    QSlider* m_widthSlider = nullptr;
    QLabel* m_widthValue = nullptr;
    QLabel* m_modeNote = nullptr;
    QLabel* m_colorName = nullptr;
    QLabel* m_summaryLabel = nullptr;
    QVector<Swatch> m_swatches;

    // 批注快捷选色
    QButtonGroup* m_quickGroup = nullptr;
    QPushButton* m_quickOff = nullptr;
    QPushButton* m_quickOn = nullptr;
    QWidget* m_quickSlotsBox = nullptr;
    QVector<QuickSwatch> m_quickSwatches;
};

} // namespace lp
