using System.Diagnostics;
using System.Text.Json;
using Loongpen.ClassIsland.CourseCollab.Models;
using Loongpen.ClassIsland.CourseCollab.Services;
using Xunit;

namespace Loongpen.ClassIsland.CourseCollab.Tests;

public class CollabPublisherTests
{
    private sealed record ParsedMessage(
        int V,
        long Revision,
        string State,
        string CourseKey,
        string CourseName,
        bool HasNextProfile,
        string? Mode,
        int? PenWidth,
        bool? Collapsed,
        string? PenColor,
        int? EraserSize,
        string? SentAt);

    private static ParsedMessage Parse(string json)
    {
        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        var next = root.GetProperty("nextProfile");
        var hasProfile = next.ValueKind == JsonValueKind.Object;
        return new ParsedMessage(
            root.GetProperty("v").GetInt32(),
            root.GetProperty("revision").GetInt64(),
            root.GetProperty("state").GetString() ?? "",
            root.GetProperty("courseKey").GetString() ?? "",
            root.GetProperty("courseName").GetString() ?? "",
            hasProfile,
            hasProfile ? next.GetProperty("mode").GetString() : null,
            hasProfile ? next.GetProperty("penWidth").GetInt32() : null,
            hasProfile ? next.GetProperty("collapsed").GetBoolean() : null,
            hasProfile ? next.GetProperty("penColor").GetString() : null,
            hasProfile ? next.GetProperty("eraserSize").GetInt32() : null,
            root.GetProperty("sentAt").GetString());
    }

    private static CourseSnapshot ClassSnapshot(string key, string name)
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
    public void 初始状态应为尚未发送()
    {
        using var temp = new TempDir();
        using var store = new CourseProfileStore(temp.Combine("config"));
        var state = new FakeCourseStateService();
        using var publisher = new CollabPublisher(store, state, temp.Combine("none.sock"));

        Assert.False(publisher.Status.Connected);
        Assert.Equal("尚未发送", publisher.Status.LastResultText);
        Assert.Equal(0, publisher.Status.Revision);
        Assert.Null(publisher.Status.LastSentAt);
        Assert.Null(publisher.Status.Snapshot);
        Assert.True(publisher.Status.Enabled);
        Assert.Equal(temp.Combine("none.sock"), publisher.SocketPath);
    }

    [Fact]
    public void 发送成功_应收到行分隔JSON并更新状态()
    {
        using var temp = new TempDir();
        var socketPath = temp.Combine("s.sock");
        using var server = new TestUnixSocketServer(socketPath);
        using var store = new CourseProfileStore(temp.Combine("config"));
        var key = "g:" + Guid.NewGuid().ToString("D");
        store.Config.Courses[key] = new CourseProfileEntry
        {
            SubjectName = "数学",
            Enabled = true,
            Profile = new CourseProfile
            {
                Collapsed = true,
                Mode = "pen",
                PenKind = "hard",
                PenWidth = 8,
                PenColor = "red",
                EraserSize = 64
            }
        };
        var state = new FakeCourseStateService();
        state.SetSilent(ClassSnapshot(key, "数学"));
        using var publisher = new CollabPublisher(
            store,
            state,
            socketPath,
            TimeSpan.FromSeconds(30),
            TimeSpan.FromMilliseconds(50),
            TimeSpan.FromMilliseconds(100));
        var statuses = new List<CollabPublishStatus>();
        publisher.StatusChanged += (_, s) =>
        {
            lock (statuses) statuses.Add(s);
        };

        publisher.Start();

        Assert.True(server.WaitForCount(1, 3000));
        Assert.True(Wait.Until(() => publisher.Status.Connected && publisher.Status.LastResultText == "已发送", 3000));

        var message = Parse(server.Snapshot()[0]);
        Assert.Equal(1, message.V);
        Assert.Equal(1, message.Revision);
        Assert.Equal("class", message.State);
        Assert.Equal(key, message.CourseKey);
        Assert.Equal("数学", message.CourseName);
        Assert.True(message.HasNextProfile);
        Assert.True(message.Collapsed);
        Assert.Equal("pen", message.Mode);
        Assert.Equal(8, message.PenWidth);
        Assert.Equal("red", message.PenColor);
        Assert.Equal(64, message.EraserSize);
        Assert.NotNull(message.SentAt);
        Assert.Matches(@"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z$", message.SentAt!);

        var status = publisher.Status;
        Assert.True(status.Enabled);
        Assert.True(status.Connected);
        Assert.Equal(1, status.Revision);
        Assert.NotNull(status.LastSentAt);
        Assert.NotNull(status.Snapshot);
        Assert.Equal("数学", status.Snapshot!.CourseName);
        Assert.Equal(key, status.Snapshot.CourseKey);
        Assert.NotEmpty(statuses);
        Assert.Contains(statuses, s => s.Connected && s.LastResultText == "已发送");
    }

