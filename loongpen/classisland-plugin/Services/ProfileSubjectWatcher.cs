using System.Collections.Specialized;
using System.ComponentModel;
using ClassIsland.Shared.Models.Profile;
using Loongpen.ClassIsland.CourseCollab.Helpers;

namespace Loongpen.ClassIsland.CourseCollab.Services;

/// <summary>
/// 观察 ClassIsland 档案中的科目集合与科目名称变化。
/// 订阅 <c>Profile.Subjects</c> 的集合变更事件以及每个 <see cref="Subject"/> 的
/// <see cref="Subject.Name"/> 属性变更，确保科目改名、增删或替换都能及时通知调用方
/// （仅订阅 Profile.PropertyChanged 无法观测到子项变化）。
/// </summary>
internal sealed class ProfileSubjectWatcher : IDisposable
{
    private readonly HashSet<Subject> _watchedSubjects = new();
    private Profile? _profile;
    private INotifyCollectionChanged? _subjectCollection;
    private bool _disposed;

    /// <summary>科目集合或任一科目名称发生变化时触发</summary>
    public event EventHandler? Changed;

    /// <summary>重新对齐当前档案的科目集合/科目属性订阅（幂等）</summary>
    public void AttachProfile(Profile? profile)
    {
        if (_disposed) return;
        if (!ReferenceEquals(_profile, profile))
        {
            DetachSubjects();
            _profile = profile;
        }
        AttachSubjectCollection();
    }

    private void AttachSubjectCollection()
    {
        var subjects = _profile?.Subjects;
        var notifier = subjects as INotifyCollectionChanged;
        if (!ReferenceEquals(_subjectCollection, notifier))
        {
            if (_subjectCollection != null)
            {
                _subjectCollection.CollectionChanged -= OnSubjectsCollectionChanged;
            }
            _subjectCollection = notifier;
            if (_subjectCollection != null)
            {
                _subjectCollection.CollectionChanged += OnSubjectsCollectionChanged;
            }
        }
        ResyncSubjectSubscriptions(subjects);
    }

    private void DetachSubjects()
    {
        if (_subjectCollection != null)
        {
            _subjectCollection.CollectionChanged -= OnSubjectsCollectionChanged;
            _subjectCollection = null;
        }
        foreach (var subject in _watchedSubjects)
        {
            subject.PropertyChanged -= OnSubjectPropertyChanged;
        }
        _watchedSubjects.Clear();
    }

    private void OnSubjectsCollectionChanged(object? sender, NotifyCollectionChangedEventArgs e)
    {
        if (_disposed) return;
        ResyncSubjectSubscriptions();
        RaiseChanged();
    }

    private void OnSubjectPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (_disposed) return;
        // 课程键/展示只依赖 Name；空名称视为全部属性变化
        if (!string.IsNullOrEmpty(e.PropertyName)
            && !string.Equals(e.PropertyName, nameof(Subject.Name), StringComparison.Ordinal))
        {
            return;
        }
        RaiseChanged();
    }

    private void ResyncSubjectSubscriptions(
        IEnumerable<KeyValuePair<Guid, Subject>>? subjects = null)
    {
        subjects ??= _profile?.Subjects;
        var current = new HashSet<Subject>();
        if (subjects != null)
        {
            try
            {
                foreach (var pair in subjects)
                {
                    if (pair.Value != null)
                    {
                        current.Add(pair.Value);
                    }
                }
            }
            catch (Exception ex)
            {
                // 字典正在被其它线程修改：保留现有订阅，等待下一次事件再对齐
                PluginLog.Warn($"对齐科目事件订阅失败: {ex.Message}");
                return;
            }
        }

        foreach (var subject in _watchedSubjects.ToList())
        {
            if (!current.Contains(subject))
            {
                subject.PropertyChanged -= OnSubjectPropertyChanged;
                _watchedSubjects.Remove(subject);
            }
        }
        foreach (var subject in current)
        {
            if (_watchedSubjects.Add(subject))
            {
                subject.PropertyChanged += OnSubjectPropertyChanged;
            }
        }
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
                PluginLog.Error("科目变化事件处理失败", ex);
            }
        }
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        DetachSubjects();
        _profile = null;
    }
}
