namespace Loongpen.ClassIsland.CourseCollab.Services;

/// <summary>
/// 下发通道状态快照：仅反映本机套接字的本地发送结果，不代表 loongpen 已应用预设。
/// </summary>
public sealed class CollabPublishStatus
{
    /// <summary>协作总开关是否开启</summary>
    public bool Enabled { get; init; }

    /// <summary>最近一次发送是否成功连接并写入套接字</summary>
    public bool Connected { get; init; }

    /// <summary>最近一次发送结果文案（如“尚未发送”“已发送”“未连接”“发送失败”）</summary>
    public string LastResultText { get; init; } = "尚未发送";

    /// <summary>最近一次成功发送时间（UTC）</summary>
    public DateTimeOffset? LastSentAt { get; init; }

    /// <summary>当前消息版本号</summary>
    public long Revision { get; init; }

    /// <summary>最近一次解析出的待用预设（含状态、课程信息与预设参数）</summary>
    public ResolvedPreset? Snapshot { get; init; }

    /// <summary>实际使用的套接字路径（诊断用）</summary>
    public string SocketPath { get; init; } = "";
}
