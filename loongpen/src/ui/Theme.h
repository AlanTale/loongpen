#pragma once
// ============================================================================
// Theme.h —— 设置界面统一视觉常量与 QSS
//
// 颜色/字号/间距与设计文档一致，集中在此处，避免各页面各写一套内联样式。
// 主色沿用侧边栏/参数面板的 #1A4B8C。
// ============================================================================

#include <QString>

namespace lp {
namespace theme {

inline constexpr const char* kPrimary = "#1A4B8C";
inline constexpr const char* kPrimarySoft = "#EAF1FA";
inline constexpr const char* kPrimaryPressed = "#D8E5F4";
inline constexpr const char* kText = "#333333";
inline constexpr const char* kTextMuted = "#666666";
inline constexpr const char* kTextFaint = "#888888";
inline constexpr const char* kSurface = "#FFFFFF";
inline constexpr const char* kSurfaceMuted = "#F5F6F8";
inline constexpr const char* kBorder = "#E3E6EB";
inline constexpr const char* kSuccess = "#00A651";
inline constexpr const char* kWarning = "#F2C200";
inline constexpr const char* kDanger = "#E60000";

// 设置窗及其子控件的统一样式表（只作用于 SettingsDialog 及其子树）
QString dialogStyleSheet();

} // namespace theme
} // namespace lp
