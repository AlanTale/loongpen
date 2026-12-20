namespace Loongpen.ClassIsland.CourseCollab.Helpers;

/// <summary>
/// 插件 → loongpen 单向 Unix 域套接字路径解析与协议常量。
/// loongpen 侧使用完全一致的解析规则。
/// </summary>
public static class CollabSocketPath
{
    /// <summary>显式覆盖套接字路径的环境变量名</summary>
    public const string SocketPathEnvVar = "LOONGPEN_CLASSISLAND_SOCKET";

    /// <summary>相对用户目录的默认套接字路径片段</summary>
    public const string RelativeSocketPath = "loongpen/classisland.sock";

    /// <summary>单条消息的最大字节数（含结尾换行前的内容）</summary>
    public const int MaxMessageBytes = 16384;

    /// <summary>
    /// 解析套接字路径。
    /// 优先级：LOONGPEN_CLASSISLAND_SOCKET &gt; $XDG_RUNTIME_DIR/loongpen/classisland.sock &gt; $XDG_CACHE_HOME（或 ~/.cache）/loongpen/classisland.sock。
    /// </summary>
    /// <param name="getEnv">环境变量读取函数，默认读取真实环境变量</param>
    /// <param name="homeDir">用户主目录覆盖值（测试用），为空时取真实用户主目录</param>
    public static string Resolve(Func<string, string?>? getEnv = null, string? homeDir = null)
    {
        getEnv ??= Environment.GetEnvironmentVariable;

        var explicitPath = getEnv(SocketPathEnvVar);
        if (!string.IsNullOrEmpty(explicitPath))
        {
            return explicitPath!;
        }

        var runtimeDir = getEnv("XDG_RUNTIME_DIR");
        if (!string.IsNullOrEmpty(runtimeDir))
        {
            return Path.Combine(runtimeDir!, "loongpen", "classisland.sock");
        }

        var cacheHome = getEnv("XDG_CACHE_HOME");
        if (string.IsNullOrEmpty(cacheHome))
        {
            var home = homeDir;
            if (string.IsNullOrEmpty(home))
            {
                home = getEnv("HOME");
            }
            if (string.IsNullOrEmpty(home))
            {
                home = getEnv("USERPROFILE");
            }
            if (string.IsNullOrEmpty(home))
            {
                home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
            }
            cacheHome = string.IsNullOrEmpty(home) ? Path.GetTempPath() : Path.Combine(home!, ".cache");
        }

        return Path.Combine(cacheHome!, "loongpen", "classisland.sock");
    }

    /// <summary>按真实环境变量与用户主目录解析套接字路径</summary>
    public static string Resolve() => Resolve(null, null);
}
