using Loongpen.ClassIsland.CourseCollab.Models;
using Loongpen.ClassIsland.CourseCollab.Services;
using Xunit;

namespace Loongpen.ClassIsland.CourseCollab.Tests;

public class CoursePresetResolverTests
{
    private static CourseSnapshot Snapshot(CourseStateKind kind, string key = "", string name = "")
    {
        return new CourseSnapshot
        {
            State = kind,
            CourseKey = key,
            CourseName = name,
            UpdatedAt = DateTimeOffset.UtcNow
        };
    }

    private static CourseProfilesConfig Config()
    {
        return new CourseProfilesConfig
        {
            Enabled = true,
            Global = new GlobalProfileSettings
            {
                Enabled = true,
                Profile = new CourseProfile { Collapsed = false, Mode = "pen", PenKind = "soft", PenWidth = 5, PenColor = "red", EraserSize = 64 }
            },
            Courses = new Dictionary<string, CourseProfileEntry>
            {
                ["g:math"] = new CourseProfileEntry
                {
                    SubjectName = "数学",
                    Enabled = true,
                    Profile = new CourseProfile { Collapsed = true, Mode = "pen", PenKind = "hard", PenWidth = 8, PenColor = "red", EraserSize = 64 }
                },
                ["g:english"] = new CourseProfileEntry
                {
                    SubjectName = "英语",
                    Enabled = false,
                    Profile = null
                },
                ["g:physics"] = new CourseProfileEntry
                {
                    SubjectName = "物理",
                    Enabled = true,
                    Profile = new CourseProfile { Collapsed = false, Mode = "eraser", PenKind = "soft", PenWidth = 3, PenColor = "blue", EraserSize = 32 }
                }
            }
        };
    }

    [Fact]
    public void 总开关关闭_应返回Disabled且无预设()
    {
        var config = Config();
        config.Enabled = false;

        var resolved = CoursePresetResolver.Resolve(Snapshot(CourseStateKind.Class, "g:math", "数学"), config);

        Assert.Equal(CourseStateKind.Disabled, resolved.Kind);
        Assert.Equal("disabled", resolved.WireState);
        Assert.Equal("", resolved.CourseKey);
        Assert.Equal("", resolved.CourseName);
        Assert.Null(resolved.NextProfile);
    }

    [Fact]
    public void 上课且课程独立配置已启用_应使用课程参数()
    {
        var config = Config();

        var resolved = CoursePresetResolver.Resolve(Snapshot(CourseStateKind.Class, "g:math", "数学"), config);

        Assert.Equal(CourseStateKind.Class, resolved.Kind);
        Assert.Equal("class", resolved.WireState);
        Assert.Equal("g:math", resolved.CourseKey);
        Assert.Equal("数学", resolved.CourseName);
        Assert.NotNull(resolved.NextProfile);
        Assert.Equal(new CourseProfile { Collapsed = true, Mode = "pen", PenKind = "hard", PenWidth = 8, PenColor = "red", EraserSize = 64 }, resolved.NextProfile);
        // 与配置中的参数对象相互独立
        Assert.NotSame(config.Courses["g:math"].Profile, resolved.NextProfile);
        resolved.NextProfile!.PenWidth = 2;
        Assert.Equal(8, config.Courses["g:math"].Profile!.PenWidth);
    }

    [Fact]
    public void 上课但课程未启用独立配置_全局开启时应使用全局默认()
    {
        var config = Config();

        var resolved = CoursePresetResolver.Resolve(Snapshot(CourseStateKind.Class, "g:english", "英语"), config);

        Assert.Equal(CourseStateKind.Class, resolved.Kind);
        Assert.Equal("英语", resolved.CourseName);
        Assert.NotNull(resolved.NextProfile);
        Assert.Equal(config.Global.Profile, resolved.NextProfile);
        Assert.NotSame(config.Global.Profile, resolved.NextProfile);
    }

