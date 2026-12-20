using System.Text;
using System.Text.Json;
using Loongpen.ClassIsland.CourseCollab.Helpers;
using Loongpen.ClassIsland.CourseCollab.Models;
using Loongpen.ClassIsland.CourseCollab.Services;
using Xunit;

namespace Loongpen.ClassIsland.CourseCollab.Tests;

public class CollabMessageTests
{
    [Fact]
    public void 序列化应为单行紧凑JSON且包含全部白名单字段()
    {
        var preset = new ResolvedPreset
        {
            Kind = CourseStateKind.Class,
            WireState = "class",
            CourseKey = "g:math",
            CourseName = "数学",
            NextProfile = new CourseProfile
            {
                Collapsed = true,
                Mode = "pen",
                PenKind = "hard",
                PenWidth = 8,
                PenColor = "red",
                EraserSize = 64,
                QuickColorEnabled = true,
                QuickColors = new List<string> { "gray", "green", "blue" }
            }
        };

        var json = CollabMessage.Serialize(preset, 7);

        Assert.DoesNotContain("\n", json);
        Assert.DoesNotContain("\r", json);
        // 中文保留原文
        Assert.Contains("数学", json);

        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        Assert.Equal(1, root.GetProperty("v").GetInt32());
        Assert.Equal(7, root.GetProperty("revision").GetInt64());
        Assert.Equal("class", root.GetProperty("state").GetString());
        Assert.Equal("g:math", root.GetProperty("courseKey").GetString());
        Assert.Equal("数学", root.GetProperty("courseName").GetString());
        Assert.Equal(JsonValueKind.Object, root.GetProperty("nextProfile").ValueKind);

        var profile = root.GetProperty("nextProfile");
        Assert.True(profile.GetProperty("collapsed").GetBoolean());
        Assert.Equal("pen", profile.GetProperty("mode").GetString());
        Assert.Equal("hard", profile.GetProperty("penKind").GetString());
        Assert.Equal(8, profile.GetProperty("penWidth").GetInt32());
        Assert.Equal("red", profile.GetProperty("penColor").GetString());
        Assert.Equal(64, profile.GetProperty("eraserSize").GetInt32());
        Assert.True(profile.GetProperty("quickColorEnabled").GetBoolean());
        Assert.Equal(
            new[] { "gray", "green", "blue" },
            profile.GetProperty("quickColors").EnumerateArray().Select(x => x.GetString()).ToArray());
        // 白名单之外不应出现其它字段
        Assert.Equal(
            new[] { "v", "revision", "state", "courseKey", "courseName", "nextProfile", "sentAt" }.OrderBy(x => x),
            root.EnumerateObject().Select(p => p.Name).OrderBy(x => x));

        var sentAt = root.GetProperty("sentAt").GetString();
        Assert.NotNull(sentAt);
        Assert.Matches(@"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z$", sentAt!);
    }

    [Fact]
    public void NextProfile为Null时必须显式输出()
    {
        var preset = new ResolvedPreset
        {
            Kind = CourseStateKind.Disabled,
            WireState = "disabled",
            CourseKey = "",
            CourseName = "",
            NextProfile = null
        };

        var json = CollabMessage.Serialize(preset, 1);
        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;

        Assert.Equal("disabled", root.GetProperty("state").GetString());
        Assert.Equal("", root.GetProperty("courseKey").GetString());
        Assert.Equal("", root.GetProperty("courseName").GetString());
        Assert.True(root.TryGetProperty("nextProfile", out var nextProfile));
        Assert.Equal(JsonValueKind.Null, nextProfile.ValueKind);
        Assert.Contains("\"nextProfile\":null", json);
    }

    [Fact]
    public void 固定发送时间时_SentAt格式应符合ISO8601UTC()
    {
        var preset = new ResolvedPreset { Kind = CourseStateKind.Breaking, WireState = "breaking" };
        var time = new DateTimeOffset(2026, 3, 5, 8, 9, 10, 123, TimeSpan.FromHours(8));

        var message = CollabMessage.Create(preset, 2, time);

        Assert.Equal("2026-03-05T00:09:10.123Z", message.SentAt);
        Assert.Equal(1, message.V);
        Assert.Equal(2, message.Revision);
    }

    [Fact]
    public void 字节序列化应为UTF8_并可反序列化()
    {
        var preset = new ResolvedPreset
        {
            Kind = CourseStateKind.Class,
            WireState = "class",
            CourseKey = "n:数学",
            CourseName = "数学",
            NextProfile = new CourseProfile
            {
                Mode = "pen",
                PenColor = "green",
                QuickColorEnabled = true,
                QuickColors = new List<string> { "blue", "red", "black" }
            }
        };

        // 固定发送时间：避免两次序列化跨毫秒导致 sentAt 不同而偶发失败
        var fixedTime = new DateTimeOffset(2026, 3, 5, 8, 9, 10, 123, TimeSpan.FromHours(8));
        var message = CollabMessage.Create(preset, 5, fixedTime);
        var bytes = CollabMessage.SerializeToBytes(message);
        var json = Encoding.UTF8.GetString(bytes);

        Assert.Equal(json, CollabMessage.Serialize(message));
        var back = CollabMessage.Deserialize(json);
        Assert.NotNull(back);
        Assert.Equal(5, back!.Revision);
        Assert.Equal("数学", back.CourseName);
        Assert.NotNull(back.NextProfile);
        Assert.Equal("green", back.NextProfile!.PenColor);
        Assert.True(back.NextProfile.QuickColorEnabled);
        Assert.Equal(new[] { "blue", "red", "black" }, back.NextProfile.QuickColors);
    }

