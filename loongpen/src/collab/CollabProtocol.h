#pragma once
// ============================================================================
// CollabProtocol.h —— ClassIsland 课程批注协作：单向下发协议解析
//
// 协议：UTF-8、按行分隔 JSON（每条以 '\n' 结束），单条消息上限 16KB。
// 消息字段白名单：
//   v          : 整数，必须 == 1
//   revision   : 整数 >= 0
//   state      : class | breaking | after_school | no_plan | disabled
//   courseKey  : 字符串（或 null → 空串），长度上限 256
//   courseName : 字符串（或 null → 空串），长度上限 128
//   nextProfile: null 或对象（六个必填字段：collapsed / mode / penKind /
//                penWidth / penColor / eraserSize；两个可选字段：
//                quickColorEnabled（布尔，缺省 false）与 quickColors
//                （恰好 3 个六色调色板颜色名，缺省 ["red","blue","green"]，
//                 从上至下对应侧栏批注按钮下方的快捷色块））
//   sentAt     : 字符串（诊断用，可缺省；存在时必须为字符串）
//
// 校验失败一律整条丢弃（parseCollabLine 返回 false 并给出中文原因）；
// 未知字段忽略（向前兼容）。
// ============================================================================

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace lp {

// 单条消息（单行，不含换行符）字节数上限：16KB
constexpr int kMaxCollabLineBytes = 16384;

// 课程键 / 课程名长度上限（字符数）
constexpr int kMaxCollabCourseKeyLen  = 256;
constexpr int kMaxCollabCourseNameLen = 128;

// 下一次进入放映时应用的批注预设（六个必填字段 + 两个快捷颜色可选字段）
struct CollabPreset {
    bool collapsed = false;                       // 侧边栏收起/展开
    QString mode = QStringLiteral("none");        // none | pen | eraser
    QString penKind = QStringLiteral("soft");     // soft | hard
    int penWidth = 5;                             // 1..20
    QString penColor = QStringLiteral("red");     // black|white|red|yellow|green|blue
    int eraserSize = 64;                          // 32 | 64 | 128

    // 批注快捷选色（可选字段，缺省关闭 + 红/蓝/绿）
    bool quickColorEnabled = false;
    QStringList quickColors = { QStringLiteral("red"), QStringLiteral("blue"),
                                QStringLiteral("green") };
};

// 一次有效快照的完整内容
struct CollabSnapshot {
    qint64 revision = 0;
    QString state;          // class | breaking | after_school | no_plan | disabled
    QString courseKey;
    QString courseName;
    bool hasNextProfile = false;
    CollabPreset nextProfile;
};

// 解析单行 JSON（不含换行）；成功返回 true 并填充 out；
// 失败返回 false（不改动 out）并给出中文 rejection reason。
bool parseCollabLine(const QByteArray& line, CollabSnapshot& out,
                     QString* reason = nullptr);

// 预设摘要（日志用）
QString collabPresetSummary(const CollabPreset& preset);

} // namespace lp