    [Fact]
    public void 上课但未配置该课程_全局开启时应使用全局默认()
    {
        var config = Config();

        var resolved = CoursePresetResolver.Resolve(Snapshot(CourseStateKind.Class, "n:化学", "化学"), config);

        Assert.Equal(CourseStateKind.Class, resolved.Kind);
        Assert.Equal("n:化学", resolved.CourseKey);
        Assert.Equal("化学", resolved.CourseName);
        Assert.NotNull(resolved.NextProfile);
        Assert.Equal(config.Global.Profile, resolved.NextProfile);
    }

    [Fact]
    public void 上课且独立配置未启用_全局关闭时应无预设()
    {
        var config = Config();
        config.Global.Enabled = false;

        var resolved = CoursePresetResolver.Resolve(Snapshot(CourseStateKind.Class, "g:english", "英语"), config);

        Assert.Equal(CourseStateKind.Class, resolved.Kind);
        Assert.Equal("class", resolved.WireState);
        Assert.Equal("英语", resolved.CourseName);
        Assert.Null(resolved.NextProfile);
    }

    [Fact]
    public void 独立配置启用时_即使全局关闭也应使用课程参数()
    {
        var config = Config();
        config.Global.Enabled = false;

        var resolved = CoursePresetResolver.Resolve(Snapshot(CourseStateKind.Class, "g:physics", "物理"), config);

        Assert.Equal("class", resolved.WireState);
        Assert.NotNull(resolved.NextProfile);
        Assert.Equal(new CourseProfile { Collapsed = false, Mode = "eraser", PenKind = "soft", PenWidth = 3, PenColor = "blue", EraserSize = 32 }, resolved.NextProfile);
    }

    [Theory]
    [InlineData(CourseStateKind.Breaking, "breaking")]
    [InlineData(CourseStateKind.AfterSchool, "after_school")]
    [InlineData(CourseStateKind.NoPlan, "no_plan")]
    public void 非上课状态_应映射线值并按全局默认给出预设(CourseStateKind kind, string expectedWire)
    {
        var config = Config();

        var resolved = CoursePresetResolver.Resolve(Snapshot(kind), config);

        Assert.Equal(kind, resolved.Kind);
        Assert.Equal(expectedWire, resolved.WireState);
        Assert.Equal("", resolved.CourseKey);
        Assert.Equal("", resolved.CourseName);
        Assert.NotNull(resolved.NextProfile);
        Assert.Equal(config.Global.Profile, resolved.NextProfile);
    }

    [Theory]
    [InlineData(CourseStateKind.Breaking, "breaking")]
    [InlineData(CourseStateKind.AfterSchool, "after_school")]
    [InlineData(CourseStateKind.NoPlan, "no_plan")]
    public void 非上课状态且全局关闭_应无预设(CourseStateKind kind, string expectedWire)
    {
        var config = Config();
        config.Global.Enabled = false;

        var resolved = CoursePresetResolver.Resolve(Snapshot(kind), config);

        Assert.Equal(expectedWire, resolved.WireState);
        Assert.Null(resolved.NextProfile);
    }

    [Fact]
    public void 全局启用时_即使课程条目Profile为空也应回退全局默认()
    {
        var config = Config();
        config.Courses["g:broken"] = new CourseProfileEntry { SubjectName = "坏数据", Enabled = true, Profile = null };
        config.Normalize();

        var resolved = CoursePresetResolver.Resolve(Snapshot(CourseStateKind.Class, "g:broken", "坏数据"), config);

        Assert.False(config.Courses["g:broken"].Enabled);
        Assert.NotNull(resolved.NextProfile);
        Assert.Equal(config.Global.Profile, resolved.NextProfile);
    }

    [Theory]
    [InlineData(CourseStateKind.Class, "class")]
    [InlineData(CourseStateKind.Breaking, "breaking")]
    [InlineData(CourseStateKind.AfterSchool, "after_school")]
    [InlineData(CourseStateKind.NoPlan, "no_plan")]
    [InlineData(CourseStateKind.Disabled, "disabled")]
    public void 线值映射应完整(CourseStateKind kind, string expected)
    {
        Assert.Equal(expected, CoursePresetResolver.ToWireState(kind));
    }
}
