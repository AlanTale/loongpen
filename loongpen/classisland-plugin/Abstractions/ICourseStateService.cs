using Loongpen.ClassIsland.CourseCollab.Models;

namespace Loongpen.ClassIsland.CourseCollab.Abstractions;

/// <summary>
/// 课程状态服务：将 ClassIsland 的原始课程信息归一化为稳定的课程快照，并在内容变化时通知订阅者。
/// </summary>
public interface ICourseStateService
{
    /// <summary>当前已发布（去抖后稳定）的课程快照</summary>
    CourseSnapshot Current { get; }

    /// <summary>课程快照内容（状态 / 课程键 / 课程名）变化时触发</summary>
    event EventHandler<CourseSnapshot>? StateChanged;

    /// <summary>开始监听来源事件并发布初始快照</summary>
    void Start();

    /// <summary>停止监听与定时器（可重复调用）</summary>
    void Stop();

    /// <summary>配置（尤其是总开关）变化后请求重新计算课程状态</summary>
    void NotifyConfigChanged();
}
