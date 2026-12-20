using ClassIsland.Shared.Enums;
using Loongpen.ClassIsland.CourseCollab.Abstractions;
using Loongpen.ClassIsland.CourseCollab.Helpers;
using Loongpen.ClassIsland.CourseCollab.Models;

namespace Loongpen.ClassIsland.CourseCollab.Services;

/// <summary>
/// 课程状态服务实现：聚合 <see cref="ICurrentSubjectProvider"/> 的变化事件，经防抖后生成稳定的课程快照；
/// 仅当状态 / 课程键 / 课程名发生变化时才发布 <see cref="StateChanged"/>。
/// </summary>
public sealed class CourseStateService : ICourseStateService, IDisposable
{
    /// <summary>默认防抖时长</summary>
    public static readonly TimeSpan DefaultDebounce = TimeSpan.FromMilliseconds(300);

    private readonly ICurrentSubjectProvider _provider;
    private readonly Func<bool> _isCollabEnabled;
    private readonly TimeSpan _debounce;
    private readonly object _gate = new();

    private CourseSnapshot _current = new()
    {
        State = CourseStateKind.Disabled,
        CourseKey = "",
        CourseName = "",
        UpdatedAt = DateTimeOffset.UtcNow
    };
    private Timer? _debounceTimer;
    private bool _started;
    private bool _disposed;

    /// <inheritdoc />
    public event EventHandler<CourseSnapshot>? StateChanged;

    /// <inheritdoc />
    public CourseSnapshot Current
    {
        get
        {
            lock (_gate)
            {
                return _current;
            }
        }
    }

    /// <param name="provider">课程来源提供者</param>
    /// <param name="isCollabEnabled">读取协作总开关（每次计算状态时调用，支持热更新）</param>
    /// <param name="debounce">防抖时长，默认 300ms</param>
    public CourseStateService(ICurrentSubjectProvider provider, Func<bool> isCollabEnabled, TimeSpan? debounce = null)
    {
        _provider = provider ?? throw new ArgumentNullException(nameof(provider));
        _isCollabEnabled = isCollabEnabled ?? throw new ArgumentNullException(nameof(isCollabEnabled));
        _debounce = debounce ?? DefaultDebounce;
        if (_debounce < TimeSpan.Zero)
        {
            _debounce = TimeSpan.Zero;
        }
    }

    /// <inheritdoc />
    public void Start()
    {
        CourseSnapshot initial;
        lock (_gate)
        {
            if (_started || _disposed) return;
            _started = true;
            _provider.Changed += OnProviderChanged;
            initial = ComputeSnapshot();
            _current = initial;
        }
        // 首次启动必定通知一次当前快照（即使内容与初始占位相同）
        RaiseStateChanged(initial);
    }

    /// <inheritdoc />
    public void Stop()
    {
        Timer? timer;
        lock (_gate)
        {
            if (!_started) return;
            _started = false;
            timer = _debounceTimer;
            _debounceTimer = null;
        }
        try
        {
            _provider.Changed -= OnProviderChanged;
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"取消课程来源订阅失败: {ex.Message}");
        }
        try
        {
            timer?.Dispose();
        }
        catch
        {
            // 定时器释放失败不影响业务
        }
    }

    /// <inheritdoc />
    public void NotifyConfigChanged()
    {
        ScheduleRecompute();
    }

    /// <summary>停止服务并释放资源</summary>
    public void Dispose()
    {
        Stop();
        lock (_gate)
        {
            _disposed = true;
            _debounceTimer?.Dispose();
            _debounceTimer = null;
        }
    }

    private void OnProviderChanged(object? sender, EventArgs e)
    {
        ScheduleRecompute();
    }

    private void ScheduleRecompute()
    {
        lock (_gate)
        {
            if (!_started || _disposed) return;
            if (_debounceTimer == null)
            {
                _debounceTimer = new Timer(_ => RecomputeFromTimer(), null, Timeout.InfiniteTimeSpan, Timeout.InfiniteTimeSpan);
            }
            _debounceTimer.Change(_debounce, Timeout.InfiniteTimeSpan);
        }
    }

    private void RecomputeFromTimer()
    {
        CourseSnapshot? changed = null;
        lock (_gate)
        {
            if (!_started || _disposed) return;
            var next = ComputeSnapshot();
            if (next.SameContent(_current))
            {
                // 内容未变化：不更新 UpdatedAt，也不重复通知
                return;
            }
            _current = next;
            changed = next;
        }
        if (changed != null)
        {
            RaiseStateChanged(changed);
        }
    }

    private CourseSnapshot ComputeSnapshot()
    {
        try
        {
            if (!SafeIsCollabEnabled())
            {
                return EmptySnapshot(CourseStateKind.Disabled);
            }

            if (!_provider.IsClassPlanLoaded || !_provider.IsClassPlanEnabled)
            {
                return EmptySnapshot(CourseStateKind.NoPlan);
            }

            var timeState = _provider.CurrentState;
            switch (timeState)
            {
                case TimeState.AfterSchool:
                    return EmptySnapshot(CourseStateKind.AfterSchool);

                case TimeState.OnClass:
                {
                    var resolved = CourseKeyResolver.Resolve(_provider.CurrentSubject, _provider.Subjects);
                    if (resolved.HasValue)
                    {
                        return new CourseSnapshot
                        {
                            State = CourseStateKind.Class,
                            CourseKey = resolved.Value.Key,
                            CourseName = resolved.Value.Name,
                            UpdatedAt = DateTimeOffset.UtcNow
                        };
                    }
                    // 上课状态但科目无效（如占位科目 / 名称为空）：按中断处理
                    return EmptySnapshot(CourseStateKind.Breaking);
                }

                case TimeState.Breaking:
                case TimeState.PrepareOnClass:
                    return EmptySnapshot(CourseStateKind.Breaking);

                case TimeState.None:
                default:
                    return EmptySnapshot(CourseStateKind.NoPlan);
            }
        }
        catch (Exception ex)
        {
            PluginLog.Error("计算课程状态失败", ex);
            return EmptySnapshot(CourseStateKind.NoPlan);
        }
    }

    private bool SafeIsCollabEnabled()
    {
        try
        {
            return _isCollabEnabled();
        }
        catch (Exception ex)
        {
            PluginLog.Error("读取协作总开关失败", ex);
            return false;
        }
    }

    private static CourseSnapshot EmptySnapshot(CourseStateKind kind)
    {
        return new CourseSnapshot
        {
            State = kind,
            CourseKey = "",
            CourseName = "",
            UpdatedAt = DateTimeOffset.UtcNow
        };
    }

    private void RaiseStateChanged(CourseSnapshot snapshot)
    {
        var handlers = StateChanged;
        if (handlers == null) return;
        foreach (EventHandler<CourseSnapshot> handler in handlers.GetInvocationList())
        {
            try
            {
                handler(this, snapshot);
            }
            catch (Exception ex)
            {
                PluginLog.Error("课程状态事件处理失败", ex);
            }
        }
    }
}
