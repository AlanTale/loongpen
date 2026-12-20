namespace Loongpen.ClassIsland.CourseCollab.Models;

/// <summary>
/// 课程批注协作配置根模型：对应插件配置目录下的 course-profiles.json。
/// </summary>
public sealed class CourseProfilesConfig
{
    /// <summary>当前配置结构版本</summary>
    public const int CurrentSchemaVersion = 1;

    /// <summary>配置结构版本号</summary>
    public int SchemaVersion { get; set; } = CurrentSchemaVersion;

    /// <summary>总开关「启用协作」，关闭后待用预设为空（state=disabled）</summary>
    public bool Enabled { get; set; } = true;

    /// <summary>全局默认设置：对未独立配置或未启用独立配置的课程生效</summary>
    public GlobalProfileSettings Global { get; set; } = new();

    /// <summary>按课程键（CourseKey）保存的独立配置</summary>
    public Dictionary<string, CourseProfileEntry> Courses { get; set; } = new();

    /// <summary>
    /// 归一化配置：补齐缺失结构与默认值，修复非法字段组合。
    /// 返回自身，便于链式调用。
    /// </summary>
    public CourseProfilesConfig Normalize()
    {
        if (SchemaVersion <= 0)
        {
            SchemaVersion = CurrentSchemaVersion;
        }

        Global ??= new GlobalProfileSettings();
        Global.Profile ??= new CourseProfile();
        Global.Profile.Normalize();

        Courses ??= new Dictionary<string, CourseProfileEntry>();
        foreach (var key in Courses.Keys.ToList())
        {
            var entry = Courses[key];
            if (entry == null)
            {
                Courses[key] = new CourseProfileEntry();
                continue;
            }
            entry.SubjectName ??= "";
            entry.Profile?.Normalize();
            // 没有参数副本却标记为启用，属于非法组合：视为继承全局默认
            if (entry.Profile == null && entry.Enabled)
            {
                entry.Enabled = false;
            }
        }

        return this;
    }
}

/// <summary>
/// 全局默认设置。
/// </summary>
public sealed class GlobalProfileSettings
{
    /// <summary>全局默认是否启用（关闭时未独立配置的课程保持 loongpen 原有默认行为）</summary>
    public bool Enabled { get; set; } = true;

    /// <summary>全局默认预设参数</summary>
    public CourseProfile Profile { get; set; } = new();
}

/// <summary>
/// 单门课程的独立配置条目。
/// </summary>
public sealed class CourseProfileEntry
{
    /// <summary>科目名称（用于设置页展示与孤立配置识别）</summary>
    public string SubjectName { get; set; } = "";

    /// <summary>是否启用独立配置（默认 false，继承全局默认）</summary>
    public bool Enabled { get; set; } = false;

    /// <summary>独立配置的预设参数；未启用时为 null</summary>
    public CourseProfile? Profile { get; set; }
}
