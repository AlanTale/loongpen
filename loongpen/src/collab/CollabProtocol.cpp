// ============================================================================
// CollabProtocol.cpp —— ClassIsland 课程批注协作：单向下发协议解析实现
// ============================================================================

#include "collab/CollabProtocol.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>

#include <cmath>
#include <initializer_list>

namespace lp {

namespace {

bool failWith(QString* reason, const QString& msg)
{
    if (reason)
        *reason = msg;
    return false;
}

// 取整数值（JSON 数字且为整数，拒绝字符串/布尔/小数/NaN/Inf）
bool integerValue(const QJsonValue& v, double* out)
{
    if (!v.isDouble())
        return false;
    const double d = v.toDouble();
    if (!std::isfinite(d) || std::floor(d) != d)
        return false;
    if (out)
        *out = d;
    return true;
}

bool isOneOf(const QString& value, std::initializer_list<const char*> allowed)
{
    for (const char* s : allowed) {
        if (value == QLatin1String(s))
            return true;
    }
    return false;
}

bool isPaletteColor(const QString& value)
{
    return isOneOf(value, { "black", "white", "red", "yellow", "green", "blue" });
}

// 解析 nextProfile 对象（六个必填字段 + 两个快捷颜色可选字段，未知字段忽略）；
// 失败返回 false 并通过 reason 给出原因；成功填充 out。
bool parseNextProfile(const QJsonObject& o, CollabPreset& out, QString* reason)
{
    // collapsed：布尔
    const QJsonValue collapsedV = o.value(QStringLiteral("collapsed"));
    if (collapsedV.isUndefined())
        return failWith(reason, QStringLiteral("nextProfile 缺少字段 collapsed"));
    if (!collapsedV.isBool())
        return failWith(reason, QStringLiteral("nextProfile.collapsed 必须为布尔值"));

    // mode：none | pen | eraser
    const QJsonValue modeV = o.value(QStringLiteral("mode"));
    if (modeV.isUndefined())
        return failWith(reason, QStringLiteral("nextProfile 缺少字段 mode"));
    if (!modeV.isString())
        return failWith(reason, QStringLiteral("nextProfile.mode 必须为字符串"));
    const QString mode = modeV.toString();
    if (!isOneOf(mode, { "none", "pen", "eraser" }))
        return failWith(reason,
                        QStringLiteral("nextProfile.mode 非法取值：%1").arg(mode));

    // penKind：soft | hard
    const QJsonValue kindV = o.value(QStringLiteral("penKind"));
    if (kindV.isUndefined())
        return failWith(reason, QStringLiteral("nextProfile 缺少字段 penKind"));
    if (!kindV.isString())
        return failWith(reason, QStringLiteral("nextProfile.penKind 必须为字符串"));
    const QString kind = kindV.toString();
    if (!isOneOf(kind, { "soft", "hard" }))
        return failWith(reason,
                        QStringLiteral("nextProfile.penKind 非法取值：%1").arg(kind));

    // penWidth：数值（可转整数），越界夹紧到 [1,20]，非数值类型拒绝
    const QJsonValue widthV = o.value(QStringLiteral("penWidth"));
    if (widthV.isUndefined())
        return failWith(reason, QStringLiteral("nextProfile 缺少字段 penWidth"));
    if (!widthV.isDouble())
        return failWith(reason, QStringLiteral("nextProfile.penWidth 必须为数值"));
    const double widthD = widthV.toDouble();
    if (!std::isfinite(widthD))
        return failWith(reason, QStringLiteral("nextProfile.penWidth 非法数值"));
    int width = 5;
    if (widthD <= 1.0)
        width = 1;
    else if (widthD >= 20.0)
        width = 20;
    else
        width = qBound(1, qRound(widthD), 20);

    // penColor：六色白名单
    const QJsonValue colorV = o.value(QStringLiteral("penColor"));
    if (colorV.isUndefined())
        return failWith(reason, QStringLiteral("nextProfile 缺少字段 penColor"));
    if (!colorV.isString())
        return failWith(reason, QStringLiteral("nextProfile.penColor 必须为字符串"));
    const QString color = colorV.toString();
    if (!isPaletteColor(color))
        return failWith(reason,
                        QStringLiteral("nextProfile.penColor 非法取值：%1").arg(color));

    // eraserSize：必须为整数 32 / 64 / 128 之一（其他值拒绝，非整数数值拒绝）
    const QJsonValue eraserV = o.value(QStringLiteral("eraserSize"));
    if (eraserV.isUndefined())
        return failWith(reason, QStringLiteral("nextProfile 缺少字段 eraserSize"));
    if (!eraserV.isDouble())
        return failWith(reason, QStringLiteral("nextProfile.eraserSize 必须为数值"));
    const double eraserD = eraserV.toDouble();
    if (!std::isfinite(eraserD) || std::floor(eraserD) != eraserD)
        return failWith(reason,
                        QStringLiteral("nextProfile.eraserSize 必须为整数 32/64/128"));
    if (!(eraserD == 32.0 || eraserD == 64.0 || eraserD == 128.0))
        return failWith(reason,
                        QStringLiteral("nextProfile.eraserSize 非法取值：%1（仅支持 32/64/128）")
                            .arg(static_cast<qlonglong>(eraserD)));

    // quickColorEnabled / quickColors：可选字段，缺省关闭 + 红/蓝/绿；
    // 存在时严格校验类型与白名单（旧版插件不发送，按缺省处理）
    bool quickEnabled = false;
    QStringList quickColors = {
        QStringLiteral("red"), QStringLiteral("blue"), QStringLiteral("green")
    };
    if (o.contains(QStringLiteral("quickColorEnabled"))) {
        const QJsonValue qe = o.value(QStringLiteral("quickColorEnabled"));
        if (!qe.isBool())
            return failWith(reason,
                            QStringLiteral("nextProfile.quickColorEnabled 必须为布尔值"));
        quickEnabled = qe.toBool();
    }
    if (o.contains(QStringLiteral("quickColors"))) {
        const QJsonValue qv = o.value(QStringLiteral("quickColors"));
        if (!qv.isArray())
            return failWith(reason,
                            QStringLiteral("nextProfile.quickColors 必须为数组"));
        const QJsonArray arr = qv.toArray();
        if (arr.size() != 3)
            return failWith(reason,
                            QStringLiteral("nextProfile.quickColors 必须恰好包含 3 个颜色"));
        QStringList parsed;
        for (const QJsonValue& item : arr) {
            if (!item.isString())
                return failWith(reason,
                                QStringLiteral("nextProfile.quickColors 项必须为字符串"));
            const QString name = item.toString();
            if (!isPaletteColor(name))
                return failWith(reason,
                                QStringLiteral("nextProfile.quickColors 非法取值：%1").arg(name));
            parsed.append(name);
        }
        quickColors = parsed;
    }

    out.collapsed = collapsedV.toBool();
    out.mode = mode;
    out.penKind = kind;
    out.penWidth = width;
    out.penColor = color;
    out.eraserSize = static_cast<int>(eraserD);
    out.quickColorEnabled = quickEnabled;
    out.quickColors = quickColors;
    return true;
}

} // namespace

bool parseCollabLine(const QByteArray& line, CollabSnapshot& out, QString* reason)
{
    if (reason)
        reason->clear();

    // 大小上限校验（按原始单行字节数，不含换行符）
    if (line.size() > kMaxCollabLineBytes) {
        return failWith(reason,
                        QStringLiteral("消息超长（%1 字节，上限 %2 字节）")
                            .arg(line.size())
                            .arg(kMaxCollabLineBytes));
    }

    const QByteArray trimmed = line.trimmed();
    if (trimmed.isEmpty())
        return failWith(reason, QStringLiteral("空消息"));

    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error != QJsonParseError::NoError)
        return failWith(reason,
                        QStringLiteral("JSON 解析失败：%1").arg(err.errorString()));
    if (!doc.isObject())
        return failWith(reason, QStringLiteral("顶层必须为 JSON 对象"));

