using ClassIsland.Shared.Models.Profile;
using Loongpen.ClassIsland.CourseCollab.Helpers;
using Loongpen.ClassIsland.CourseCollab.Services;
using Xunit;

namespace Loongpen.ClassIsland.CourseCollab.Tests;

public class ProfileSubjectWatcherTests
{
    [Fact]
    public void 科目改名应自动触发变更()
    {
        var profile = new Profile();
        var math = new Subject { Name = "数学" };
        var guid = Guid.NewGuid();
        profile.Subjects[guid] = math;
        using var watcher = new ProfileSubjectWatcher();
        watcher.AttachProfile(profile);
        var changes = 0;
        watcher.Changed += (_, _) => Interlocked.Increment(ref changes);

        math.Name = "高等数学";

        Assert.True(changes >= 1, "科目改名应触发 Changed 事件");
    }

    [Fact]
    public void 科目字典增删应自动触发变更()
    {
        var profile = new Profile();
        var math = new Subject { Name = "数学" };
        var guid = Guid.NewGuid();
        using var watcher = new ProfileSubjectWatcher();
        watcher.AttachProfile(profile);
        var changes = 0;
        watcher.Changed += (_, _) => Interlocked.Increment(ref changes);

        profile.Subjects[guid] = math;
        Assert.True(changes >= 1, "新增科目应触发 Changed 事件");

        changes = 0;
        profile.Subjects.Remove(guid);
        Assert.True(changes >= 1, "移除科目应触发 Changed 事件");
    }

    [Fact]
    public void 切换档案后应跟踪新档案的科目变化()
    {
        var first = new Profile();
        var second = new Profile();
        var oldSubject = new Subject { Name = "数学" };
        var newSubject = new Subject { Name = "物理" };
        first.Subjects[Guid.NewGuid()] = oldSubject;
        second.Subjects[Guid.NewGuid()] = newSubject;
        using var watcher = new ProfileSubjectWatcher();
        watcher.AttachProfile(first);
        var changes = 0;
        watcher.Changed += (_, _) => Interlocked.Increment(ref changes);

        watcher.AttachProfile(second);
        oldSubject.Name = "旧档案改名";
        Assert.Equal(0, changes);

        newSubject.Name = "大学物理";
        Assert.True(changes >= 1, "切换档案后应跟踪新档案科目改名");
    }

    [Fact]
    public void 释放后不再响应科目变化()
    {
        var profile = new Profile();
        var math = new Subject { Name = "数学" };
        var guid = Guid.NewGuid();
        profile.Subjects[guid] = math;
        var watcher = new ProfileSubjectWatcher();
        watcher.AttachProfile(profile);
        var changes = 0;
        watcher.Changed += (_, _) => Interlocked.Increment(ref changes);

        watcher.Dispose();
        math.Name = "改名";
        profile.Subjects.Remove(guid);

        Assert.Equal(0, changes);
    }
}

public class CollabSocketPathPriorityTests
{
    [Fact]
    public void 套接字路径应优先使用注入的HOME而非真实用户目录()
    {
        var values = new Dictionary<string, string?>
        {
            [CollabSocketPath.SocketPathEnvVar] = null,
            ["XDG_RUNTIME_DIR"] = null,
            ["XDG_CACHE_HOME"] = null,
            ["HOME"] = "/tmp/lp-home-a",
            ["USERPROFILE"] = null
        };
        var path = CollabSocketPath.Resolve(
            name => values.TryGetValue(name, out var value) ? value : null);
        Assert.Equal(Path.Combine("/tmp/lp-home-a", ".cache", "loongpen", "classisland.sock"), path);
    }

    [Fact]
    public void 套接字路径在无HOME时应回退USERPROFILE()
    {
        var values = new Dictionary<string, string?>
        {
            [CollabSocketPath.SocketPathEnvVar] = null,
            ["XDG_RUNTIME_DIR"] = null,
            ["XDG_CACHE_HOME"] = null,
            ["HOME"] = null,
            ["USERPROFILE"] = "/tmp/lp-home-b"
        };
        var path = CollabSocketPath.Resolve(
            name => values.TryGetValue(name, out var value) ? value : null);
        Assert.Equal(Path.Combine("/tmp/lp-home-b", ".cache", "loongpen", "classisland.sock"), path);
    }
}
