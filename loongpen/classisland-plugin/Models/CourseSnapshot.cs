namespace Loongpen.ClassIsland.CourseCollab.Models;

/// <summary>
/// 课程状态类别。
/// </summary>
public enum CourseStateKind
{
    /// <summary>上课中且当前科目有效</summary>
    Class,

    /// <summary>课间（含预备、无效科目等中断状态）</summary>
    Breaking,

    /// <summary>放学</summary>
    AfterSchool,

    /// <summary>未加载课表 / 无当前课程</summary>
    NoPlan,

    /// <summary>协作总开关关闭</summary>
    Disabled
}

/// <summary>
/// 规范化课程状态快照。
/// </summary>
public sealed class CourseSnapshot
{
    /// <summary>状态类别</summary>
    public CourseStateKind State { get; init; } = CourseStateKind.Disabled;

    /// <summary>课程键（仅 state=Class 时非空；优先 g:&lt;guid&gt;，回退 n:&lt;规范化名称&gt;）</summary>
    public string CourseKey { get; init; } = "";

    /// <summary>课程名称（仅 state=Class 时非空）</summary>
    public string CourseName { get; init; } = "";

    /// <summary>该快照生成时间（UTC）</summary>
    public DateTimeOffset UpdatedAt { get; init; }

    /// <summary>判断两个快照的业务内容（状态 / 课程键 / 课程名）是否相同</summary>
    public bool SameContent(CourseSnapshot? other)
    {
        if (other is null) return false;
        return State == other.State
            && string.Equals(CourseKey, other.CourseKey, StringComparison.Ordinal)
            && string.Equals(CourseName, other.CourseName, StringComparison.Ordinal);
    }
}

/// <summary>
/// 状态类别到协议线值（wire state）的映射。
/// </summary>
public static class CourseStateWire
{
    public const string Class = "class";
    public const string Breaking = "breaking";
    public const string AfterSchool = "after_school";
    public const string NoPlan = "no_plan";
    public const string Disabled = "disabled";

    /// <summary>将状态类别转换为协议字段 state 的取值</summary>
    public static string ToWire(CourseStateKind kind)
    {
        return kind switch
        {
            CourseStateKind.Class => Class,
            CourseStateKind.Breaking => Breaking,
            CourseStateKind.AfterSchool => AfterSchool,
            CourseStateKind.NoPlan => NoPlan,
            _ => Disabled
        };
    }
}