    const QJsonObject o = doc.object();
    CollabSnapshot snap;

    // v：必须为整数且 == 1
    const QJsonValue vV = o.value(QStringLiteral("v"));
    if (vV.isUndefined())
        return failWith(reason, QStringLiteral("缺少必需字段 v"));
    double vd = 0.0;
    if (!integerValue(vV, &vd))
        return failWith(reason, QStringLiteral("字段 v 必须为整数"));
    if (vd != 1.0) {
        return failWith(reason,
                        QStringLiteral("不支持的协议版本 v=%1（仅支持 v=1）")
                            .arg(static_cast<qlonglong>(vd)));
    }

    // revision：整数 >= 0
    const QJsonValue revV = o.value(QStringLiteral("revision"));
    if (revV.isUndefined())
        return failWith(reason, QStringLiteral("缺少必需字段 revision"));
    double revD = 0.0;
    if (!integerValue(revV, &revD))
        return failWith(reason, QStringLiteral("字段 revision 必须为整数"));
    if (revD < 0.0)
        return failWith(reason, QStringLiteral("字段 revision 不能为负数"));
    if (revD > 9007199254740992.0)   // 2^53：超出 JSON 数值精确整数范围
        return failWith(reason, QStringLiteral("字段 revision 超出安全整数范围"));
    snap.revision = static_cast<qint64>(revD);

