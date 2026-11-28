#pragma once
// ============================================================================
// TutorialPage.h —— 设置窗教程页
//
// 承接托盘原「使用说明」：快速开始 4 步 + 工具栏速查 + 注意事项。
// 只读展示，正文可选中复制，不打开外链。
// ============================================================================

#include <QWidget>

namespace lp {

class TutorialPage : public QWidget {
    Q_OBJECT
public:
    explicit TutorialPage(QWidget* parent = nullptr);
};

} // namespace lp
