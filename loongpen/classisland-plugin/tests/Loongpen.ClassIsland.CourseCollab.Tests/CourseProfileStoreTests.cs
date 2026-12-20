using Loongpen.ClassIsland.CourseCollab.Models;
using Loongpen.ClassIsland.CourseCollab.Services;
using Xunit;

namespace Loongpen.ClassIsland.CourseCollab.Tests;

public class CourseProfileStoreTests
{
    [Fact]
    public void 文件不存在时_应返回默认配置()
    {
        using var temp = new TempDir();
        var store = new CourseProfileStore(temp.Combine("config"));
        using (store)
        {
            Assert.Equal(1, store.Config.SchemaVersion);
            Assert.True(store.Config.Enabled);
            Assert.Empty(store.Config.Courses);
            Assert.Equal(Path.Combine(temp.Combine("config"), "course-profiles.json"), store.FilePath);
        }
    }

    [Fact]
    public void SaveNow_应写入camelCase字段并保留中文原文_且可回读()
    {
        using var temp = new TempDir();
        var folder = temp.Combine("config");
        var guid = Guid.NewGuid();
        var key = "g:" + guid.ToString("D");
        var store = new CourseProfileStore(folder);
        using (store)
        {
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
                    PenColor = "blue",
                    EraserSize = 128
                }
            };
            store.SaveNow();
        }

        var path = Path.Combine(folder, "course-profiles.json");
        Assert.True(File.Exists(path));
        var json = File.ReadAllText(path);

        // 顶层与 profile 字段均为 camelCase
        Assert.Contains("\"schemaVersion\": 1", json);
        Assert.Contains("\"enabled\": true", json);
        Assert.Contains("\"courses\"", json);
        // 全局默认已移至 loongpen，不再写入插件配置
        Assert.DoesNotContain("\"global\"", json);
        Assert.Contains("\"subjectName\": \"数学\"", json);
        Assert.Contains("\"collapsed\": true", json);
        Assert.Contains("\"mode\": \"pen\"", json);
        Assert.Contains("\"penKind\": \"hard\"", json);
        Assert.Contains("\"penWidth\": 8", json);
        Assert.Contains("\"penColor\": \"blue\"", json);
        Assert.Contains("\"eraserSize\": 128", json);
        // 不允许出现 PascalCase 字段名
        Assert.DoesNotContain("\"SchemaVersion\"", json);
        Assert.DoesNotContain("\"PenKind\"", json);
        // 中文必须保留原文而不是 \uXXXX 转义
        Assert.DoesNotContain("\\u6570\\u5b66", json);

        // 回读应还原所有字段
        using var reloaded = new CourseProfileStore(folder);
        var entry = reloaded.Config.Courses[key];
        Assert.Equal("数学", entry.SubjectName);
        Assert.True(entry.Enabled);
        Assert.NotNull(entry.Profile);
        Assert.True(entry.Profile!.Collapsed);
        Assert.Equal("pen", entry.Profile.Mode);
        Assert.Equal("hard", entry.Profile.PenKind);
        Assert.Equal(8, entry.Profile.PenWidth);
        Assert.Equal("blue", entry.Profile.PenColor);
        Assert.Equal(128, entry.Profile.EraserSize);
    }

    [Fact]
    public void SaveNow_后台保存应归一化副本_不得改写运行中的配置模型()
    {
        using var temp = new TempDir();
        var folder = temp.Combine("config");
        var key = "g:" + Guid.NewGuid().ToString("D");
        using var store = new CourseProfileStore(folder);
        var liveProfile = new CourseProfile
        {
            Mode = "pen",
            PenWidth = 99, // 越界值：落盘前需在副本上归一化为 20
            QuickColors = new List<string> { "green", "red", "black" }
        };
        var liveColors = liveProfile.QuickColors;
        store.Config.Courses[key] = new CourseProfileEntry
        {
            SubjectName = "数学",
            Enabled = true,
            Profile = liveProfile
        };

        store.SaveNow();

        // 运行中模型保持原样（特别是列表实例不得被后台线程替换）
        Assert.Same(liveColors, liveProfile.QuickColors);
        Assert.Equal(99, liveProfile.PenWidth);
        Assert.Equal(new[] { "green", "red", "black" }, liveColors);

        // 落盘内容仍应是归一化后的结果
        var json = File.ReadAllText(Path.Combine(folder, "course-profiles.json"));
        Assert.Contains("\"penWidth\": 20", json);
        Assert.Contains("\"quickColors\"", json);

        using var reloaded = new CourseProfileStore(folder);
        Assert.Equal(20, reloaded.Config.Courses[key].Profile!.PenWidth);
        Assert.Equal(new[] { "green", "red", "black" }, reloaded.Config.Courses[key].Profile!.QuickColors);
    }

    [Fact]
    public void 防抖保存_连续变更应合并为一次写入()
    {
        using var temp = new TempDir();
        var folder = temp.Combine("config");
        var store = new CourseProfileStore(folder, TimeSpan.FromMilliseconds(120));
        using (store)
        {
            var savedCount = 0;
            store.Saved += (_, _) => Interlocked.Increment(ref savedCount);
            var path = Path.Combine(folder, "course-profiles.json");

            store.Config.Courses["n:test"] = new CourseProfileEntry
            {
                SubjectName = "测试",
                Enabled = true,
                Profile = new CourseProfile { PenWidth = 10 }
            };
            store.NotifyConfigChanged();
            // 刚通知时防抖窗口未到，不应立即写盘
            Assert.False(File.Exists(path));

            for (var i = 0; i < 4; i++)
            {
                Thread.Sleep(15);
                store.Config.Courses["n:test"].Profile!.PenWidth = 10 + i;
                store.NotifyConfigChanged();
            }

            Assert.True(Wait.Until(() => File.Exists(path), 3000));
            Assert.True(Wait.Until(() => Volatile.Read(ref savedCount) == 1, 3000));
            // 额外等待一个防抖周期，确认没有重复写入
            Thread.Sleep(250);
            Assert.Equal(1, Volatile.Read(ref savedCount));

            store.SaveNow();
            Assert.Equal(2, Volatile.Read(ref savedCount));
            using var reloaded = new CourseProfileStore(folder);
            Assert.Equal(13, reloaded.Config.Courses["n:test"].Profile!.PenWidth);
        }
    }

    [Fact]
    public void SaveNow_应取消防抖并立即写入()
    {
        using var temp = new TempDir();
        var folder = temp.Combine("config");
        var store = new CourseProfileStore(folder, TimeSpan.FromMilliseconds(300));
        using (store)
        {
            var savedCount = 0;
            store.Saved += (_, _) => Interlocked.Increment(ref savedCount);
            var path = Path.Combine(folder, "course-profiles.json");

            store.Config.Courses["n:test"] = new CourseProfileEntry
            {
                SubjectName = "测试",
                Enabled = true,
                Profile = new CourseProfile { PenColor = "green" }
            };
            store.NotifyConfigChanged();
            Assert.False(File.Exists(path));

            store.SaveNow();

            Assert.True(File.Exists(path));
            Assert.Equal(1, Volatile.Read(ref savedCount));

            // 等待超过防抖周期，确认之前的定时器已被取消，不会再次写入
            Thread.Sleep(450);
            Assert.Equal(1, Volatile.Read(ref savedCount));
        }
    }

    [Fact]
    public void 损坏JSON_应备份并回退默认配置()
    {
        using var temp = new TempDir();
        var folder = temp.Combine("config");
        Directory.CreateDirectory(folder);
        var path = Path.Combine(folder, "course-profiles.json");
        const string corruptContent = "这不是合法的 JSON {{{";
        File.WriteAllText(path, corruptContent);

        using var store = new CourseProfileStore(folder);

        Assert.True(store.Config.Enabled);
        Assert.Equal(1, store.Config.SchemaVersion);
        Assert.Empty(store.Config.Courses);

        var backups = Directory.GetFiles(folder, "course-profiles.json.corrupt.*.bak");
        Assert.Single(backups);
        Assert.Equal(corruptContent, File.ReadAllText(backups[0]));
        var match = System.Text.RegularExpressions.Regex.Match(
            System.IO.Path.GetFileName(backups[0]),
            @"^course-profiles\.json\.corrupt\.\d{14}\.bak$");
        Assert.True(match.Success, $"备份文件名不符合规范: {Path.GetFileName(backups[0])}");
    }

    [Fact]
    public void 反序列化为Null_应备份并回退默认配置()
    {
        using var temp = new TempDir();
        var folder = temp.Combine("config");
        Directory.CreateDirectory(folder);
        var path = Path.Combine(folder, "course-profiles.json");
        File.WriteAllText(path, "null");

        using var store = new CourseProfileStore(folder);

        Assert.True(store.Config.Enabled);
        var backups = Directory.GetFiles(folder, "course-profiles.json.corrupt.*.bak");
        Assert.Single(backups);
        Assert.Equal("null", File.ReadAllText(backups[0]));
    }

    [Fact]
    public void 读取时应归一化缺失与越界字段()
    {
        using var temp = new TempDir();
        var folder = temp.Combine("config");
        Directory.CreateDirectory(folder);
        var path = Path.Combine(folder, "course-profiles.json");
        File.WriteAllText(path, """
        {
          "schemaVersion": 0,
          "enabled": true,
          "global": {
            "enabled": true,
            "profile": {
              "collapsed": true,
              "mode": "invalid",
              "penKind": "invalid",
              "penWidth": 999,
              "penColor": "purple",
              "eraserSize": 77
            }
          },
          "courses": {
            "n:broken": { "subjectName": null, "enabled": true, "profile": null },
            "n:math": {
              "subjectName": "数学",
              "enabled": true,
              "profile": {
                "mode": "pen",
                "penKind": "hard",
                "penWidth": -3,
                "penColor": "blue",
                "eraserSize": 32
              }
            }
          }
        }
        """);

        using var store = new CourseProfileStore(folder);

        Assert.Equal(1, store.Config.SchemaVersion);

        var broken = store.Config.Courses["n:broken"];
        Assert.Equal("", broken.SubjectName);
        Assert.False(broken.Enabled);
        Assert.Null(broken.Profile);

        var math = store.Config.Courses["n:math"];
        Assert.Equal("数学", math.SubjectName);
        Assert.True(math.Enabled);
        Assert.NotNull(math.Profile);
        Assert.Equal("pen", math.Profile!.Mode);
        Assert.Equal("hard", math.Profile.PenKind);
        Assert.Equal(1, math.Profile.PenWidth);
        Assert.Equal("blue", math.Profile.PenColor);
        Assert.Equal(32, math.Profile.EraserSize);
    }

    [Fact]
    public void 保存失败_应触发SaveFailed且不抛出异常()
    {
        using var temp = new TempDir();
        // 用同名文件占住目录路径，使配置目录无法创建
        var blocker = temp.Combine("blocker");
        File.WriteAllText(blocker, "x");
        var folder = Path.Combine(blocker, "config");

        using var store = new CourseProfileStore(folder);
        Exception? captured = null;
        store.SaveFailed += (_, ex) => captured = ex;

        var exception = Record.Exception(() => store.SaveNow());

        Assert.Null(exception);
        Assert.NotNull(captured);
    }

    [Fact]
    public void Dispose_应停止未触发的防抖定时器()
    {
        using var temp = new TempDir();
        var folder = temp.Combine("config");
        var store = new CourseProfileStore(folder, TimeSpan.FromMilliseconds(100));
        store.Config.Courses["n:test"] = new CourseProfileEntry
        {
            SubjectName = "测试",
            Enabled = true,
            Profile = new CourseProfile { PenWidth = 12 }
        };
        store.NotifyConfigChanged();
        store.Dispose();

        Thread.Sleep(260);

        Assert.False(File.Exists(Path.Combine(folder, "course-profiles.json")));
    }

    [Fact]
    public void NotifyConfigChanged_应触发事件并归一化配置()
    {
        using var temp = new TempDir();
        using var store = new CourseProfileStore(temp.Combine("config"));
        var changedCount = 0;
        store.ConfigChanged += (_, _) => Interlocked.Increment(ref changedCount);

        store.Config.Courses["n:test"] = new CourseProfileEntry
        {
            SubjectName = "测试",
            Enabled = true,
            Profile = new CourseProfile { PenWidth = 999, Mode = "bad" }
        };
        store.NotifyConfigChanged();

        Assert.Equal(1, Volatile.Read(ref changedCount));
        Assert.Equal(20, store.Config.Courses["n:test"].Profile!.PenWidth);
        Assert.Equal("none", store.Config.Courses["n:test"].Profile!.Mode);
        // 清理定时器，避免退出后仍有写入
        store.Dispose();
    }

    [Fact]
    public void SnapshotConfig_应为独立深拷贝_且IsCollabEnabled同步读取总开关()
    {
        using var temp = new TempDir();
        using var store = new CourseProfileStore(temp.Combine("config"));
        var key = "g:" + Guid.NewGuid().ToString("D");
        lock (store.SyncRoot)
        {
            store.Config.Courses[key] = new CourseProfileEntry
            {
                SubjectName = "数学",
                Enabled = true,
                Profile = new CourseProfile { Mode = "pen", PenWidth = 8 }
            };
        }
        store.NotifyConfigChanged();

        var snapshot = store.SnapshotConfig();
        Assert.Equal("数学", snapshot.Courses[key].SubjectName);
        Assert.Equal(8, snapshot.Courses[key].Profile!.PenWidth);
        Assert.True(store.IsCollabEnabled());

        // 修改快照或原配置互不影响
        snapshot.Courses[key].Profile!.PenWidth = 3;
        snapshot.Courses.Remove(key);
        Assert.Equal(8, store.Config.Courses[key].Profile!.PenWidth);
        Assert.True(store.Config.Courses.ContainsKey(key));

        lock (store.SyncRoot)
        {
            store.Config.Enabled = false;
        }
        Assert.False(store.IsCollabEnabled());
        Assert.True(store.SnapshotConfig().Enabled == false);
        Assert.True(snapshot.Enabled);
    }
}