    // state：五态白名单
    const QJsonValue stateV = o.value(QStringLiteral("state"));
    if (stateV.isUndefined())
        return failWith(reason, QStringLiteral("缺少必需字段 state"));
    if (!stateV.isString())
        return failWith(reason, QStringLiteral("字段 state 必须为字符串"));
    const QString state = stateV.toString();
    if (!isOneOf(state, { "class", "breaking", "after_school", "no_plan", "disabled" }))
        return failWith(reason, QStringLiteral("字段 state 非法取值：%1").arg(state));
    snap.state = state;

    // courseKey：字符串或 null（null 视为空串）；长度上限 256
    const QJsonValue keyV = o.value(QStringLiteral("courseKey"));
    if (keyV.isUndefined())
        return failWith(reason, QStringLiteral("缺少必需字段 courseKey"));
    if (!keyV.isString() && !keyV.isNull())
        return failWith(reason, QStringLiteral("字段 courseKey 必须为字符串或 null"));
    const QString courseKey = keyV.isNull() ? QString() : keyV.toString();
    if (courseKey.size() > kMaxCollabCourseKeyLen) {
        return failWith(reason,
                        QStringLiteral("字段 courseKey 超长（%1 字符，上限 %2）")
                            .arg(courseKey.size())
                            .arg(kMaxCollabCourseKeyLen));
    }
    snap.courseKey = courseKey;

    // courseName：字符串或 null（null 视为空串）；长度上限 128
    const QJsonValue nameV = o.value(QStringLiteral("courseName"));
    if (nameV.isUndefined())
        return failWith(reason, QStringLiteral("缺少必需字段 courseName"));
    if (!nameV.isString() && !nameV.isNull())
        return failWith(reason, QStringLiteral("字段 courseName 必须为字符串或 null"));
    const QString courseName = nameV.isNull() ? QString() : nameV.toString();
    if (courseName.size() > kMaxCollabCourseNameLen) {
        return failWith(reason,
                        QStringLiteral("字段 courseName 超长（%1 字符，上限 %2）")
                            .arg(courseName.size())
                            .arg(kMaxCollabCourseNameLen));
    }
    snap.courseName = courseName;

    // nextProfile：必须存在，为 null 或对象
    const QJsonValue npV = o.value(QStringLiteral("nextProfile"));
    if (npV.isUndefined())
        return failWith(reason, QStringLiteral("缺少必需字段 nextProfile"));
    if (npV.isNull()) {
        snap.hasNextProfile = false;
    } else if (npV.isObject()) {
        CollabPreset preset;
        QString presetReason;
        if (!parseNextProfile(npV.toObject(), preset, &presetReason))
            return failWith(reason, presetReason);
        snap.hasNextProfile = true;
        snap.nextProfile = preset;
    } else {
        return failWith(reason, QStringLiteral("字段 nextProfile 必须为对象或 null"));
    }

    // sentAt：可缺省；若存在必须为字符串
    if (o.contains(QStringLiteral("sentAt"))) {
        const QJsonValue sentV = o.value(QStringLiteral("sentAt"));
        if (!sentV.isString())
            return failWith(reason, QStringLiteral("字段 sentAt 必须为字符串"));
    }

    // 未知字段一律忽略（向前兼容）
    out = snap;
    return true;
}

QString collabPresetSummary(const CollabPreset& preset)
{
    QStringList quick = preset.quickColors;
    const QStringList defaults = {
        QStringLiteral("red"), QStringLiteral("blue"), QStringLiteral("green")
    };
    for (int i = quick.size(); i < 3; ++i)
        quick.append(defaults.at(i));
    quick = quick.mid(0, 3);
    return QStringLiteral("collapsed=%1 mode=%2 kind=%3 width=%4 color=%5 eraser=%6 "
                          "quick=%7 colors=%8")
        .arg(preset.collapsed ? 1 : 0)
        .arg(preset.mode, preset.penKind)
        .arg(preset.penWidth)
        .arg(preset.penColor)
        .arg(preset.eraserSize)
        .arg(preset.quickColorEnabled ? 1 : 0)
        .arg(quick.join(QLatin1Char(',')));
}

} // namespace lp
