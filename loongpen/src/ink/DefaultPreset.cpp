// ============================================================================
// DefaultPreset.cpp —— 全局默认批注预设读写与归一化
// ============================================================================

#include "ink/DefaultPreset.h"

#include <QSettings>

namespace lp {

namespace {

constexpr char kIniOrg[] = "loongpen";
constexpr char kIniApp[] = "pen";
constexpr char kKindKey[] = "pen/kind";

constexpr char kCollapsedKey[] = "default/collapsed";
constexpr char kModeKey[] = "default/mode";
constexpr char kWidthKey[] = "default/penWidth";
constexpr char kColorKey[] = "default/penColor";
constexpr char kEraserKey[] = "default/eraserSize";
constexpr char kQuickEnabledKey[] = "default/quickColorEnabled";
constexpr char kQuickColorKeys[] = "default/quickColor%1";   // %1 = 1..3（从上至下）

struct NamedColor {
    const char* name;
    QRgb rgb;
};

constexpr NamedColor kColors[] = {
    { "black", 0xFF000000 },
    { "white", 0xFFFFFFFF },
    { "red", 0xFFE60000 },
    { "yellow", 0xFFF2C200 },
    { "green", 0xFF00A651 },
    { "blue", 0xFF0072C6 },
};

bool isValidMode(const QString& mode)
{
    return mode == QLatin1String("none") || mode == QLatin1String("pen")
           || mode == QLatin1String("eraser");
}

} // namespace

QColor DefaultPreset::colorFromName(const QString& name)
{
    const QString trimmed = name.trimmed();
    for (const NamedColor& c : kColors) {
        if (trimmed.compare(QString::fromLatin1(c.name), Qt::CaseInsensitive) == 0)
            return QColor(c.rgb);
    }
    return QColor(0xE6, 0x00, 0x00);
}

QString DefaultPreset::colorName(const QColor& color)
{
    if (!color.isValid())
        return QStringLiteral("red");
    for (const NamedColor& c : kColors) {
        if ((color.rgb() & 0xFFFFFF) == (c.rgb & 0xFFFFFF))
            return QString::fromLatin1(c.name);
    }
    return QStringLiteral("red");
}

bool DefaultPreset::isPaletteColor(const QString& name)
{
    const QString trimmed = name.trimmed();
    for (const NamedColor& c : kColors) {
        if (trimmed.compare(QString::fromLatin1(c.name), Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

QStringList DefaultPreset::defaultQuickColors()
{
    return { QStringLiteral("red"), QStringLiteral("blue"), QStringLiteral("green") };
}

void DefaultPreset::normalize()
{
    if (!isValidMode(mode))
        mode = QStringLiteral("none");
    penWidth = qBound(1, penWidth, 20);
    bool colorKnown = penColor.isValid();
    if (colorKnown) {
        colorKnown = false;
        for (const NamedColor& c : kColors) {
            if ((penColor.rgb() & 0xFFFFFF) == (c.rgb & 0xFFFFFF)) {
                colorKnown = true;
                break;
            }
        }
    }
    if (!colorKnown)
        penColor = QColor(0xE6, 0x00, 0x00);
    else
        penColor.setAlpha(255);   // 笔迹颜色恒为不透明，避免外部写入透明色导致不显色
    if (eraserSize != 32 && eraserSize != 64 && eraserSize != 128) {
        // 与 PenSettingsImpl::setEraserSize 一致：钳制到档位区间后吸附最近档位
        const int clamped = qBound(32, eraserSize, 128);
        const int steps[] = { 32, 64, 128 };
        int best = steps[0];
        int bestDiff = qAbs(clamped - best);
        for (int step : steps) {
            const int diff = qAbs(clamped - step);
            if (diff < bestDiff) {
                best = step;
                bestDiff = diff;
            }
        }
        eraserSize = best;
    }

    // 快捷颜色：恒为 3 位，逐位校验调色板白名单；缺位/非法回退该位默认
    const QStringList defaults = defaultQuickColors();
    QStringList normalizedQuick;
    for (int i = 0; i < 3; ++i) {
        QString candidate = i < quickColors.size() ? quickColors.at(i).trimmed().toLower()
                                                   : QString();
        if (!isPaletteColor(candidate))
            candidate = defaults.at(i);
        normalizedQuick.append(candidate);
    }
    quickColors = normalizedQuick;
}

DefaultPreset DefaultPreset::load()
{
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QString::fromLatin1(kIniOrg), QString::fromLatin1(kIniApp));
    DefaultPreset p;
    p.collapsed = settings.value(QString::fromLatin1(kCollapsedKey), false).toBool();
    p.mode = settings.value(QString::fromLatin1(kModeKey), QStringLiteral("none")).toString().trimmed();
    p.penWidth = settings.value(QString::fromLatin1(kWidthKey), 5).toInt();
    p.penColor = colorFromName(settings.value(QString::fromLatin1(kColorKey), QStringLiteral("red")).toString());
    p.eraserSize = settings.value(QString::fromLatin1(kEraserKey), 64).toInt();
    p.quickColorEnabled = settings.value(QString::fromLatin1(kQuickEnabledKey), false).toBool();
    const QStringList defaults = defaultQuickColors();
    p.quickColors.clear();
    for (int i = 0; i < 3; ++i) {
        const QString key = QString::fromLatin1(kQuickColorKeys).arg(i + 1);
        p.quickColors.append(settings.value(key, defaults.at(i)).toString());
    }

    const QString kind = settings.value(QString::fromLatin1(kKindKey), QStringLiteral("soft")).toString().trimmed();
    p.penKind = kind.compare(QStringLiteral("hard"), Qt::CaseInsensitive) == 0
                    ? PenKind::Hard
                    : PenKind::Soft;

    p.normalize();
    return p;
}

void DefaultPreset::save() const
{
    DefaultPreset p = *this;
    p.normalize();

    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QString::fromLatin1(kIniOrg), QString::fromLatin1(kIniApp));
    settings.setValue(QString::fromLatin1(kCollapsedKey), p.collapsed);
    settings.setValue(QString::fromLatin1(kModeKey), p.mode);
    settings.setValue(QString::fromLatin1(kWidthKey), p.penWidth);
    settings.setValue(QString::fromLatin1(kColorKey), colorName(p.penColor));
    settings.setValue(QString::fromLatin1(kEraserKey), p.eraserSize);
    settings.setValue(QString::fromLatin1(kQuickEnabledKey), p.quickColorEnabled);
    for (int i = 0; i < 3 && i < p.quickColors.size(); ++i) {
        settings.setValue(QString::fromLatin1(kQuickColorKeys).arg(i + 1),
                          p.quickColors.at(i));
    }
    settings.setValue(QString::fromLatin1(kKindKey),
                      p.penKind == PenKind::Hard ? QStringLiteral("hard")
                                                 : QStringLiteral("soft"));
    settings.sync();
}

} // namespace lp
