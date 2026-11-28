#pragma once
// ============================================================================
// AboutPage.h —— 设置窗关于页
//
// 品牌区、版本信息、更新占位、第三方组件说明。
// ============================================================================

#include <QWidget>

namespace lp {

class AboutPage : public QWidget {
    Q_OBJECT
public:
    explicit AboutPage(QWidget* parent = nullptr);
};

} // namespace lp
