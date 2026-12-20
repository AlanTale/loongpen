using ClassIsland.Shared.Enums;
using ClassIsland.Shared.Models.Profile;

namespace Loongpen.ClassIsland.CourseCollab.Abstractions;

/// <summary>
/// 当前课程信息提供者（纯接口适配器）。
/// 用于隔离 ClassIsland.Core 的 ILessonsService（其含 internal 成员，无法在插件/测试程序集直接实现），
/// 便于单元测试用假实现模拟课程变化。
/// </summary>
public interface ICurrentSubjectProvider
{
    /// <summary>当前科目（可能为 null，或为 Breaking/Empty/Fallback 等占位科目）</summary>
    Subject? CurrentSubject { get; }

    /// <summary>当前时间状态</summary>
    TimeState CurrentState { get; }

    /// <summary>课表是否已加载</summary>
    bool IsClassPlanLoaded { get; }

    /// <summary>课表是否启用</summary>
    bool IsClassPlanEnabled { get; }

    /// <summary>当前档案中的科目字典快照（Guid → Subject）；档案不可用时为 null</summary>
    IReadOnlyDictionary<Guid, Subject>? Subjects { get; }

    /// <summary>任何可能影响课程状态的来源事件（原样转发，不去重）</summary>
    event EventHandler? Changed;
}