    [Fact]
    public void 消息大小限制_超长课程名应超过上限_截断到80字符后可发送()
    {
        Assert.Equal(16384, CollabSocketPath.MaxMessageBytes);

        var huge = new ResolvedPreset
        {
            Kind = CourseStateKind.Class,
            WireState = "class",
            CourseKey = "n:long",
            CourseName = new string('长', 8000),
            NextProfile = new CourseProfile()
        };
        var hugeBytes = CollabMessage.SerializeToBytes(huge, 1);
        Assert.True(hugeBytes.Length > CollabSocketPath.MaxMessageBytes);

        var truncated = new ResolvedPreset
        {
            Kind = huge.Kind,
            WireState = huge.WireState,
            CourseKey = huge.CourseKey,
            CourseName = huge.CourseName.Substring(0, 80),
            NextProfile = huge.NextProfile
        };
        var truncatedBytes = CollabMessage.SerializeToBytes(truncated, 1);
        Assert.True(truncatedBytes.Length <= CollabSocketPath.MaxMessageBytes);
    }

    [Fact]
    public void 负载指纹_只随状态课程与预设内容变化()
    {
        var a = new ResolvedPreset
        {
            Kind = CourseStateKind.Class,
            WireState = "class",
            CourseKey = "g:math",
            CourseName = "数学",
            NextProfile = new CourseProfile { PenWidth = 8 }
        };
        var b = new ResolvedPreset
        {
            Kind = CourseStateKind.Class,
            WireState = "class",
            CourseKey = "g:math",
            CourseName = "数学",
            NextProfile = new CourseProfile { PenWidth = 8 }
        };
        var c = new ResolvedPreset
        {
            Kind = CourseStateKind.Class,
            WireState = "class",
            CourseKey = "g:math",
            CourseName = "数学",
            NextProfile = new CourseProfile { PenWidth = 9 }
        };
        var d = new ResolvedPreset
        {
            Kind = CourseStateKind.Class,
            WireState = "class",
            CourseKey = "g:math",
            CourseName = "数学",
            NextProfile = null
        };
        var e = new ResolvedPreset
        {
            Kind = CourseStateKind.Class,
            WireState = "class",
            CourseKey = "g:math",
            CourseName = "数学",
            NextProfile = new CourseProfile { PenWidth = 8, QuickColorEnabled = true }
        };

        Assert.Equal(CollabMessage.ComputePayloadKey(a), CollabMessage.ComputePayloadKey(b));
        Assert.NotEqual(CollabMessage.ComputePayloadKey(a), CollabMessage.ComputePayloadKey(c));
        Assert.NotEqual(CollabMessage.ComputePayloadKey(a), CollabMessage.ComputePayloadKey(d));
        Assert.NotEqual(CollabMessage.ComputePayloadKey(a), CollabMessage.ComputePayloadKey(e));
    }

    [Fact]
    public void 套接字路径解析_优先级应符合规格()
    {
        // 1) 显式环境变量最高优先级，原样返回
        Assert.Equal("/custom/path.sock", CollabSocketPath.Resolve(name => name == "LOONGPEN_CLASSISLAND_SOCKET" ? "/custom/path.sock" : "/runtime", "/home/t"));

        // 2) XDG_RUNTIME_DIR 优先于 XDG_CACHE_HOME
        var runtimeEnv = new Dictionary<string, string?>
        {
            ["XDG_RUNTIME_DIR"] = "/run/user/1000",
            ["XDG_CACHE_HOME"] = "/cache"
        };
        Assert.Equal(
            Path.Combine("/run/user/1000", "loongpen", "classisland.sock"),
            CollabSocketPath.Resolve(name => runtimeEnv.TryGetValue(name, out var v) ? v : null, "/home/t"));

        // 3) XDG_CACHE_HOME
        var cacheEnv = new Dictionary<string, string?>
        {
            ["XDG_CACHE_HOME"] = "/cache"
        };
        Assert.Equal(
            Path.Combine("/cache", "loongpen", "classisland.sock"),
            CollabSocketPath.Resolve(name => cacheEnv.TryGetValue(name, out var v) ? v : null, "/home/t"));

        // 4) 回退到 ~/.cache
        Assert.Equal(
            Path.Combine("/home/teacher", ".cache", "loongpen", "classisland.sock"),
            CollabSocketPath.Resolve(name => null, "/home/teacher"));
    }
}
