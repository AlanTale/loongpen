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

QScrollArea {
    border: none;
    background: transparent;
}
QScrollArea > QWidget > QWidget { background: transparent; }
)QSS");
}

} // namespace theme
} // namespace lp
