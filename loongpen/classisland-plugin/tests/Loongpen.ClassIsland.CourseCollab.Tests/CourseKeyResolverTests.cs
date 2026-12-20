using ClassIsland.Shared.Models.Profile;
using Loongpen.ClassIsland.CourseCollab.Services;
using Xunit;

namespace Loongpen.ClassIsland.CourseCollab.Tests;

public class CourseKeyResolverTests
{
    [Fact]
    public void 无效科目应返回Null()
    {
        Assert.Null(CourseKeyResolver.Resolve(null, null));
        Assert.Null(CourseKeyResolver.Resolve(Subject.Fallback, null));
        Assert.Null(CourseKeyResolver.Resolve(Subject.Empty, null));
        Assert.Null(CourseKeyResolver.Resolve(Subject.Breaking, null));
        Assert.Null(CourseKeyResolver.Resolve(new Subject { Name = "" }, null));
        Assert.Null(CourseKeyResolver.Resolve(new Subject { Name = "   " }, null));
        Assert.Null(CourseKeyResolver.Resolve(new Subject { Name = null! }, null));
    }

    [Fact]
    public void 引用命中_应解析为GUID键()
    {
        var math = new Subject { Name = "数学" };
        var guid = Guid.NewGuid();
        var subjects = new Dictionary<Guid, Subject>
        {
            [Guid.NewGuid()] = new Subject { Name = "英语" },
            [guid] = math
        };

        var resolved = CourseKeyResolver.Resolve(math, subjects);

        Assert.NotNull(resolved);
        Assert.Equal("g:" + guid.ToString("D"), resolved!.Value.Key);
        Assert.Equal("数学", resolved.Value.Name);
    }

    [Fact]
    public void 引用未命中但名称相同_应按名称匹配GUID键()
    {
        var guid = Guid.NewGuid();
        var fromProfile = new Subject { Name = "数学" };
        var subjects = new Dictionary<Guid, Subject>
        {
            [guid] = fromProfile
        };
        var current = new Subject { Name = "数学" };

        var resolved = CourseKeyResolver.Resolve(current, subjects);

        Assert.NotNull(resolved);
        Assert.Equal("g:" + guid.ToString("D"), resolved!.Value.Key);
        Assert.Equal("数学", resolved.Value.Name);
    }

    [Fact]
    public void 名称匹配应忽略首尾空白()
    {
        var guid = Guid.NewGuid();
        var subjects = new Dictionary<Guid, Subject>
        {
            [guid] = new Subject { Name = " 数学 " }
        };
        var current = new Subject { Name = "数学" };

        var resolved = CourseKeyResolver.Resolve(current, subjects);

        Assert.NotNull(resolved);
        Assert.Equal("g:" + guid.ToString("D"), resolved!.Value.Key);
        Assert.Equal("数学", resolved.Value.Name);
    }

    [Fact]
    public void 科目改名后_引用仍命中GUID且返回新名称()
    {
        var guid = Guid.NewGuid();
        var math = new Subject { Name = "数学" };
        var subjects = new Dictionary<Guid, Subject> { [guid] = math };

        var before = CourseKeyResolver.Resolve(math, subjects);
        Assert.Equal("g:" + guid.ToString("D"), before!.Value.Key);

        math.Name = "高等数学";
        var after = CourseKeyResolver.Resolve(math, subjects);

        Assert.NotNull(after);
        Assert.Equal("g:" + guid.ToString("D"), after!.Value.Key);
        Assert.Equal("高等数学", after.Value.Name);
    }

    [Fact]
    public void 未找到GUID_应回退规范化名称键()
    {
        var math = new Subject { Name = "  数学  " };

        var withoutProfile = CourseKeyResolver.Resolve(math, null);
        Assert.NotNull(withoutProfile);
        Assert.Equal("n:数学", withoutProfile!.Value.Key);
        Assert.Equal("数学", withoutProfile.Value.Name);

        var subjects = new Dictionary<Guid, Subject>
        {
            [Guid.NewGuid()] = new Subject { Name = "英语" }
        };
        var notFound = CourseKeyResolver.Resolve(math, subjects);
        Assert.NotNull(notFound);
        Assert.Equal("n:数学", notFound!.Value.Key);
    }

    [Fact]
    public void 名称规范化应处理大小写全半角与连续空白()
    {
        Assert.Equal("abc", CourseKeyResolver.NormalizeName("  ABC  "));
        Assert.Equal("abc", CourseKeyResolver.NormalizeName("ＡＢＣ"));
        Assert.Equal("数学1", CourseKeyResolver.NormalizeName("数学１"));
        Assert.Equal("math class", CourseKeyResolver.NormalizeName("  Math   Class "));
        Assert.Equal("math class", CourseKeyResolver.NormalizeName("Math\t\nClass"));
        Assert.Equal("", CourseKeyResolver.NormalizeName(null));
    }

    [Fact]
    public void 名称回退应使用规范化键但保留原始名称()
    {
        var subject = new Subject { Name = "  Math   Class " };

        var resolved = CourseKeyResolver.Resolve(subject, null);

        Assert.NotNull(resolved);
        Assert.Equal("n:math class", resolved!.Value.Key);
        Assert.Equal("Math   Class", resolved.Value.Name);
    }

    [Fact]
    public void IsValidSubject_区分占位科目与空名称()
    {
        Assert.False(CourseKeyResolver.IsValidSubject(null));
        Assert.False(CourseKeyResolver.IsValidSubject(Subject.Fallback));
        Assert.False(CourseKeyResolver.IsValidSubject(Subject.Empty));
        Assert.False(CourseKeyResolver.IsValidSubject(Subject.Breaking));
        Assert.False(CourseKeyResolver.IsValidSubject(new Subject { Name = " " }));
        Assert.True(CourseKeyResolver.IsValidSubject(new Subject { Name = "数学" }));
    }
}
