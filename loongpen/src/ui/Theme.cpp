// ============================================================================
// Theme.cpp —— 设置界面统一样式表
// ============================================================================

#include "ui/Theme.h"

namespace lp {
namespace theme {

QString dialogStyleSheet()
{
    return QStringLiteral(R"QSS(
QDialog { background: #FFFFFF; }

QListWidget#settingsNav {
    background: #F5F6F8;
    border: none;
    border-right: 1px solid #E3E6EB;
    outline: 0;
    padding: 12px 0;
    font-size: 14px;
}
QListWidget#settingsNav::item {
    height: 36px;
    padding-left: 16px;
    border-left: 3px solid transparent;
    color: #333333;
}
QListWidget#settingsNav::item:hover { background: #EAF1FA; }
QListWidget#settingsNav::item:selected {
    background: #EAF1FA;
    border-left: 3px solid #1A4B8C;
    color: #1A4B8C;
    font-weight: 600;
}

QStackedWidget#settingsStack { background: #FFFFFF; }

QFrame#card, QFrame[role="card"] {
    background: #FFFFFF;
    border: 1px solid #E3E6EB;
    border-radius: 10px;
}

QLabel[role="pageTitle"] { font-size: 16px; font-weight: 600; color: #333333; }
QLabel[role="pageSubtitle"] { font-size: 12px; color: #888888; }
QLabel[role="cardTitle"] { font-size: 14px; font-weight: 600; color: #333333; }
QLabel[role="fieldLabel"] { font-size: 12px; color: #666666; }
QLabel[role="fieldValue"] { font-size: 13px; color: #333333; }
QLabel[role="bodyText"] { font-size: 14px; color: #333333; }
QLabel[role="muted"] { font-size: 12px; color: #888888; }

QLabel[tone="ok"] { color: #00A651; }
QLabel[tone="warning"] { color: #A07800; }
QLabel[tone="error"] { color: #E60000; }
QLabel[tone="muted"] { color: #888888; }

QLabel#statusDot {
    border-radius: 4px;
    background: #888888;
}
QLabel#statusDot[state="playing"] { background: #00A651; }

QLabel[role="badge"] {
    font-size: 12px;
    font-weight: 600;
    padding: 2px 8px;
    border: 1px solid #E3E6EB;
    border-radius: 9px;
    background: #F5F6F8;
    color: #666666;
}
QLabel[role="badge"][level="ok"] {
    color: #006B34;
    background: #E8F7EE;
    border-color: #9BD9B4;
}
QLabel[role="badge"][level="warning"] {
    color: #8A6A00;
    background: #FFF8E1;
    border-color: #F2C200;
}
QLabel[role="badge"][level="error"] {
    color: #B3261E;
    background: #FDECEA;
    border-color: #E60000;
}

QLabel[role="stepIndex"] {
    min-width: 24px;
    max-width: 24px;
    min-height: 24px;
    max-height: 24px;
    border-radius: 12px;
    background: #EAF1FA;
    color: #1A4B8C;
    font-size: 12px;
    font-weight: 600;
}

QPushButton {
    min-height: 30px;
    padding: 0 12px;
    border: 1px solid #E3E6EB;
    border-radius: 6px;
    background: #FFFFFF;
    color: #333333;
    font-size: 14px;
}
QPushButton:hover {
    background: #EAF1FA;
    border-color: #1A4B8C;
}
QPushButton:pressed { background: #D8E5F4; }
QPushButton:disabled {
    color: #888888;
    background: #F5F6F8;
}
QPushButton:focus { border: 2px solid #1A4B8C; }

/* 选项按钮（分段选择）与滑杆：全局默认/关于等设置页共用 */
QPushButton[role="choice"] {
    min-height: 28px;
    padding: 0 12px;
    border: 1px solid #E3E6EB;
    border-radius: 6px;
    background: #FFFFFF;
    color: #333333;
    font-size: 13px;
}
QPushButton[role="choice"]:hover {
    background: #EAF1FA;
    border-color: #1A4B8C;
}
QPushButton[role="choice"]:checked {
    background: #EAF1FA;
    border: 1px solid #1A4B8C;
    color: #1A4B8C;
    font-weight: 600;
}
QPushButton[role="choice"]:disabled {
    color: #888888;
    background: #F5F6F8;
}

QSlider { min-height: 24px; }
QSlider::groove:horizontal {
    height: 4px;
    background: #E3E6EB;
    border-radius: 2px;
}
QSlider::sub-page:horizontal {
    background: #1A4B8C;
    border-radius: 2px;
}
QSlider::handle:horizontal {
    width: 16px;
    height: 16px;
    margin: -6px 0;
    border-radius: 8px;
    background: #1A4B8C;
    border: 2px solid #FFFFFF;
}

QScrollArea {
    border: none;
    background: transparent;
}
QScrollArea > QWidget > QWidget { background: transparent; }

/* 现代化滚动条：细窄圆角滑块、透明轨道、无上下箭头 */
QScrollBar:vertical {
    background: transparent;
    width: 10px;
    margin: 2px 1px;
}
QScrollBar::handle:vertical {
    background: #C7CDD6;
    min-height: 36px;
    border-radius: 4px;
}
QScrollBar::handle:vertical:hover { background: #A9B3C1; }
QScrollBar::handle:vertical:pressed { background: #8F9AA9; }
QScrollBar::add-line:vertical,
QScrollBar::sub-line:vertical {
    height: 0;
    background: transparent;
    border: none;
}
QScrollBar::add-page:vertical,
QScrollBar::sub-page:vertical { background: transparent; }

QScrollBar:horizontal {
    background: transparent;
    height: 10px;
    margin: 1px 2px;
}
QScrollBar::handle:horizontal {
    background: #C7CDD6;
    min-width: 36px;
    border-radius: 4px;
}
QScrollBar::handle:horizontal:hover { background: #A9B3C1; }
QScrollBar::handle:horizontal:pressed { background: #8F9AA9; }
QScrollBar::add-line:horizontal,
QScrollBar::sub-line:horizontal {
    width: 0;
    background: transparent;
    border: none;
}
QScrollBar::add-page:horizontal,
QScrollBar::sub-page:horizontal { background: transparent; }

/* 更新进度：细圆角轨道 + 渐变填充，百分比独立文字展示 */
QProgressBar#aboutUpdateProgress {
    background: #EDF1F7;
    border: none;
    border-radius: 5px;
    min-height: 10px;
    max-height: 10px;
}
QProgressBar#aboutUpdateProgress::chunk {
    border-radius: 5px;
    background: qlineargradient(x1:0, y1:0, x2:1, y2:0,
                                stop:0 #5AA2FF, stop:1 #2F6FE4);
}
QLabel#aboutUpdatePercent {
    color: #1A4B8C;
    font-size: 12px;
    font-weight: 600;
}
)QSS");
}

} // namespace theme
} // namespace lp