    [Fact]
    public void 课程变化应递增Revision_心跳与重复请求保持同版本()
    {
        using var temp = new TempDir();
        var socketPath = temp.Combine("s.sock");
        using var server = new TestUnixSocketServer(socketPath);
        using var store = new CourseProfileStore(temp.Combine("config"));
        var key = "g:math";
        store.Config.Courses[key] = new CourseProfileEntry
        {
            SubjectName = "数学",
            Enabled = true,
            Profile = new CourseProfile { Mode = "pen", PenWidth = 8, PenColor = "red" }
        };
        var state = new FakeCourseStateService();
        state.SetSilent(ClassSnapshot(key, "数学"));
        using var publisher = new CollabPublisher(
            store,
            state,
            socketPath,
            TimeSpan.FromMilliseconds(150),
            TimeSpan.FromMilliseconds(50),
            TimeSpan.FromMilliseconds(150));

        publisher.Start();

        Assert.True(server.WaitForCount(1, 3000));
        Assert.True(Wait.Until(() => publisher.Status.Connected, 2000));
        var first = Parse(server.Snapshot()[0]);
        Assert.Equal(1, first.Revision);
        Assert.Equal("数学", first.CourseName);
        Assert.Equal("pen", first.Mode);

        // 手动请求重发：内容未变，版本号不变
        publisher.RequestResend();
        Assert.True(server.WaitForCount(2, 3000));
        var second = Parse(server.Snapshot()[1]);
        Assert.Equal(1, second.Revision);
        Assert.Equal("数学", second.CourseName);

        // 心跳重发：仍为同版本
        Assert.True(server.WaitForCount(3, 3000));
        var third = Parse(server.Snapshot()[2]);
        Assert.Equal(1, third.Revision);

        // 课程变化：负载内容变化，版本号递增
        state.Raise(ClassSnapshot(key, "物理"));
        Assert.True(Wait.Until(() => server.Snapshot().Any(m => Parse(m).CourseName == "物理"), 3000));
        var changedText = server.Snapshot().First(m => Parse(m).CourseName == "物理");
        var changed = Parse(changedText);
        Assert.Equal(2, changed.Revision);
        Assert.Equal("物理", changed.CourseName);
        Assert.Equal("class", changed.State);
        // 新负载后续重发（心跳/重发）保持版本 2
        Assert.True(Wait.Until(() => server.Snapshot().Count(m => Parse(m).CourseName == "物理") >= 2, 3000));
        Assert.All(
            server.Snapshot().Where(m => Parse(m).CourseName == "物理").Select(Parse),
            m => Assert.Equal(2, m.Revision));
    }

