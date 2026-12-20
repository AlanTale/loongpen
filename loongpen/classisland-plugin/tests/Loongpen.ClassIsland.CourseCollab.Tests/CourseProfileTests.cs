using Loongpen.ClassIsland.CourseCollab.Models;
using Xunit;

namespace Loongpen.ClassIsland.CourseCollab.Tests;

public class CourseProfileTests
{
    [Fact]
    public void 默认值应符合规格()
    {
        var profile = new CourseProfile();

        Assert.False(profile.Collapsed);
        Assert.Equal("none", profile.Mode);
        Assert.Equal("soft", profile.PenKind);
        Assert.Equal(5, profile.PenWidth);
        Assert.Equal("red", profile.PenColor);
        Assert.Equal(64, profile.EraserSize);
        Assert.False(profile.QuickColorEnabled);
        Assert.Equal(new[] { "red", "blue", "green" }, profile.QuickColors);

        Assert.Equal(new[] { "none", "pen", "eraser" }, CourseProfile.Modes);
        Assert.Equal(new[] { "soft", "hard" }, CourseProfile.PenKinds);
        Assert.Equal(new[] { "black", "white", "red", "yellow", "green", "blue" }, CourseProfile.PenColors);
        Assert.Equal(new[] { 32, 64, 128 }, CourseProfile.EraserSizes);
        Assert.Equal(1, CourseProfile.PenWidthMin);
        Assert.Equal(20, CourseProfile.PenWidthMax);
    }

    [Fact]
    public void 颜色名到十六进制映射应符合规格()
    {
        Assert.Equal("#000000", CourseProfile.ResolveColorHex("black"));
        Assert.Equal("#FFFFFF", CourseProfile.ResolveColorHex("white"));
        Assert.Equal("#E60000", CourseProfile.ResolveColorHex("red"));
        Assert.Equal("#F2C200", CourseProfile.ResolveColorHex("yellow"));
        Assert.Equal("#00A651", CourseProfile.ResolveColorHex("green"));
        Assert.Equal("#0072C6", CourseProfile.ResolveColorHex("blue"));
        // 未知颜色回退红色
        Assert.Equal("#E60000", CourseProfile.ResolveColorHex("purple"));
        Assert.Equal("#E60000", CourseProfile.ResolveColorHex(null));
    }

    [Fact]
    public void Normalize_非法枚举应回退默认值()
    {
        var profile = new CourseProfile
        {
            Collapsed = true,
            Mode = "draw",
            PenKind = "medium",
            PenColor = "purple",
            PenWidth = 12,
            EraserSize = 77
        };

        profile.Normalize();

        Assert.True(profile.Collapsed);
        Assert.Equal("none", profile.Mode);
        Assert.Equal("soft", profile.PenKind);
        Assert.Equal("red", profile.PenColor);
        Assert.Equal(12, profile.PenWidth);
        Assert.Equal(64, profile.EraserSize);
    }

    [Fact]
    public void Normalize_空字符串与空值应回退默认值()
    {
        var profile = new CourseProfile
        {
            Mode = "",
            PenKind = null!,
            PenColor = null!,
            EraserSize = 0
        };

        profile.Normalize();

        Assert.Equal("none", profile.Mode);
        Assert.Equal("soft", profile.PenKind);
        Assert.Equal("red", profile.PenColor);
        Assert.Equal(64, profile.EraserSize);
    }

    [Theory]
    [InlineData(-100, 1)]
    [InlineData(0, 1)]
    [InlineData(1, 1)]
    [InlineData(10, 10)]
    [InlineData(20, 20)]
    [InlineData(21, 20)]
    [InlineData(999, 20)]
    public void Normalize_笔迹宽度应夹紧到合法范围(int input, int expected)
    {
        var profile = new CourseProfile { PenWidth = input };
        profile.Normalize();
        Assert.Equal(expected, profile.PenWidth);
    }

    [Theory]
    [InlineData(32)]
    [InlineData(64)]
    [InlineData(128)]
    public void Normalize_合法橡皮档位保持不变(int size)
    {
        var profile = new CourseProfile { EraserSize = size };
        profile.Normalize();
        Assert.Equal(size, profile.EraserSize);
    }

    [Fact]
    public void Normalize_合法枚举保持不变()
    {
        var profile = new CourseProfile
        {
            Mode = "eraser",
            PenKind = "hard",
            PenColor = "blue",
            PenWidth = 20,
            EraserSize = 128
        };
        profile.Normalize();

        Assert.Equal("eraser", profile.Mode);
        Assert.Equal("hard", profile.PenKind);
        Assert.Equal("blue", profile.PenColor);
        Assert.Equal(20, profile.PenWidth);
        Assert.Equal(128, profile.EraserSize);
    }

