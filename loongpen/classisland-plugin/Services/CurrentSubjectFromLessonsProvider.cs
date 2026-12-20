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
    private bool _disposed;

    public CurrentSubjectFromLessonsProvider(ILessonsService lessonsService, IProfileService profileService)
    {
        _lessons = lessonsService ?? throw new ArgumentNullException(nameof(lessonsService));
        _profile = profileService;

        _lessons.OnClass += OnLessonsEvent;
        _lessons.OnBreakingTime += OnLessonsEvent;
        _lessons.OnAfterSchool += OnLessonsEvent;
        _lessons.CurrentTimeStateChanged += OnLessonsEvent;
        _lessons.PropertyChanged += OnLessonsPropertyChanged;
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
        Changed?.Invoke(this, EventArgs.Empty);
    }

    private void OnLessonsPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (_disposed) return;
        if (string.IsNullOrEmpty(e.PropertyName)) return;
        if (!WatchedProperties.Contains(e.PropertyName)) return;
        Changed?.Invoke(this, EventArgs.Empty);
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
    }
}
