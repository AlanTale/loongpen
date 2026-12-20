using System.Globalization;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Serialization;
using Loongpen.ClassIsland.CourseCollab.Services;

namespace Loongpen.ClassIsland.CourseCollab.Models;

/// <summary>
/// 插件 → loongpen 单向下发协议消息（协议版本 v=1）。
/// 字段白名单：v、revision、state、courseKey、courseName、nextProfile、sentAt。
/// </summary>
public sealed class CollabMessage
{
    /// <summary>当前协议版本</summary>
    public const int CurrentVersion = 1;

    /// <summary>协议允许的课程键长度上限（UTF-16 码元数，与 loongpen 侧一致）</summary>
    public const int MaxCourseKeyLength = 256;

    /// <summary>协议允许的课程名称长度上限（UTF-16 码元数，与 loongpen 侧一致）</summary>
    public const int MaxCourseNameLength = 128;

    /// <summary>协议版本（JSON 字段名 v）</summary>
    public int V { get; init; } = CurrentVersion;

    /// <summary>单调递增版本号；课程状态、当前课程或配置内容变化时递增，周期重发保持同版本</summary>
    public long Revision { get; init; }

    /// <summary>状态线值：class | breaking | after_school | no_plan | disabled</summary>
    public string State { get; init; } = CourseStateWire.Disabled;

    /// <summary>课程键（仅 state=class 时非空）</summary>
    public string CourseKey { get; init; } = "";

    /// <summary>课程名称（仅 state=class 时非空）</summary>
    public string CourseName { get; init; } = "";

    /// <summary>下一次进入放映时应用的预设对象；无有效预设时为 null（仍显式输出）</summary>
    public CourseProfile? NextProfile { get; init; }

    /// <summary>发送时间（ISO 8601 UTC，格式 yyyy-MM-ddTHH:mm:ss.fffZ，仅诊断用）</summary>
    public string SentAt { get; init; } = "";

    /// <summary>协议 JSON 序列化选项：camelCase、不忽略 null、紧凑单行、保留中文原文</summary>
    public static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        PropertyNameCaseInsensitive = true,
        WriteIndented = false,
        DefaultIgnoreCondition = JsonIgnoreCondition.Never,
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping
    };

    /// <summary>按解析结果与版本号构造消息（课程键 / 课程名按协议上限钳制后再输出）</summary>
    public static CollabMessage Create(ResolvedPreset preset, long revision, DateTimeOffset? sentAt = null)
    {
        ArgumentNullException.ThrowIfNull(preset);
        var timestamp = sentAt ?? DateTimeOffset.UtcNow;
        return new CollabMessage
        {
            V = CurrentVersion,
            Revision = revision,
            State = string.IsNullOrEmpty(preset.WireState) ? CourseStateWire.Disabled : preset.WireState,
            CourseKey = ClampCourseKey(preset.CourseKey),
            CourseName = ClampCourseName(preset.CourseName),
            NextProfile = preset.NextProfile,
            SentAt = timestamp.UtcDateTime.ToString("yyyy-MM-ddTHH:mm:ss.fffZ", CultureInfo.InvariantCulture)
        };
    }

    /// <summary>
    /// 按协议上限钳制课程键与课程名（loongpen 侧超长会整条丢弃，因此必须在发送前截断）。
    /// 截断不会拆开 UTF-16 代理对。
    /// </summary>
    public static ResolvedPreset ClampPreset(ResolvedPreset preset)
    {
        ArgumentNullException.ThrowIfNull(preset);
        var key = ClampCourseKey(preset.CourseKey);
        var name = ClampCourseName(preset.CourseName);
        if (string.Equals(key, preset.CourseKey ?? "", StringComparison.Ordinal)
            && string.Equals(name, preset.CourseName ?? "", StringComparison.Ordinal))
        {
            return preset;
        }
        return new ResolvedPreset
        {
            Kind = preset.Kind,
            WireState = preset.WireState,
            CourseKey = key,
            CourseName = name,
            NextProfile = preset.NextProfile
        };
    }

    /// <summary>课程键按协议上限（256 码元）截断，不拆分代理对</summary>
    public static string ClampCourseKey(string? courseKey) => TruncateUtf16(courseKey ?? "", MaxCourseKeyLength);

    /// <summary>课程名按协议上限（128 码元）截断，不拆分代理对</summary>
    public static string ClampCourseName(string? courseName) => TruncateUtf16(courseName ?? "", MaxCourseNameLength);

    /// <summary>序列化为单行紧凑 JSON（不含结尾换行）</summary>
    public static string Serialize(CollabMessage message)
    {
        ArgumentNullException.ThrowIfNull(message);
        return JsonSerializer.Serialize(message, JsonOptions);
    }

    /// <summary>按解析结果与版本号序列化为单行紧凑 JSON（不含结尾换行）</summary>
    public static string Serialize(ResolvedPreset preset, long revision)
    {
        return Serialize(Create(preset, revision));
    }

    /// <summary>按解析结果与版本号序列化为 UTF-8 字节</summary>
    public static byte[] SerializeToBytes(ResolvedPreset preset, long revision)
    {
        return Encoding.UTF8.GetBytes(Serialize(preset, revision));
    }

    /// <summary>按消息对象序列化为 UTF-8 字节</summary>
    public static byte[] SerializeToBytes(CollabMessage message)
    {
        return Encoding.UTF8.GetBytes(Serialize(message));
    }

    /// <summary>反序列化单行 JSON（供诊断与测试使用）</summary>
    public static CollabMessage? Deserialize(string json)
    {
        if (string.IsNullOrWhiteSpace(json)) return null;
        return JsonSerializer.Deserialize<CollabMessage>(json, JsonOptions);
    }

    /// <summary>
    /// 计算“负载指纹”（state / courseKey / courseName / nextProfile），用于判断是否需要递增 revision。
    /// 指纹不含 revision 与 sentAt。
    /// </summary>
    public static string ComputePayloadKey(ResolvedPreset preset)
    {
        ArgumentNullException.ThrowIfNull(preset);
        var payload = new
        {
            state = string.IsNullOrEmpty(preset.WireState) ? CourseStateWire.Disabled : preset.WireState,
            courseKey = ClampCourseKey(preset.CourseKey),
            courseName = ClampCourseName(preset.CourseName),
            nextProfile = preset.NextProfile
        };
        return JsonSerializer.Serialize(payload, JsonOptions);
    }

    private static string TruncateUtf16(string value, int maxLength)
    {
        if (string.IsNullOrEmpty(value) || value.Length <= maxLength) return value;
        var length = maxLength;
        // 避免把代理对的高位拆到消息末尾（产生孤立代理项，loongpen 侧会当作文本异常）
        if (length > 0 && char.IsHighSurrogate(value[length - 1])) length--;
        return value.Substring(0, length);
    }
}