    [Fact]
    public void 断线重连后应立即补发最新快照()
    {
        using var temp = new TempDir();
        var socketPath = temp.Combine("sock.sock");
        using var store = new CourseProfileStore(temp.Combine("config"));
        store.Config.Courses["n:数学"] = new CourseProfileEntry
        {
            SubjectName = "数学",
            Enabled = true,
            Profile = new CourseProfile { Mode = "pen", PenWidth = 6, PenColor = "red" }
        };
        var state = new FakeCourseStateService();
        state.SetSilent(ClassSnapshot("n:数学", "数学"));
        using var publisher = new CollabPublisher(
            store,
            state,
            socketPath,
            TimeSpan.FromSeconds(30),
            TimeSpan.FromMilliseconds(80),
            TimeSpan.FromMilliseconds(150));

        publisher.Start();

        // loongpen 尚未启动：套接字文件不存在
        Assert.True(Wait.Until(() => publisher.Status.LastResultText == "未连接", 3000));
        Assert.False(publisher.Status.Connected);

        var server = new TestUnixSocketServer(socketPath);
        try
        {
            Assert.True(server.WaitForCount(1, 3000));
            Assert.True(Wait.Until(() => publisher.Status.Connected, 3000));
            var first = Parse(server.Snapshot()[0]);
            Assert.Equal(1, first.Revision);
            Assert.Equal("class", first.State);
            Assert.Equal("数学", first.CourseName);
            Assert.Equal(6, first.PenWidth);
        }
        finally
        {
            server.Dispose();
        }

        // 服务端下线后切换为课间：发送失败进入退避
        state.Raise(new CourseSnapshot
        {
            State = CourseStateKind.Breaking,
            CourseKey = "",
            CourseName = "",
            UpdatedAt = DateTimeOffset.UtcNow
        });
        Assert.True(Wait.Until(() => !publisher.Status.Connected, 3000));
        Assert.True(publisher.Status.LastResultText == "未连接" || publisher.Status.LastResultText == "发送失败");

        // 服务端恢复：立即补发最新（课间）快照，版本递增
        using var server2 = new TestUnixSocketServer(socketPath);
        Assert.True(server2.WaitForCount(1, 3000));
        Assert.True(Wait.Until(() => publisher.Status.Connected, 3000));
        var second = Parse(server2.Snapshot()[0]);
        Assert.Equal(2, second.Revision);
        Assert.Equal("breaking", second.State);
        Assert.Equal("", second.CourseKey);
        Assert.Equal("", second.CourseName);
        // 非上课状态不下发预设，由 loongpen 本地全局默认预设兜底
        Assert.False(second.HasNextProfile);
    }

    [Fact]
    public void 不存在的套接字路径_不抛异常且状态为失败()
    {
        using var temp = new TempDir();
        var socketPath = temp.Combine("no-such-dir", "classisland.sock");
        using var store = new CourseProfileStore(temp.Combine("config"));
        var state = new FakeCourseStateService();
        state.SetSilent(ClassSnapshot("n:数学", "数学"));
        using var publisher = new CollabPublisher(
            store,
            state,
            socketPath,
            TimeSpan.FromSeconds(30),
            TimeSpan.FromMilliseconds(60),
            TimeSpan.FromMilliseconds(120));

        var startException = Record.Exception(() => publisher.Start());
        Assert.Null(startException);

        Assert.True(Wait.Until(() => publisher.Status.LastResultText == "未连接", 3000));
        Assert.False(publisher.Status.Connected);
        Assert.False(Directory.Exists(temp.Combine("no-such-dir")));

        var changeException = Record.Exception(() =>
        {
            state.Raise(new CourseSnapshot
            {
                State = CourseStateKind.AfterSchool,
                CourseKey = "",
                CourseName = "",
                UpdatedAt = DateTimeOffset.UtcNow
            });
            publisher.RequestResend();
        });
        Assert.Null(changeException);

        var sw = Stopwatch.StartNew();
        var stopException = Record.Exception(() => publisher.Stop());
        sw.Stop();
        Assert.Null(stopException);
        Assert.True(sw.ElapsedMilliseconds < 2500, $"Stop 耗时过长: {sw.ElapsedMilliseconds}ms");
    }

    [Fact]
    public void Stop应幂等_且停止后不再发送()
    {
        using var temp = new TempDir();
        var socketPath = temp.Combine("s.sock");
        using var server = new TestUnixSocketServer(socketPath);
        using var store = new CourseProfileStore(temp.Combine("config"));
        var state = new FakeCourseStateService();
        state.SetSilent(ClassSnapshot("n:数学", "数学"));
        using var publisher = new CollabPublisher(
            store,
            state,
            socketPath,
            TimeSpan.FromMilliseconds(80),
            TimeSpan.FromMilliseconds(50),
            TimeSpan.FromMilliseconds(100));
        publisher.Start();
        Assert.True(server.WaitForCount(1, 3000));
        Assert.True(Wait.Until(() => publisher.Status.Connected, 2000));

        publisher.Stop();
        publisher.Stop();
        var countAfterStop = server.Snapshot().Count;

        state.Raise(new CourseSnapshot
        {
            State = CourseStateKind.Breaking,
            CourseKey = "",
            CourseName = "",
            UpdatedAt = DateTimeOffset.UtcNow
        });
        publisher.RequestResend();
        Thread.Sleep(350);

        Assert.Equal(countAfterStop, server.Snapshot().Count);
    }

