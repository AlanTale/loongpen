using Loongpen.ClassIsland.CourseCollab.Models;

namespace Loongpen.ClassIsland.CourseCollab.Services;

/// <summary>
/// 待下发预设的解析结果：由课程快照与配置合成为协议载荷。
/// </summary>
public sealed class ResolvedPreset
{
    /// <summary>状态类别</summary>
    public CourseStateKind Kind { get; init; } = CourseStateKind.Disabled;

    /// <summary>协议字段 state 的线值：class | breaking | after_school | no_plan | disabled</summary>
    public string WireState { get; init; } = CourseStateWire.Disabled;

    /// <summary>课程键（仅 state=class 时非空）</summary>
    public string CourseKey { get; init; } = "";

    /// <summary>课程名称（仅 state=class 时非空）</summary>
    public string CourseName { get; init; } = "";

    /// <summary>下一次进入放映时应用的预设；无有效预设时为 null</summary>
    public CourseProfile? NextProfile { get; init; }
}

/// <summary>
/// 预设合成规则：
/// 总开关关闭 → disabled / nextProfile=null；
/// 上课中且该课程独立配置已启用 → 课程参数；
/// 其他情况 → 全局默认开启时为全局参数，否则为 null。
/// </summary>
public static class CoursePresetResolver
{
    /// <summary>将课程状态类别转换为协议线值</summary>
    public static string ToWireState(CourseStateKind kind) => CourseStateWire.ToWire(kind);

    /// <summary>
    /// 根据课程快照与当前配置合成待下发预设。
    /// </summary>
    public static ResolvedPreset Resolve(CourseSnapshot? snapshot, CourseProfilesConfig? config)
    {
        snapshot ??= new CourseSnapshot();
        config ??= new CourseProfilesConfig();

        if (!config.Enabled)
        {
            return new ResolvedPreset
            {
                Kind = CourseStateKind.Disabled,
                WireState = CourseStateWire.Disabled,
                CourseKey = "",
                CourseName = "",
                NextProfile = null
            };
        }

        var kind = snapshot.State;
        var wireState = ToWireState(kind);

        CourseProfile? nextProfile = null;
        if (kind == CourseStateKind.Class
            && !string.IsNullOrEmpty(snapshot.CourseKey)
            && config.Courses != null
            && config.Courses.TryGetValue(snapshot.CourseKey, out var entry)
            && entry != null
            && entry.Enabled
            && entry.Profile != null)
        {
            nextProfile = entry.Profile.Clone().Normalize();
        }
        else if (config.Global?.Enabled == true)
        {
            nextProfile = (config.Global.Profile ?? new CourseProfile()).Clone().Normalize();
        }

        return new ResolvedPreset
        {
            Kind = kind,
            WireState = wireState,
            CourseKey = snapshot.CourseKey ?? "",
            CourseName = snapshot.CourseName ?? "",
            NextProfile = nextProfile
        };
    }
}
