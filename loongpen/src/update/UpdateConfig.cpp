// ============================================================================
// UpdateConfig.cpp —— 更新配置与安装时间窗
// ============================================================================

#include "update/UpdateConfig.h"

#include <QFile>
#include <QRegularExpression>
#include <QSettings>

namespace lp {

namespace {

const QRegularExpression& windowPattern()
{
    static const QRegularExpression re(
        QStringLiteral("^\\s*(\\d{1,2})(?::(\\d{2}))?\\s*-\\s*"
                       "(\\d{1,2})(?::(\\d{2}))?\\s*$"));
    return re;
}

int minutesOfDay(const QTime& t)
{
    return t.hour() * 60 + t.minute();
}

QString windowTimeText(const QTime& t)
{
    return t.toString(QStringLiteral("HH:mm"));
}

} // namespace

QStringList defaultUpdateSources()
{
    // 官方源优先，其次两个可用性较好的 ghproxy 镜像（学校/内网无法直连 GitHub 时兜底）。
    // 镜像清单里的 assets[].url 仍指向 github.com，下载前会由 mirrorAssetUrl()
    // 自动加上同一镜像前缀；单机也可用 update.ini 或 LOONGPEN_UPDATE_SOURCE 覆盖。
    return {
        QStringLiteral(
            "https://github.com/AlanTale/loongpen/releases/latest/download/version.json"),
        QStringLiteral(
            "https://gh-proxy.com/https://github.com/AlanTale/loongpen/"
            "releases/latest/download/version.json"),
        QStringLiteral(
            "https://ghfast.top/https://github.com/AlanTale/loongpen/"
            "releases/latest/download/version.json")
    };
}

QVector<TimeWindow> parseTimeWindows(const QString& text, bool* ok)
{
    if (ok)
        *ok = true;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return { TimeWindow{ QTime(12, 0), QTime(14, 0) },
                 TimeWindow{ QTime(18, 0), QTime(19, 0) } };

    QVector<TimeWindow> windows;
    const QStringList parts = trimmed.split(QRegularExpression(QStringLiteral("[,;、]")),
                                            Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        const auto match = windowPattern().match(part);
        if (!match.hasMatch()) {
            if (ok)
                *ok = false;
            continue;
        }
        const int startHour = match.captured(1).toInt();
        const int startMin = match.captured(2).isEmpty() ? 0 : match.captured(2).toInt();
        const int endHour = match.captured(3).toInt();
        const int endMin = match.captured(4).isEmpty() ? 0 : match.captured(4).toInt();
        if (startHour > 23 || endHour > 23 || startMin > 59 || endMin > 59) {
            if (ok)
                *ok = false;
            continue;
        }
        const QTime start(startHour, startMin);
        const QTime end(endHour, endMin);
        if (!start.isValid() || !end.isValid() || start == end) {
            if (ok)
                *ok = false;
            continue;
        }
        windows.append(TimeWindow{ start, end });
    }
    if (windows.isEmpty()) {
        if (ok)
            *ok = false;
        return { TimeWindow{ QTime(12, 0), QTime(14, 0) },
                 TimeWindow{ QTime(18, 0), QTime(19, 0) } };
    }
    return windows;
}

QString formatTimeWindows(const QVector<TimeWindow>& windows)
{
    QStringList parts;
    for (const TimeWindow& w : windows)
        parts.append(windowTimeText(w.start) + QStringLiteral("-")
                     + windowTimeText(w.end));
    return parts.join(QStringLiteral("、"));
}

bool isWithinInstallWindow(const QVector<TimeWindow>& windows, const QTime& now)
{
    if (!now.isValid())
        return false;
    for (const TimeWindow& w : windows) {
        const int cur = minutesOfDay(now);
        const int start = minutesOfDay(w.start);
        const int end = minutesOfDay(w.end);
        if (start < end) {
            if (cur >= start && cur < end)
                return true;
        } else {
            // 跨零点：例如 23:00-01:00
            if (cur >= start || cur < end)
                return true;
        }
    }
    return false;
}

QString nextInstallWindowText(const QVector<TimeWindow>& windows, const QTime& now)
{
    if (windows.isEmpty() || !now.isValid())
        return QString();
    if (isWithinInstallWindow(windows, now))
        return QStringLiteral("现在");

    const int cur = minutesOfDay(now);
    int bestDelta = -1;
    for (const TimeWindow& w : windows) {
        int delta = minutesOfDay(w.start) - cur;
        if (delta < 0)
            delta += 24 * 60;
        if (bestDelta < 0 || delta < bestDelta)
            bestDelta = delta;
    }
    if (bestDelta < 0)
        return QString();

    // 找到实际命中的那个窗口起点
    for (const TimeWindow& w : windows) {
        int delta = minutesOfDay(w.start) - cur;
        if (delta < 0)
            delta += 24 * 60;
        if (delta != bestDelta)
            continue;
        const QTime hit = now.addSecs(bestDelta * 60);
        const bool tomorrow = minutesOfDay(hit) < cur;
        return QStringLiteral("%1 %2").arg(tomorrow ? QStringLiteral("明天")
                                                    : QStringLiteral("今天"),
                                           windowTimeText(w.start));
    }
    return QString();
}

bool updateDisabledByEnv()
{
    const QByteArray value = qgetenv("LOONGPEN_UPDATE_DISABLE");
    return !value.isEmpty() && value != "0";
}

UpdateConfig::UpdateConfig() = default;

QString UpdateConfig::filePath() const
{
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("loongpen"), QStringLiteral("update"));
    return settings.fileName();
}