    [Fact]
    public void 课程名过长时应截断到协议上限128字符再发送()
    {
        using var temp = new TempDir();
        var socketPath = temp.Combine("s.sock");
        using var server = new TestUnixSocketServer(socketPath);
        using var store = new CourseProfileStore(temp.Combine("config"));
        store.Config.Courses["n:long"] = new CourseProfileEntry
        {
            SubjectName = "长课程",
            Enabled = true,
            Profile = new CourseProfile { Mode = "pen", PenWidth = 5 }
        };
        var state = new FakeCourseStateService();
        var longName = new string('长', 6000);
        state.SetSilent(ClassSnapshot("n:long", longName));
        using var publisher = new CollabPublisher(
            store,
            state,
            socketPath,
            TimeSpan.FromSeconds(30),
            TimeSpan.FromMilliseconds(50),
            TimeSpan.FromMilliseconds(100));

        publisher.Start();

        Assert.True(server.WaitForCount(1, 3000));
        Assert.True(Wait.Until(() => publisher.Status.Connected, 3000));
        var message = Parse(server.Snapshot()[0]);
        Assert.Equal(CollabMessage.MaxCourseNameLength, message.CourseName.Length);
        Assert.Equal(1, message.Revision);
        Assert.True(message.HasNextProfile);
    }

    [Fact]
    public void 课程键过长时应截断到协议上限256字符再发送()
    {
        using var temp = new TempDir();
        var socketPath = temp.Combine("s.sock");
        using var server = new TestUnixSocketServer(socketPath);
        using var store = new CourseProfileStore(temp.Combine("config"));
        var state = new FakeCourseStateService();
        state.SetSilent(ClassSnapshot(new string('k', 20000), "数学"));
        using var publisher = new CollabPublisher(
            store,
            state,
            socketPath,
            TimeSpan.FromSeconds(30),
            TimeSpan.FromMilliseconds(50),
            TimeSpan.FromMilliseconds(100));

        publisher.Start();

        Assert.True(server.WaitForCount(1, 3000));
        Assert.True(Wait.Until(() => publisher.Status.Connected, 3000));
        var message = Parse(server.Snapshot()[0]);
        Assert.Equal(CollabMessage.MaxCourseKeyLength, message.CourseKey.Length);
        Assert.Equal(new string('k', 256), message.CourseKey);
        Assert.Equal(1, message.Revision);

        Assert.Null(Record.Exception(() => publisher.Stop()));
    }

    [Fact]
    public void 总开关关闭时应发送disabled与null预设()
    {
        using var temp = new TempDir();
        var socketPath = temp.Combine("s.sock");
        using var server = new TestUnixSocketServer(socketPath);
        using var store = new CourseProfileStore(temp.Combine("config"));
        store.Config.Enabled = false;
        var key = "g:math";
        store.Config.Courses[key] = new CourseProfileEntry
        {
            SubjectName = "数学",
            Enabled = true,
            Profile = new CourseProfile { Mode = "pen", PenWidth = 8 }
        };
        var state = new FakeCourseStateService();
        state.SetSilent(ClassSnapshot(key, "数学"));
        using var publisher = new CollabPublisher(
            store,
            state,
            socketPath,
            TimeSpan.FromSeconds(30),
            TimeSpan.FromMilliseconds(50),
            TimeSpan.FromMilliseconds(100));

        publisher.Start();

        Assert.True(server.WaitForCount(1, 3000));
        Assert.True(Wait.Until(() => publisher.Status.Connected, 3000));
        var raw = server.Snapshot()[0];
        var message = Parse(raw);
        Assert.Equal("disabled", message.State);
        Assert.Equal("", message.CourseKey);
        Assert.Equal("", message.CourseName);
        Assert.False(message.HasNextProfile);
        Assert.Contains("\"nextProfile\":null", raw);

        var status = publisher.Status;
        Assert.False(status.Enabled);
        Assert.NotNull(status.Snapshot);
        Assert.Null(status.Snapshot!.NextProfile);
        Assert.Equal(CourseStateKind.Disabled, status.Snapshot.Kind);
    }
}
