using ClassIsland.Shared.Enums;
using ClassIsland.Shared.Models.Profile;
using Loongpen.ClassIsland.CourseCollab.Models;
using Loongpen.ClassIsland.CourseCollab.Services;
using Xunit;

namespace Loongpen.ClassIsland.CourseCollab.Tests;

public class CourseStateServiceTests
{
    private static readonly TimeSpan Debounce = TimeSpan.FromMilliseconds(50);

    private static CourseSnapshot NewClassSnapshot(string key, string name)
    {
        return new CourseSnapshot
        {
            State = CourseStateKind.Class,
            CourseKey = key,
            CourseName = name,
            UpdatedAt = DateTimeOffset.UtcNow
        };
    }

    [Fact]
    public void Start_应同步发布初始课程快照()
    {
        var math = new Subject { Name = "数学" };
        var guid = Guid.NewGuid();
        var provider = new FakeSubjectProvider
        {
            CurrentState = TimeState.OnClass,
            CurrentSubject = math,
            Subjects = new Dictionary<Guid, Subject> { [guid] = math }
        };
        using var service = new CourseStateService(provider, () => true, Debounce);
        var events = new List<CourseSnapshot>();
        service.StateChanged += (_, snapshot) => events.Add(snapshot);

        service.Start();

        Assert.Single(events);
        Assert.Equal(CourseStateKind.Class, service.Current.State);
        Assert.Equal("g:" + guid.ToString("D"), service.Current.CourseKey);
        Assert.Equal("数学", service.Current.CourseName);
        Assert.True(service.Current.UpdatedAt > DateTimeOffset.MinValue);
    }

    [Fact]
    public void 换课时_应在防抖后发出一次变更通知()
    {
        var math = new Subject { Name = "数学" };
        var english = new Subject { Name = "英语" };
        var mathGuid = Guid.NewGuid();
        var englishGuid = Guid.NewGuid();
        var providers = new Dictionary<Guid, Subject> { [mathGuid] = math, [englishGuid] = english };
        var provider = new FakeSubjectProvider
        {
            CurrentState = TimeState.OnClass,
            CurrentSubject = math,
            Subjects = providers
        };
        using var service = new CourseStateService(provider, () => true, Debounce);
        var events = new List<CourseSnapshot>();
        service.StateChanged += (_, snapshot) => events.Add(snapshot);
        service.Start();
        Assert.Single(events);

        provider.CurrentSubject = english;
        provider.RaiseChanged();

        Assert.True(Wait.Until(() => service.Current.CourseName == "英语"));
        Assert.Equal("g:" + englishGuid.ToString("D"), service.Current.CourseKey);
        Assert.Equal(CourseStateKind.Class, service.Current.State);

        Thread.Sleep(200);
        Assert.Equal(2, events.Count);
        Assert.Equal("英语", events[1].CourseName);
    }

    [Fact]
    public void 重复事件不引起重复通知()
    {
        var math = new Subject { Name = "数学" };
        var guid = Guid.NewGuid();
        var provider = new FakeSubjectProvider
        {
            CurrentState = TimeState.OnClass,
            CurrentSubject = math,
            Subjects = new Dictionary<Guid, Subject> { [guid] = math }
        };
        using var service = new CourseStateService(provider, () => true, Debounce);
        var events = new List<CourseSnapshot>();
        service.StateChanged += (_, snapshot) => events.Add(snapshot);
        service.Start();
        var initialUpdatedAt = service.Current.UpdatedAt;

        for (var i = 0; i < 12; i++)
        {
            provider.RaiseChanged();
            Thread.Sleep(5);
        }

        Thread.Sleep(250);

        Assert.Single(events);
        Assert.Equal(initialUpdatedAt, service.Current.UpdatedAt);
    }