UpdateSettings UpdateConfig::load() const
{
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("loongpen"), QStringLiteral("update"));
    settings.beginGroup(QStringLiteral("update"));

    UpdateSettings out;
    out.enabled = settings.value(QStringLiteral("enabled"), true).toBool();
    out.channel = settings.value(QStringLiteral("channel"),
                                 QStringLiteral("stable")).toString().trimmed();
    if (out.channel != QStringLiteral("stable") && out.channel != QStringLiteral("beta"))
        out.channel = QStringLiteral("stable");

    out.checkIntervalHours =
        settings.value(QStringLiteral("check_interval_hours"), 24).toInt();
    out.checkIntervalHours = qBound(1, out.checkIntervalHours, 168);

    const QString sourceText =
        settings.value(QStringLiteral("sources"),
                       defaultUpdateSources().join(QStringLiteral(","))).toString();
    QStringList sources;
    for (const QString& s : sourceText.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const QString trimmed = s.trimmed();
        if (!trimmed.isEmpty())
            sources.append(trimmed);
    }
    if (sources.isEmpty())
        sources = defaultUpdateSources();

    // 环境变量覆盖仅用于现场排障/内网联调（优先级高于配置）
    const QByteArray envSource = qgetenv("LOONGPEN_UPDATE_SOURCE");
    if (!envSource.isEmpty()) {
        QStringList envSources;
        for (const QString& s : QString::fromUtf8(envSource)
                                     .split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            const QString trimmed = s.trimmed();
            if (!trimmed.isEmpty())
                envSources.append(trimmed);
        }
        if (!envSources.isEmpty())
            sources = envSources;
    }
    out.sources = sources;

    out.installMode = settings.value(QStringLiteral("install_mode"),
                                     QStringLiteral("system_dialog")).toString();
    if (out.installMode != QStringLiteral("system_dialog")
        && out.installMode != QStringLiteral("software_center"))
        out.installMode = QStringLiteral("system_dialog");

    out.autoDownload = settings.value(QStringLiteral("auto_download"), true).toBool();
    out.autoInstall = settings.value(QStringLiteral("auto_install"), true).toBool();

    const QString windowText =
        settings.value(QStringLiteral("install_windows"),
                       QStringLiteral("12:00-14:00,18:00-19:00")).toString();
    out.installWindows = parseTimeWindows(windowText);
    out.installPassword =
        settings.value(QStringLiteral("install_password")).toString().trimmed();

    settings.endGroup();

    if (!out.installPassword.isEmpty()) {
        // 配置文件含明文密码：收紧为仅属主可读写
        QFile::setPermissions(filePath(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    } else {
        // 用户配置未提供时读取系统级配置（批量部署用），用户配置优先
        QSettings systemStore(QStringLiteral("/etc/loongpen/update.ini"),
                              QSettings::IniFormat);
        systemStore.beginGroup(QStringLiteral("update"));
        out.installPassword =
            systemStore.value(QStringLiteral("install_password")).toString().trimmed();
        systemStore.endGroup();
    }
    return out;
}

void UpdateConfig::save(const UpdateSettings& settings)
{
    QSettings store(QSettings::IniFormat, QSettings::UserScope,
                    QStringLiteral("loongpen"), QStringLiteral("update"));
    store.beginGroup(QStringLiteral("update"));
    store.setValue(QStringLiteral("enabled"), settings.enabled);
    store.setValue(QStringLiteral("channel"), settings.channel);
    store.setValue(QStringLiteral("check_interval_hours"), settings.checkIntervalHours);
    store.setValue(QStringLiteral("sources"),
                   settings.sources.join(QStringLiteral(",")));
    store.setValue(QStringLiteral("install_mode"), settings.installMode);
    store.setValue(QStringLiteral("auto_download"), settings.autoDownload);
    store.setValue(QStringLiteral("auto_install"), settings.autoInstall);
    store.setValue(QStringLiteral("install_windows"),
                   formatTimeWindows(settings.installWindows));
    if (!settings.installPassword.isEmpty())
        store.setValue(QStringLiteral("install_password"), settings.installPassword);
    else
        store.remove(QStringLiteral("install_password"));
    store.endGroup();
    if (!settings.installPassword.isEmpty()) {
        store.sync();
        QFile::setPermissions(filePath(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
}

QString UpdateConfig::lastCheckText() const
{
    return readValue(QStringLiteral("last_check_text"), QString()).toString();
}

void UpdateConfig::setEnabled(bool enabled)
{
    QSettings store(QSettings::IniFormat, QSettings::UserScope,
                    QStringLiteral("loongpen"), QStringLiteral("update"));
    store.beginGroup(QStringLiteral("update"));
    store.setValue(QStringLiteral("enabled"), enabled);
    store.endGroup();
    store.sync();
    // 配置可能含明文密码，任何一次写回后都收紧为仅属主可读写
    QFile::setPermissions(filePath(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void UpdateConfig::setLastCheckText(const QString& text)
{
    writeValue(QStringLiteral("last_check_text"), text);
}

QVariant UpdateConfig::readValue(const QString& key, const QVariant& fallback) const
{
    QSettings store(QSettings::IniFormat, QSettings::UserScope,
                    QStringLiteral("loongpen"), QStringLiteral("update"));
    store.beginGroup(QStringLiteral("update"));
    const QVariant value = store.value(key, fallback);
    store.endGroup();
    return value;
}

void UpdateConfig::writeValue(const QString& key, const QVariant& value)
{
    QSettings store(QSettings::IniFormat, QSettings::UserScope,
                    QStringLiteral("loongpen"), QStringLiteral("update"));
    store.beginGroup(QStringLiteral("update"));
    store.setValue(key, value);
    store.endGroup();
    store.sync();
    // 配置可能含明文密码，任何一次写回后都收紧为仅属主可读写
    QFile::setPermissions(filePath(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

} // namespace lp
