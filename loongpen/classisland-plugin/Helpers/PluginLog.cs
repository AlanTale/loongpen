namespace Loongpen.ClassIsland.CourseCollab.Helpers;

/// <summary>
/// 插件轻量文件日志：写入 &lt;插件配置目录&gt;/logs/course-collab.log。
/// 所有日志写入均为尽力而为，任何异常都被吞掉，绝不因日志失败影响主流程。
/// </summary>
public static class PluginLog
{
    private static readonly object WriteLock = new();
    private static string? _logFilePath;

    /// <summary>当前日志文件路径；未配置时为 null</summary>
    public static string? LogFilePath => _logFilePath;

    /// <summary>
    /// 配置日志文件位置为 &lt;configFolder&gt;/logs/course-collab.log。
    /// configFolder 为空时关闭文件日志。
    /// </summary>
    public static void Configure(string? configFolder)
    {
        try
        {
            if (string.IsNullOrEmpty(configFolder))
            {
                _logFilePath = null;
                return;
            }
            var dir = Path.Combine(configFolder!, "logs");
            Directory.CreateDirectory(dir);
            _logFilePath = Path.Combine(dir, "course-collab.log");
        }
        catch
        {
            // 日志目录不可用时静默降级为不写文件
            _logFilePath = null;
        }
    }

    /// <summary>重置日志配置（主要供测试清理）</summary>
    public static void Reset()
    {
        _logFilePath = null;
    }

    /// <summary>记录普通信息</summary>
    public static void Info(string message) => Write("INFO", message);

    /// <summary>记录警告</summary>
    public static void Warn(string message) => Write("WARN", message);

    /// <summary>记录错误（可附带异常）</summary>
    public static void Error(string message, Exception? exception = null)
    {
        Write("ERROR", exception == null ? message : $"{message}: {exception}");
    }

    private static void Write(string level, string message)
    {
        try
        {
            var path = _logFilePath;
            if (string.IsNullOrEmpty(path)) return;
            var line = $"[{DateTime.Now:yyyy-MM-dd HH:mm:ss.fff}] [{level}] {message}{Environment.NewLine}";
            lock (WriteLock)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                File.AppendAllText(path, line);
            }
        }
        catch
        {
            // 日志失败不得影响业务
        }
    }
}