    public static IEnumerable<object?[]> 状态映射用例()
    {
        yield return new object?[] { "OnClass_有效科目", TimeState.OnClass, new[] { "数学" }, true, true, true, CourseStateKind.Class, "数学" };
        yield return new object?[] { "OnClass_Breaking占位科目", TimeState.OnClass, new[] { "__breaking" }, true, true, true, CourseStateKind.Breaking, "" };
        yield return new object?[] { "OnClass_Fallback占位科目", TimeState.OnClass, new[] { "__fallback" }, true, true, true, CourseStateKind.Breaking, "" };
        yield return new object?[] { "OnClass_空白名称", TimeState.OnClass, new[] { "   " }, true, true, true, CourseStateKind.Breaking, "" };
        yield return new object?[] { "OnClass_无科目", TimeState.OnClass, null, true, true, true, CourseStateKind.Breaking, "" };
        yield return new object?[] { "Breaking", TimeState.Breaking, null, true, true, true, CourseStateKind.Breaking, "" };
        yield return new object?[] { "PrepareOnClass", TimeState.PrepareOnClass, null, true, true, true, CourseStateKind.Breaking, "" };
        yield return new object?[] { "AfterSchool", TimeState.AfterSchool, null, true, true, true, CourseStateKind.AfterSchool, "" };
        yield return new object?[] { "None", TimeState.None, null, true, true, true, CourseStateKind.NoPlan, "" };
        yield return new object?[] { "课表未加载", TimeState.OnClass, new[] { "数学" }, false, true, true, CourseStateKind.NoPlan, "" };
        yield return new object?[] { "课表未启用", TimeState.OnClass, new[] { "数学" }, true, false, true, CourseStateKind.NoPlan, "" };
        yield return new object?[] { "协作总开关关闭", TimeState.OnClass, new[] { "数学" }, true, true, false, CourseStateKind.Disabled, "" };
    }

    [Theory]
    [MemberData(nameof(状态映射用例))]
    public void 状态映射应符合规则(
        string caseName,
        TimeState timeState,
        string[]? subjectNames,
        bool loaded,
        bool enabled,
        bool collabEnabled,
        CourseStateKind expectedKind,
        string expectedCourseName)
    {
        _ = caseName;
        var provider = new FakeSubjectProvider
        {
            CurrentState = timeState,
            IsClassPlanLoaded = loaded,
            IsClassPlanEnabled = enabled
        };
        if (subjectNames != null)
        {
            var name = subjectNames[0];
            provider.CurrentSubject = name switch
            {
                "__breaking" => Subject.Breaking,
                "__fallback" => Subject.Fallback,
                _ => new Subject { Name = name }
            };
            if (expectedKind == CourseStateKind.Class)
            {
                var subject = provider.CurrentSubject!;
                provider.Subjects = new Dictionary<Guid, Subject> { [Guid.NewGuid()] = subject };
            }
        }

        using var service = new CourseStateService(provider, () => collabEnabled, Debounce);
        service.Start();

        Assert.Equal(expectedKind, service.Current.State);
        Assert.Equal(expectedCourseName, service.Current.CourseName);
        if (expectedKind == CourseStateKind.Class)
        {
            Assert.StartsWith("g:", service.Current.CourseKey);
        }
        else
        {
            Assert.Equal("", service.Current.CourseKey);
            Assert.Equal("", service.Current.CourseName);
        }
    }

    [Fact]
    public void 科目改名后应保留GUID键()
    {
        var math = new Subject { Name = "数学" };
        var guid = Guid.NewGuid();
        var provider = new FakeSubjectProvider
        {
            CurrentState = TimeState.OnClass,
            CurrentSubject = math,
            Subjects = new Dictionary<Guid, Subject> { [guid] = math }
        };
        using var service = new CourseStateService(provider, () => true, Debounce);
        service.Start();
        Assert.Equal("g:" + guid.ToString("D"), service.Current.CourseKey);

        math.Name = "高等数学";
        provider.RaiseChanged();

        Assert.True(Wait.Until(() => service.Current.CourseName == "高等数学"));
        Assert.Equal("g:" + guid.ToString("D"), service.Current.CourseKey);
    }

    [Fact]
    public void 科目实例更换但名称匹配时_应回退解析到档案GUID()
    {
        var fromProfile = new Subject { Name = "数学" };
        var guid = Guid.NewGuid();
        var provider = new FakeSubjectProvider
        {
            CurrentState = TimeState.OnClass,
            CurrentSubject = new Subject { Name = "数学" },
            Subjects = new Dictionary<Guid, Subject> { [guid] = fromProfile }
        };
        using var service = new CourseStateService(provider, () => true, Debounce);
        service.Start();

        Assert.Equal(CourseStateKind.Class, service.Current.State);
        Assert.Equal("g:" + guid.ToString("D"), service.Current.CourseKey);
    }

    [Fact]
    public void 无档案科目时_应回退为规范化名称键()
    {
        var provider = new FakeSubjectProvider
        {
            CurrentState = TimeState.OnClass,
            CurrentSubject = new Subject { Name = "  ＡＢＣ   数学 " },
            Subjects = null
        };
        using var service = new CourseStateService(provider, () => true, Debounce);
        service.Start();

        Assert.Equal(CourseStateKind.Class, service.Current.State);
        Assert.Equal("n:abc 数学", service.Current.CourseKey);
        Assert.Equal("ＡＢＣ   数学", service.Current.CourseName);
    }

