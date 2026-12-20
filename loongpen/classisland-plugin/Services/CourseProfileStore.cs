using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using Loongpen.ClassIsland.CourseCollab.Helpers;
using Loongpen.ClassIsland.CourseCollab.Models;

namespace Loongpen.ClassIsland.CourseCollab.Services;

/// <summary>
/// 课程配置存储：负责 course-profiles.json 的读取、归一化、防抖自动保存与原子写入。
/// 所有读写异常都被捕获并记录日志，不向调用方抛出。
/// </summary>
public sealed class CourseProfileStore : IDisposable
{
    /// <summary>配置文件名</summary>
    public const string FileName = "course-profiles.json";

    /// <summary>默认防抖保存延迟</summary>
    public static readonly TimeSpan DefaultSaveDebounce = TimeSpan.FromMilliseconds(350);

    internal static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        PropertyNameCaseInsensitive = true,
        WriteIndented = true,
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping
    };

    private readonly string _configFolder;
    private readonly string _filePath;
    private readonly TimeSpan _saveDebounce;
    private readonly object _timerLock = new();
    private readonly object _writeLock = new();
    private Timer? _saveTimer;
    private bool _disposed;

    /// <summary>当前配置（构造时已从磁盘加载并归一化）</summary>
    public CourseProfilesConfig Config { get; }

    /// <summary>
    /// 配置读写同步根：设置页在 UI 线程修改 <see cref="Config"/> 时必须持有该锁，
    /// 后台线程（下发器、防抖保存定时器、课程状态服务）通过本类的
    /// <see cref="SnapshotConfig"/> / <see cref="IsCollabEnabled"/> 或保存流程在锁内读取，
    /// 避免 UI 修改期间的数据竞争。
    /// </summary>
    public object SyncRoot { get; } = new();

    /// <summary>配置文件完整路径</summary>
    public string FilePath => _filePath;

    /// <summary>配置模型被修改并通知后触发（由调用方在修改模型后调用 <see cref="NotifyConfigChanged"/>）</summary>
    public event EventHandler? ConfigChanged;

    /// <summary>配置成功写入磁盘后触发</summary>
    public event EventHandler? Saved;

    /// <summary>配置写入磁盘失败时触发（附带异常）</summary>
    public event EventHandler<Exception>? SaveFailed;

    /// <param name="configFolder">插件配置目录</param>
    /// <param name="saveDebounce">防抖保存延迟，默认 350ms（测试可注入更短时长）</param>
    public CourseProfileStore(string configFolder, TimeSpan? saveDebounce = null)
    {
        if (string.IsNullOrEmpty(configFolder))
        {
            throw new ArgumentException("配置目录不能为空", nameof(configFolder));
        }
        _configFolder = configFolder;
        _filePath = Path.Combine(configFolder, FileName);
        _saveDebounce = saveDebounce ?? DefaultSaveDebounce;
        if (_saveDebounce < TimeSpan.Zero)
        {
            _saveDebounce = TimeSpan.Zero;
        }
        Config = Load();
    }

    /// <summary>
    /// 通知配置已变更：触发 <see cref="ConfigChanged"/> 并重新开始防抖保存计时。
    /// </summary>
    public void NotifyConfigChanged()
    {
        lock (SyncRoot)
        {
            Config.Normalize();
        }
        RaiseConfigChanged();
        ScheduleSave();
    }

    /// <summary>在锁内读取协作总开关（供后台线程安全读取）</summary>
    public bool IsCollabEnabled()
    {
        lock (SyncRoot)
        {
            return Config.Enabled;
        }
    }

    /// <summary>在锁内深拷贝当前配置，供后台线程（如下发器）无竞态地合成消息</summary>
    public CourseProfilesConfig SnapshotConfig()
    {
        lock (SyncRoot)
        {
            return CloneConfig(Config);
        }
    }

    /// <summary>
    /// 取消防抖计时并立即同步写盘。
    /// </summary>
    public void SaveNow()
    {
        CancelPendingSave();
        SaveInternal();
    }

    /// <summary>
    /// 停止防抖定时器并释放资源（不自动保存，调用方需先调用 <see cref="SaveNow"/>）。
    /// </summary>
    public void Dispose()
    {
        lock (_timerLock)
        {
            if (_disposed) return;
            _disposed = true;
            _saveTimer?.Dispose();
            _saveTimer = null;
        }
    }

    private void RaiseConfigChanged()
    {
        var handlers = ConfigChanged;
        if (handlers == null) return;
        foreach (EventHandler handler in handlers.GetInvocationList())
        {
            try
            {
                handler(this, EventArgs.Empty);
            }
            catch (Exception ex)
            {
                PluginLog.Error("配置变更事件处理失败", ex);
            }
        }
    }

    private void ScheduleSave()
    {
        lock (_timerLock)
        {
            if (_disposed) return;
            if (_saveTimer == null)
            {
                _saveTimer = new Timer(_ => SaveInternal(), null, _saveDebounce, Timeout.InfiniteTimeSpan);
            }
            else
            {
                _saveTimer.Change(_saveDebounce, Timeout.InfiniteTimeSpan);
            }
        }
    }

    private void CancelPendingSave()
    {
        lock (_timerLock)
        {
            if (_saveTimer != null)
            {
                _saveTimer.Change(Timeout.InfiniteTimeSpan, Timeout.InfiniteTimeSpan);
            }
        }
    }

    private CourseProfilesConfig Load()
    {
        try
        {
            if (!File.Exists(_filePath))
            {
                return new CourseProfilesConfig();
            }

            var json = File.ReadAllText(_filePath);
            if (string.IsNullOrWhiteSpace(json))
            {
                BackupCorruptFile("配置文件内容为空");
                return new CourseProfilesConfig();
            }

            CourseProfilesConfig? config;
            try
            {
                config = JsonSerializer.Deserialize<CourseProfilesConfig>(json, JsonOptions);
            }
            catch (JsonException ex)
            {
                PluginLog.Warn($"配置文件解析失败，将备份并使用默认配置: {ex.Message}");
                BackupCorruptFile("JSON 解析失败");
                return new CourseProfilesConfig();
            }
            catch (NotSupportedException ex)
            {
                PluginLog.Warn($"配置文件结构不受支持，将备份并使用默认配置: {ex.Message}");
                BackupCorruptFile("结构不受支持");
                return new CourseProfilesConfig();
            }

            if (config == null)
            {
                PluginLog.Warn("配置文件反序列化结果为空，将备份并使用默认配置");
                BackupCorruptFile("反序列化结果为空");
                return new CourseProfilesConfig();
            }

            return config.Normalize();
        }
        catch (Exception ex)
        {
            PluginLog.Error("读取配置文件失败，使用默认配置", ex);
            return new CourseProfilesConfig();
        }
    }

    private void BackupCorruptFile(string reason)
    {
        try
        {
            if (!File.Exists(_filePath)) return;
            var backupPath = $"{_filePath}.corrupt.{DateTime.Now:yyyyMMddHHmmss}.bak";
            File.Copy(_filePath, backupPath, overwrite: true);
            PluginLog.Warn($"已备份损坏的配置文件（{reason}）到 {backupPath}");
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"备份损坏的配置文件失败: {ex.Message}");
        }
    }

    private void SaveInternal()
    {
        Exception? failure = null;
        var saved = false;

        // 先在锁内完成归一化与序列化（后台定时器线程不直接读取 UI 正在修改的模型），
        // 再在写锁内落盘，避免与 UI 线程修改 Config 产生数据竞争。
        string? json = null;
        try
        {
            lock (SyncRoot)
            {
                Config.Normalize();
                json = JsonSerializer.Serialize(Config, JsonOptions);
            }
        }
        catch (Exception ex)
        {
            failure = ex;
            PluginLog.Error("序列化配置文件失败", ex);
        }

        if (json != null)
        {
            lock (_writeLock)
            {
                string? tempPath = null;
                try
                {
                    Directory.CreateDirectory(_configFolder);
                    tempPath = Path.Combine(_configFolder, $"{FileName}.tmp-{Guid.NewGuid():N}");
                    File.WriteAllText(tempPath, json, new UTF8Encoding(false));
                    File.Move(tempPath, _filePath, overwrite: true);
                    tempPath = null;
                    saved = true;
                }
                catch (Exception ex)
                {
                    failure = ex;
                    PluginLog.Error("保存配置文件失败", ex);
                    if (!string.IsNullOrEmpty(tempPath))
                    {
                        try
                        {
                            if (File.Exists(tempPath)) File.Delete(tempPath);
                        }
                        catch
                        {
                            // 清理临时文件失败不影响主流程
                        }
                    }
                }
            }
        }

        if (saved)
        {
            var handlers = Saved;
            if (handlers != null)
            {
                foreach (EventHandler handler in handlers.GetInvocationList())
                {
                    try
                    {
                        handler(this, EventArgs.Empty);
                    }
                    catch (Exception ex)
                    {
                        PluginLog.Error("配置保存事件处理失败", ex);
                    }
                }
            }
            return;
        }

        if (failure != null)
        {
            var handlers = SaveFailed;
            if (handlers != null)
            {
                foreach (EventHandler<Exception> handler in handlers.GetInvocationList())
                {
                    try
                    {
                        handler(this, failure);
                    }
                    catch (Exception ex)
                    {
                        PluginLog.Error("配置保存失败事件处理失败", ex);
                    }
                }
            }
        }
    }

    /// <summary>深拷贝配置（供后台线程读取的独立快照，调用方需已持有 <see cref="SyncRoot"/>）</summary>
    private static CourseProfilesConfig CloneConfig(CourseProfilesConfig source)
    {
        var clone = new CourseProfilesConfig
        {
            SchemaVersion = source.SchemaVersion,
            Enabled = source.Enabled,
            Global = new GlobalProfileSettings
            {
                Enabled = source.Global?.Enabled ?? true,
                Profile = (source.Global?.Profile ?? new CourseProfile()).Clone()
            },
            Courses = new Dictionary<string, CourseProfileEntry>(StringComparer.Ordinal)
        };
        if (source.Courses != null)
        {
            foreach (var pair in source.Courses)
            {
                var entry = pair.Value;
                clone.Courses[pair.Key] = new CourseProfileEntry
                {
                    SubjectName = entry?.SubjectName ?? "",
                    Enabled = entry?.Enabled ?? false,
                    Profile = entry?.Profile?.Clone()
                };
            }
        }
        return clone;
    }
}
