using Loongpen.ClassIsland.CourseCollab.Models;

namespace Loongpen.ClassIsland.CourseCollab.Services;

/// <summary>
/// 课程独立配置的纯模型操作：启用 / 关闭 / 重置为全局默认。
/// 不涉及持久化与事件通知，由设置页与测试直接调用。
/// </summary>
public static class CourseProfileOperations
{
    /// <summary>
    /// 启用某门课程的独立配置：不存在则新建条目，并复制当前全局默认参数。
    /// 已启用且已有参数副本时保持原参数不变（幂等）。
    /// </summary>
    public static void EnableIndependent(CourseProfilesConfig config, string key, string subjectName)
    {
        ArgumentNullException.ThrowIfNull(config);
        ArgumentNullException.ThrowIfNull(key);
        EnsureGlobal(config);

        if (!config.Courses.TryGetValue(key, out var entry) || entry == null)
        {
            entry = new CourseProfileEntry
            {
                SubjectName = subjectName ?? "",
                Enabled = false,
                Profile = null
            };
            config.Courses[key] = entry;
        }
        else if (string.IsNullOrEmpty(entry.SubjectName) && !string.IsNullOrEmpty(subjectName))
        {
            entry.SubjectName = subjectName!;
        }

        // 已启用且存在参数副本：不覆盖用户已有配置
        if (entry.Enabled && entry.Profile != null)
        {
            return;
        }

        entry.Profile = config.Global.Profile.Clone();
        entry.Enabled = true;
    }

    /// <summary>
    /// 关闭某门课程的独立配置：丢弃独立覆盖并恢复继承全局默认。
    /// 保留条目与科目名称（便于设置页提示与再次启用）。
    /// </summary>
    public static void DisableIndependent(CourseProfilesConfig config, string key)
    {
        ArgumentNullException.ThrowIfNull(config);
        ArgumentNullException.ThrowIfNull(key);

        if (!config.Courses.TryGetValue(key, out var entry) || entry == null)
        {
            return;
        }
        entry.Enabled = false;
        entry.Profile = null;
    }

    /// <summary>
    /// 将某门课程的独立配置重置为全局默认参数（复制一份新副本），保持启用状态不变。
    /// 条目不存在时新建（subjectName 为空、未启用），同样写入全局参数副本。
    /// </summary>
    public static void ResetToGlobal(CourseProfilesConfig config, string key)
    {
        ArgumentNullException.ThrowIfNull(config);
        ArgumentNullException.ThrowIfNull(key);
        EnsureGlobal(config);

        if (!config.Courses.TryGetValue(key, out var entry) || entry == null)
        {
            entry = new CourseProfileEntry
            {
                SubjectName = "",
                Enabled = false,
                Profile = null
            };
            config.Courses[key] = entry;
        }
        entry.Profile = config.Global.Profile.Clone();
    }

    /// <summary>复制一套预设参数（空值回退默认预设）</summary>
    public static CourseProfile CloneProfile(CourseProfile? profile)
    {
        return profile?.Clone() ?? new CourseProfile();
    }

    private static void EnsureGlobal(CourseProfilesConfig config)
    {
        config.Global ??= new GlobalProfileSettings();
        config.Global.Profile ??= new CourseProfile();
    }
}
