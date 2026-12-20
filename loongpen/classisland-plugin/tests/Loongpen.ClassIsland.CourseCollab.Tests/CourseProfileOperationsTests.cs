using Loongpen.ClassIsland.CourseCollab.Models;
using Loongpen.ClassIsland.CourseCollab.Services;
using Xunit;

namespace Loongpen.ClassIsland.CourseCollab.Tests;

public class CourseProfileOperationsTests
{
    private static CourseProfilesConfig CreateConfig()
    {
        return new CourseProfilesConfig
        {
            Global = new GlobalProfileSettings
            {
                Enabled = true,
                Profile = new CourseProfile
                {
                    Collapsed = true,
                    Mode = "pen",
                    PenKind = "hard",
                    PenWidth = 8,
                    PenColor = "blue",
                    EraserSize = 128
                }
            }
        };
    }

    [Fact]
    public void EnableIndependent_新建条目并复制全局默认参数()
    {
        var config = CreateConfig();

        CourseProfileOperations.EnableIndependent(config, "n:数学", "数学");

        var entry = config.Courses["n:数学"];
        Assert.Equal("数学", entry.SubjectName);
        Assert.True(entry.Enabled);
        Assert.NotNull(entry.Profile);
        Assert.Equal(config.Global.Profile, entry.Profile);
        // 必须是独立副本，修改课程参数不影响全局默认
        Assert.NotSame(config.Global.Profile, entry.Profile);
        entry.Profile!.PenWidth = 3;
        Assert.Equal(8, config.Global.Profile.PenWidth);
    }

    [Fact]
    public void EnableIndependent_已启用且已有参数时不覆盖()
    {
        var config = CreateConfig();
        config.Courses["n:数学"] = new CourseProfileEntry
        {
            SubjectName = "数学",
            Enabled = true,
            Profile = new CourseProfile { Collapsed = false, Mode = "eraser", PenKind = "soft", PenWidth = 12, PenColor = "green", EraserSize = 32 }
        };

        CourseProfileOperations.EnableIndependent(config, "n:数学", "数学");

        var entry = config.Courses["n:数学"];
        Assert.True(entry.Enabled);
        Assert.Equal(12, entry.Profile!.PenWidth);
        Assert.Equal("eraser", entry.Profile.Mode);
        Assert.Equal("green", entry.Profile.PenColor);
        Assert.Equal(32, entry.Profile.EraserSize);
        // 全局默认未被污染
        Assert.Equal(8, config.Global.Profile.PenWidth);
    }

    [Fact]
    public void EnableIndependent_关闭的条目重新启用时复制当前全局参数()
    {
        var config = CreateConfig();
        config.Courses["n:数学"] = new CourseProfileEntry
        {
            SubjectName = "数学",
            Enabled = false,
            Profile = null
        };
        config.Global.Profile.PenWidth = 11;

        CourseProfileOperations.EnableIndependent(config, "n:数学", "数学");

        var entry = config.Courses["n:数学"];
        Assert.True(entry.Enabled);
        Assert.Equal("数学", entry.SubjectName);
        Assert.NotNull(entry.Profile);
        Assert.Equal(11, entry.Profile!.PenWidth);
        Assert.NotSame(config.Global.Profile, entry.Profile);
    }

    [Fact]
    public void DisableIndependent_丢弃覆盖并保留条目与科目名()
    {
        var config = CreateConfig();
        CourseProfileOperations.EnableIndependent(config, "n:数学", "数学");

        CourseProfileOperations.DisableIndependent(config, "n:数学");

        var entry = config.Courses["n:数学"];
        Assert.False(entry.Enabled);
        Assert.Null(entry.Profile);
        Assert.Equal("数学", entry.SubjectName);
    }

    [Fact]
    public void DisableIndependent_条目不存在时无副作用()
    {
        var config = CreateConfig();

        CourseProfileOperations.DisableIndependent(config, "n:不存在");

        Assert.Empty(config.Courses);
    }

    [Fact]
    public void ResetToGlobal_已启用时覆盖参数并保持启用()
    {
        var config = CreateConfig();
        config.Courses["n:数学"] = new CourseProfileEntry
        {
            SubjectName = "数学",
            Enabled = true,
            Profile = new CourseProfile { Mode = "eraser", PenWidth = 2, PenColor = "black" }
        };
        config.Global.Profile.PenWidth = 15;

        CourseProfileOperations.ResetToGlobal(config, "n:数学");

        var entry = config.Courses["n:数学"];
        Assert.True(entry.Enabled);
        Assert.Equal("数学", entry.SubjectName);
        Assert.NotNull(entry.Profile);
        Assert.Equal(config.Global.Profile, entry.Profile);
        Assert.NotSame(config.Global.Profile, entry.Profile);
        Assert.Equal(15, entry.Profile!.PenWidth);
        Assert.Equal("pen", entry.Profile.Mode);
    }

    [Fact]
    public void ResetToGlobal_未启用时保持未启用但写入全局副本()
    {
        var config = CreateConfig();
        config.Courses["n:英语"] = new CourseProfileEntry
        {
            SubjectName = "英语",
            Enabled = false,
            Profile = null
        };

        CourseProfileOperations.ResetToGlobal(config, "n:英语");

        var entry = config.Courses["n:英语"];
        Assert.False(entry.Enabled);
        Assert.Equal("英语", entry.SubjectName);
        Assert.NotNull(entry.Profile);
        Assert.Equal(config.Global.Profile, entry.Profile);
        Assert.NotSame(config.Global.Profile, entry.Profile);
    }

    [Fact]
    public void ResetToGlobal_条目不存在时新建未启用条目()
    {
        var config = CreateConfig();

        CourseProfileOperations.ResetToGlobal(config, "g:11111111-1111-1111-1111-111111111111");

        var entry = config.Courses["g:11111111-1111-1111-1111-111111111111"];
        Assert.Equal("", entry.SubjectName);
        Assert.False(entry.Enabled);
        Assert.NotNull(entry.Profile);
        Assert.Equal(config.Global.Profile, entry.Profile);
        Assert.NotSame(config.Global.Profile, entry.Profile);
    }

    [Fact]
    public void CloneProfile_空值回退默认预设()
    {
        var clone = CourseProfileOperations.CloneProfile(null);
        Assert.Equal(new CourseProfile(), clone);
        Assert.NotSame(new CourseProfile(), clone);
    }
}
