using System.ComponentModel;
using ClassIsland.Core.Abstractions.Services;
using ClassIsland.Shared.Enums;
using ClassIsland.Shared.Models.Profile;
using Loongpen.ClassIsland.CourseCollab.Abstractions;
using Loongpen.ClassIsland.CourseCollab.Helpers;

namespace Loongpen.ClassIsland.CourseCollab.Services;

/// <summary>
/// <see cref="ICurrentSubjectProvider"/> 的适配器实现：包装 ClassIsland 的
/// <see cref="ILessonsService"/> 与 <see cref="IProfileService"/>，聚合课程与科目变化事件。
/// </summary>
public sealed class CurrentSubjectFromLessonsProvider : ICurrentSubjectProvider, IDisposable
{
    private static readonly HashSet<string> WatchedProperties = new(StringComparer.Ordinal)
    {
        nameof(ILessonsService.CurrentSubject),
        nameof(ILessonsService.CurrentState),
        nameof(ILessonsService.CurrentClassPlan),
        nameof(ILessonsService.IsClassPlanLoaded),
        nameof(ILessonsService.IsClassPlanEnabled)
    };

    private readonly ILessonsService _lessons;
    private readonly IProfileService? _profile;
    private readonly INotifyPropertyChanged? _profileNotifier;
    private readonly ProfileSubjectWatcher _subjectWatcher = new();
    private Profile? _watchedProfile;
    private bool _disposed;

    public CurrentSubjectFromLessonsProvider(ILessonsService lessonsService, IProfileService? profileService)
    {
        _lessons = lessonsService ?? throw new ArgumentNullException(nameof(lessonsService));
        _profile = profileService;

        _lessons.OnClass += OnLessonsEvent;
        _lessons.OnBreakingTime += OnLessonsEvent;
        _lessons.OnAfterSchool += OnLessonsEvent;
        _lessons.CurrentTimeStateChanged += OnLessonsEvent;
        _lessons.PropertyChanged += OnLessonsPropertyChanged;

        // 档案可能在插件启动后才异步加载/切换：订阅服务与当前档案的属性变化，
        // 让设置页与课程状态服务及时感知科目字典变化。
        _profileNotifier = profileService as INotifyPropertyChanged;
        if (_profileNotifier != null)
        {
            _profileNotifier.PropertyChanged += OnProfileServicePropertyChanged;
        }
        _subjectWatcher.Changed += OnSubjectWatcherChanged;
        AttachProfile(_profile?.Profile);
    }

    /// <inheritdoc />
    public Subject? CurrentSubject => _lessons.CurrentSubject;

    /// <inheritdoc />
    public TimeState CurrentState => _lessons.CurrentState;

    /// <inheritdoc />
    public bool IsClassPlanLoaded => _lessons.IsClassPlanLoaded;

    /// <inheritdoc />
    public bool IsClassPlanEnabled => _lessons.IsClassPlanEnabled;

    /// <inheritdoc />
    public IReadOnlyDictionary<Guid, Subject>? Subjects
    {
        get
        {
            try
            {
                var subjects = _profile?.Profile?.Subjects;
                if (subjects == null) return null;
                // 复制快照，避免调用方遍历期间档案被修改
                var snapshot = new Dictionary<Guid, Subject>();
                foreach (var pair in subjects)
                {
                    if (pair.Value != null)
                    {
                        snapshot[pair.Key] = pair.Value;
                    }
                }
                return snapshot;
            }
            catch (Exception ex)
            {
                PluginLog.Warn($"读取科目字典失败: {ex.Message}");
                return null;
            }
        }
    }

    /// <inheritdoc />
    public event EventHandler? Changed;

    private void OnLessonsEvent(object? sender, EventArgs e)
    {
        if (_disposed) return;
        RaiseChanged();
    }

    private void OnLessonsPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (_disposed) return;
        // PropertyName 为空表示“所有属性均已变化”，必须视为有效变化
        if (!string.IsNullOrEmpty(e.PropertyName) && !WatchedProperties.Contains(e.PropertyName)) return;
        RaiseChanged();
    }

    private void OnProfileServicePropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (_disposed) return;
        if (!string.IsNullOrEmpty(e.PropertyName) && !string.Equals(e.PropertyName, "Profile", StringComparison.Ordinal))
        {
            return;
        }
        AttachProfile(_profile?.Profile);
        RaiseChanged();
    }

    private void OnProfilePropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (_disposed) return;
        // 空名称为全量变化；Subjects 变化意味着课程键解析结果可能改变
        if (!string.IsNullOrEmpty(e.PropertyName) && !string.Equals(e.PropertyName, "Subjects", StringComparison.Ordinal))
        {
            return;
        }
        // Subjects 字典本身可能被替换：重新对齐字典/科目事件订阅
        _subjectWatcher.AttachProfile(_watchedProfile);
        RaiseChanged();
    }

    private void OnSubjectWatcherChanged(object? sender, EventArgs e)
    {
        if (_disposed) return;
        RaiseChanged();
    }

    private void RaiseChanged()
    {
        var handlers = Changed;
        if (handlers == null) return;
        foreach (EventHandler handler in handlers.GetInvocationList())
        {
            try
            {
                handler(this, EventArgs.Empty);
            }
            catch (Exception ex)
            {
                PluginLog.Error("课程来源变化事件处理失败", ex);
            }
        }
    }

    private void AttachProfile(Profile? profile)
    {
        if (!ReferenceEquals(_watchedProfile, profile))
        {
            if (_watchedProfile != null)
            {
                _watchedProfile.PropertyChanged -= OnProfilePropertyChanged;
            }
            _watchedProfile = profile;
            if (_watchedProfile != null)
            {
                _watchedProfile.PropertyChanged += OnProfilePropertyChanged;
            }
        }
        // 不论档案引用是否变化都重新对齐科目集合/科目属性订阅（幂等）
        _subjectWatcher.AttachProfile(_watchedProfile);
    }

    /// <summary>退订全部来源事件</summary>
    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;

        _lessons.OnClass -= OnLessonsEvent;
        _lessons.OnBreakingTime -= OnLessonsEvent;
        _lessons.OnAfterSchool -= OnLessonsEvent;
        _lessons.CurrentTimeStateChanged -= OnLessonsEvent;
        _lessons.PropertyChanged -= OnLessonsPropertyChanged;
        if (_profileNotifier != null)
        {
            _profileNotifier.PropertyChanged -= OnProfileServicePropertyChanged;
        }
        _subjectWatcher.Changed -= OnSubjectWatcherChanged;
        _subjectWatcher.Dispose();
        AttachProfile(null);
    }
}
