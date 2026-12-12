#pragma once
// ============================================================================
// UpdateConfig.h —— 自动更新配置（~/.config/loongpen/update.ini）
//
// 时间窗与解析均为纯函数，便于单元测试；文件读写集中在 UpdateConfig。
// 允许的安装时间窗默认 12:00-14:00、18:00-19:00（用户要求：只在这两个时段
// 安装并重启落实更新；全屏放映中一律延后）。
// ============================================================================

#include <QString>
#include <QStringList>
#include <QTime>
#include <QVariant>
#include <QVector>

namespace lp {

struct TimeWindow {
    QTime start;
    QTime end;
};

struct UpdateSettings {
    bool enabled = true;
    QString channel = QStringLiteral("stable");
    int checkIntervalHours = 24;
    QStringList sources;
    QString installMode = QStringLiteral("system_dialog");   // system_dialog | software_center
    bool autoDownload = true;
    bool autoInstall = true;
    QVector<TimeWindow> installWindows;
    // 可选：管理员密码（来自 update.ini 的 install_password 或 /etc/loongpen/update.ini）。
    // 为空时安装走 pkexec 弹授权框；非空时用 sudo -S 自动授权。
    // 仅用于受控目标机的无人值守更新，明文保存，注意配置文件权限。
    QString installPassword;
};

// 当前发布仓库（见 docs/auto-update.md；仓库改名时集中在这里调整）
QStringList defaultUpdateSources();

// 解析 "12:00-14:00,18:00-19:00"（也接受 "12-14"）。空串返回默认时间窗。
QVector<TimeWindow> parseTimeWindows(const QString& text, bool* ok = nullptr);
QString formatTimeWindows(const QVector<TimeWindow>& windows);

// 当前是否落在任一允许时间窗内（半开区间 [start, end)，支持跨零点）
bool isWithinInstallWindow(const QVector<TimeWindow>& windows, const QTime& now);

// 距离下一个允许时间窗的说明（"今天 18:00" / "明天 12:00"；已在窗内为"现在"）
QString nextInstallWindowText(const QVector<TimeWindow>& windows, const QTime& now);

// 环境变量排障开关（优先级高于配置）
bool updateDisabledByEnv();

class UpdateConfig {
public:
    UpdateConfig();

    UpdateSettings load() const;
    void save(const UpdateSettings& settings);
    // 只写 enabled 一个键：避免把环境变量覆盖后的 sources 等临时值持久化
    void setEnabled(bool enabled);

    QString filePath() const;
    QString lastCheckText() const;
    void setLastCheckText(const QString& text);

private:
    void writeValue(const QString& key, const QVariant& value);
    QVariant readValue(const QString& key, const QVariant& fallback) const;
};

} // namespace lp
