using System.Text;
using System.Text.RegularExpressions;
using ClassIsland.Shared.Models.Profile;

namespace Loongpen.ClassIsland.CourseCollab.Services;

/// <summary>
/// 科目标识解析：优先通过当前档案 Subjects 字典解析科目 GUID；无法解析时回退为规范化科目名称。
/// </summary>
public static class CourseKeyResolver
{
    private static readonly Regex MultiWhitespace = new(@"\s+", RegexOptions.Compiled);

    /// <summary>
    /// 判断科目是否为“当前授课的有效科目”：
    /// 非 null、不是 Fallback/Empty/Breaking 占位单例、名称去空白后非空。
    /// </summary>
    public static bool IsValidSubject(Subject? subject)
    {
        if (subject == null) return false;
        if (ReferenceEquals(subject, Subject.Fallback)) return false;
        if (ReferenceEquals(subject, Subject.Empty)) return false;
        if (ReferenceEquals(subject, Subject.Breaking)) return false;
        var name = subject.Name;
        return !string.IsNullOrWhiteSpace(name);
    }

    /// <summary>
    /// 解析课程键与课程名称；无效科目返回 null。
    /// 课程键格式：GUID 命中为 "g:&lt;guid-D&gt;"，名称回退为 "n:&lt;规范化名称&gt;"。
    /// </summary>
    public static (string Key, string Name)? Resolve(Subject? subject, IReadOnlyDictionary<Guid, Subject>? subjects)
    {
        if (!IsValidSubject(subject)) return null;

        var name = subject!.Name!.Trim();

        if (subjects != null)
        {
            // 1) 优先按引用匹配当前档案中的科目 GUID
            foreach (var pair in subjects)
            {
                if (pair.Value != null && ReferenceEquals(pair.Value, subject))
                {
                    return ($"g:{pair.Key:D}", name);
                }
            }

            // 2) 引用未命中（如档案重新加载后产生新实例）：按去空白后的名称匹配第一个科目
            foreach (var pair in subjects)
            {
                var candidate = pair.Value;
                if (candidate == null) continue;
                var candidateName = candidate.Name;
                if (candidateName == null) continue;
                if (string.Equals(candidateName.Trim(), name, StringComparison.Ordinal))
                {
                    return ($"g:{pair.Key:D}", name);
                }
            }
        }

        // 3) 回退为规范化名称
        return ($"n:{NormalizeName(name)}", name);
    }

    /// <summary>
    /// 规范化科目名称：去首尾空白 → Unicode FormKC（全半角归一）→ 小写 → 连续空白折叠为单个空格。
    /// </summary>
    public static string NormalizeName(string? name)
    {
        if (string.IsNullOrEmpty(name)) return "";
        var normalized = name!.Trim().Normalize(NormalizationForm.FormKC).ToLowerInvariant();
        normalized = MultiWhitespace.Replace(normalized, " ").Trim();
        return normalized;
    }
}