    [Fact]
    public void 课间与放学应清空课程信息()
    {
        var math = new Subject { Name = "数学" };
        var guid = Guid.NewGuid();
        var provider = new FakeSubjectProvider
        {
            CurrentState = TimeState.OnClass,
            CurrentSubject = math,
            Subjects = new Dictionary<Guid, Subject> { [guid] = math }
        };
        using var service = new CourseStateService(provider, () => true, Debounce);
        service.Start();
        Assert.Equal(CourseStateKind.Class, service.Current.State);

        provider.CurrentState = TimeState.Breaking;
        provider.CurrentSubject = Subject.Breaking;
        provider.RaiseChanged();
        Assert.True(Wait.Until(() => service.Current.State == CourseStateKind.Breaking));
        Assert.Equal("", service.Current.CourseKey);
        Assert.Equal("", service.Current.CourseName);

        provider.CurrentState = TimeState.AfterSchool;
        provider.RaiseChanged();
        Assert.True(Wait.Until(() => service.Current.State == CourseStateKind.AfterSchool));
        Assert.Equal("", service.Current.CourseKey);

        provider.IsClassPlanLoaded = false;
        provider.RaiseChanged();
        Assert.True(Wait.Until(() => service.Current.State == CourseStateKind.NoPlan));
        Assert.Equal("", service.Current.CourseKey);
    }

    [Fact]
    public void NotifyConfigChanged_应重新计算总开关状态()
    {
        var math = new Subject { Name = "数学" };
        var guid = Guid.NewGuid();
        var collabEnabled = false;
        var provider = new FakeSubjectProvider
        {
            CurrentState = TimeState.OnClass,
            CurrentSubject = math,
            Subjects = new Dictionary<Guid, Subject> { [guid] = math }
        };
        using var service = new CourseStateService(provider, () => collabEnabled, Debounce);
        var events = new List<CourseSnapshot>();
        service.StateChanged += (_, snapshot) => events.Add(snapshot);
        service.Start();
        Assert.Equal(CourseStateKind.Disabled, service.Current.State);
        Assert.Equal("", service.Current.CourseKey);

        collabEnabled = true;
        service.NotifyConfigChanged();
        Assert.True(Wait.Until(() => service.Current.State == CourseStateKind.Class));
        Assert.Equal("数学", service.Current.CourseName);

        collabEnabled = false;
        service.NotifyConfigChanged();
        Assert.True(Wait.Until(() => service.Current.State == CourseStateKind.Disabled));
        Assert.Equal("", service.Current.CourseKey);
        Assert.Equal("", service.Current.CourseName);
        Assert.True(events.Count >= 3);
    }

    [Fact]
    public void Stop_后不再响应变化也不再通知()
    {
        var math = new Subject { Name = "数学" };
        var guid = Guid.NewGuid();
        var provider = new FakeSubjectProvider
        {
            CurrentState = TimeState.OnClass,
            CurrentSubject = math,
            Subjects = new Dictionary<Guid, Subject> { [guid] = math }
        };
        using var service = new CourseStateService(provider, () => true, Debounce);
        var events = new List<CourseSnapshot>();
        service.StateChanged += (_, snapshot) => events.Add(snapshot);
        service.Start();

        service.Stop();
        service.Stop();

        provider.CurrentState = TimeState.AfterSchool;
        provider.CurrentSubject = Subject.Breaking;
        provider.RaiseChanged();
        _ = Task.Run(async () =>
        {
            await Task.Delay(10);
            provider.RaiseChanged();
        });

        Thread.Sleep(250);

        Assert.Single(events);
        Assert.Equal(CourseStateKind.Class, service.Current.State);
        Assert.Equal("数学", service.Current.CourseName);
    }

    [Fact]
    public void 首次状态为Disabled时_Start仍通知一次当前值()
    {
        var provider = new FakeSubjectProvider { CurrentState = TimeState.None, IsClassPlanLoaded = false };
        using var service = new CourseStateService(provider, () => false, Debounce);
        var events = new List<CourseSnapshot>();
        service.StateChanged += (_, snapshot) => events.Add(snapshot);

        service.Start();

        Assert.Single(events);
        Assert.Equal(CourseStateKind.Disabled, events[0].State);
        Assert.Equal(CourseStateKind.Disabled, service.Current.State);
    }
}
