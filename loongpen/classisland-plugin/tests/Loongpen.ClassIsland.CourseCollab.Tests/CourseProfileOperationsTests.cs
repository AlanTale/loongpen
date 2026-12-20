using Loongpen.ClassIsland.CourseCollab.Models;
using Loongpen.ClassIsland.CourseCollab.Services;
using Xunit;

namespace Loongpen.ClassIsland.CourseCollab.Tests;

public class CourseProfileOperationsTests
{
    private static CourseProfilesConfig CreateConfig()
    {
        return new CourseProfilesConfig();
    }

    [Fact]
    public void EnableIndependent_新建条目并写入默认参数()
    {
        var config = CreateConfig();

        CourseProfileOperations.EnableIndependent(config, "n:数学", "数学");

        var entry = config.Courses["n:数学"];
        Assert.Equal("数学", entry.SubjectName);
        Assert.True(entry.Enabled);
        Assert.NotNull(entry.Profile);
        Assert.Equal(new CourseProfile(), entry.Profile);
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
    }

    [Fact]
    public void EnableIndependent_关闭的条目重新启用时写入默认参数()
    {
        var config = CreateConfig();
        config.Courses["n:数学"] = new CourseProfileEntry
        {
            SubjectName = "数学",
            Enabled = false,
            Profile = null
        };

        CourseProfileOperations.EnableIndependent(config, "n:数学", "数学");

        var entry = config.Courses["n:数学"];
        Assert.True(entry.Enabled);
        Assert.Equal("数学", entry.SubjectName);
        Assert.NotNull(entry.Profile);
        Assert.Equal(new CourseProfile(), entry.Profile);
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
    public void ResetToDefaults_已启用时重置参数并保持启用()
    {
        var config = CreateConfig();
        config.Courses["n:数学"] = new CourseProfileEntry
        {
            SubjectName = "数学",
            Enabled = true,
            Profile = new CourseProfile { Mode = "eraser", PenWidth = 2, PenColor = "black" }
        };

        CourseProfileOperations.ResetToDefaults(config, "n:数学");

        var entry = config.Courses["n:数学"];
        Assert.True(entry.Enabled);
        Assert.Equal("数学", entry.SubjectName);
        Assert.NotNull(entry.Profile);
        Assert.Equal(new CourseProfile(), entry.Profile);
        Assert.NotSame(config.Courses["n:数学"].Profile, CourseProfileOperations.CloneProfile(null));
    }

    [Fact]
    public void ResetToDefaults_未启用时保持未启用但写入默认参数()
    {
        var config = CreateConfig();
        config.Courses["n:英语"] = new CourseProfileEntry
        {
            SubjectName = "英语",
            Enabled = false,
            Profile = null
        };

        CourseProfileOperations.ResetToDefaults(config, "n:英语");

        var entry = config.Courses["n:英语"];
        Assert.False(entry.Enabled);
        Assert.Equal("英语", entry.SubjectName);
        Assert.NotNull(entry.Profile);
        Assert.Equal(new CourseProfile(), entry.Profile);
    }

    [Fact]
    public void ResetToDefaults_条目不存在时新建未启用条目()
    {
        var config = CreateConfig();

        CourseProfileOperations.ResetToDefaults(config, "g:11111111-1111-1111-1111-111111111111");

        var entry = config.Courses["g:11111111-1111-1111-1111-111111111111"];
        Assert.Equal("", entry.SubjectName);
        Assert.False(entry.Enabled);
        Assert.NotNull(entry.Profile);
        Assert.Equal(new CourseProfile(), entry.Profile);
    }

    [Fact]
    public void CloneProfile_空值回退默认预设()
    {
        var clone = CourseProfileOperations.CloneProfile(null);
        Assert.Equal(new CourseProfile(), clone);
        Assert.NotSame(new CourseProfile(), clone);
    }
}