    [Fact]
    public void Normalize_快捷颜色应补齐三位并逐位校验白名单()
    {
        var profile = new CourseProfile
        {
            QuickColorEnabled = true,
            QuickColors = new List<string> { "purple", "yellow" }
        };

        profile.Normalize();

        Assert.True(profile.QuickColorEnabled);
        Assert.Equal(new[] { "red", "yellow", "green" }, profile.QuickColors);

        var valid = new CourseProfile
        {
            QuickColors = new List<string> { "blue", "black", "white" }
        };
        valid.Normalize();
        Assert.Equal(new[] { "blue", "black", "white" }, valid.QuickColors);
    }

    [Fact]
    public void Clone_应产生独立副本()
    {
        var original = new CourseProfile
        {
            Collapsed = true,
            Mode = "pen",
            PenKind = "hard",
            PenWidth = 8,
            PenColor = "blue",
            EraserSize = 128,
            QuickColorEnabled = true,
            QuickColors = new List<string> { "green", "yellow", "black" }
        };

        var clone = original.Clone();
        Assert.Equal(original, clone);
        Assert.NotSame(original, clone);

        clone.PenWidth = 3;
        clone.Mode = "eraser";
        clone.QuickColors![0] = "white";
        Assert.Equal(8, original.PenWidth);
        Assert.Equal("pen", original.Mode);
        Assert.Equal("green", original.QuickColors[0]);
        Assert.NotEqual(original, clone);
    }

    [Fact]
    public void 等价比较应按字段值()
    {
        var a = new CourseProfile { Collapsed = true, Mode = "pen", PenKind = "hard", PenWidth = 8, PenColor = "red", EraserSize = 64, QuickColorEnabled = true, QuickColors = new List<string> { "red", "green", "blue" } };
        var b = new CourseProfile { Collapsed = true, Mode = "pen", PenKind = "hard", PenWidth = 8, PenColor = "red", EraserSize = 64, QuickColorEnabled = true, QuickColors = new List<string> { "red", "green", "blue" } };
        var c = new CourseProfile { Collapsed = true, Mode = "pen", PenKind = "hard", PenWidth = 9, PenColor = "red", EraserSize = 64, QuickColorEnabled = true, QuickColors = new List<string> { "red", "green", "blue" } };
        var d = new CourseProfile { Collapsed = true, Mode = "pen", PenKind = "hard", PenWidth = 8, PenColor = "red", EraserSize = 64, QuickColorEnabled = true, QuickColors = new List<string> { "red", "yellow", "blue" } };

        Assert.True(a.Equals(b));
        Assert.True(a == b);
        Assert.False(a.Equals(c));
        Assert.True(a != c);
        Assert.False(a.Equals(d));
        Assert.Equal(a.GetHashCode(), b.GetHashCode());
        Assert.False(a.Equals(null));
    }
}

public class CourseProfilesConfigTests
{
    [Fact]
    public void 默认配置应符合规格()
    {
        var config = new CourseProfilesConfig();

        Assert.Equal(1, config.SchemaVersion);
        Assert.True(config.Enabled);
        Assert.NotNull(config.Courses);
        Assert.Empty(config.Courses);
    }

    [Fact]
    public void Normalize_应修复缺失与非法结构()
    {
        var config = new CourseProfilesConfig
        {
            SchemaVersion = 0,
            Courses = null!
        };

        config.Normalize();

        Assert.Equal(1, config.SchemaVersion);
        Assert.NotNull(config.Courses);
        Assert.True(config.Enabled);
    }

    [Fact]
    public void Normalize_应归一化各课程参数并修复缺失Profile的启用状态()
    {
        var config = new CourseProfilesConfig
        {
            SchemaVersion = -3,
            Courses = new Dictionary<string, CourseProfileEntry>
            {
                ["n:broken"] = new CourseProfileEntry
                {
                    SubjectName = null!,
                    Enabled = true,
                    Profile = null
                },
                ["n:ok"] = new CourseProfileEntry
                {
                    SubjectName = "数学",
                    Enabled = true,
                    Profile = new CourseProfile { Mode = "pen", PenKind = "hard", PenWidth = -5, PenColor = "blue", EraserSize = 128 }
                },
                ["n:disabled"] = new CourseProfileEntry
                {
                    SubjectName = "英语",
                    Enabled = false,
                    Profile = null
                }
            }
        };

        config.Normalize();

        Assert.Equal(1, config.SchemaVersion);

        var broken = config.Courses["n:broken"];
        Assert.Equal("", broken.SubjectName);
        Assert.False(broken.Enabled);
        Assert.Null(broken.Profile);

        var ok = config.Courses["n:ok"];
        Assert.Equal("数学", ok.SubjectName);
        Assert.True(ok.Enabled);
        Assert.NotNull(ok.Profile);
        Assert.Equal("pen", ok.Profile!.Mode);
        Assert.Equal("hard", ok.Profile.PenKind);
        Assert.Equal(1, ok.Profile.PenWidth);
        Assert.Equal("blue", ok.Profile.PenColor);
        Assert.Equal(128, ok.Profile.EraserSize);

        var disabled = config.Courses["n:disabled"];
        Assert.False(disabled.Enabled);
        Assert.Null(disabled.Profile);
    }
}
