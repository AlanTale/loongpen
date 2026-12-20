using System.Collections.Concurrent;
using System.Net.Sockets;
using System.Text;
using ClassIsland.Shared.Enums;
using ClassIsland.Shared.Models.Profile;
using Loongpen.ClassIsland.CourseCollab.Abstractions;
using Loongpen.ClassIsland.CourseCollab.Models;

namespace Loongpen.ClassIsland.CourseCollab.Tests;

/// <summary>测试用临时目录：创建在系统临时目录下，Dispose 时递归清理。</summary>
internal sealed class TempDir : IDisposable
{
    public string Path { get; }

    public TempDir()
    {
        Path = System.IO.Path.Combine(System.IO.Path.GetTempPath(), "lpcc-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(Path);
    }

    public string Combine(params string[] parts)
    {
        var result = Path;
        foreach (var part in parts)
        {
            result = System.IO.Path.Combine(result, part);
        }
        return result;
    }

    public void Dispose()
    {
        try
        {
            if (Directory.Exists(Path))
            {
                Directory.Delete(Path, recursive: true);
            }
        }
        catch
        {
            // 测试清理失败不影响结果
        }
    }
}

/// <summary>宽松轮询等待工具，避免固定 sleep 导致的偶发失败。</summary>
internal static class Wait
{
    public static bool Until(Func<bool> condition, int timeoutMs = 3000, int intervalMs = 10)
    {
        var deadline = Environment.TickCount64 + timeoutMs;
        while (true)
        {
            try
            {
                if (condition()) return true;
            }
            catch
            {
                // 条件读取期间可能出现并发修改，重试即可
            }
            if (Environment.TickCount64 >= deadline) return false;
            Thread.Sleep(intervalMs);
        }
    }
}

/// <summary>ICurrentSubjectProvider 的测试假实现。</summary>
internal sealed class FakeSubjectProvider : ICurrentSubjectProvider
{
    public Subject? CurrentSubject { get; set; }
    public TimeState CurrentState { get; set; } = TimeState.None;
    public bool IsClassPlanLoaded { get; set; } = true;
    public bool IsClassPlanEnabled { get; set; } = true;
    public IReadOnlyDictionary<Guid, Subject>? Subjects { get; set; }

    public event EventHandler? Changed;

    public void RaiseChanged()
    {
        Changed?.Invoke(this, EventArgs.Empty);
    }
}

/// <summary>ICourseStateService 的测试假实现。</summary>
internal sealed class FakeCourseStateService : ICourseStateService
{
    private CourseSnapshot _current = new()
    {
        State = CourseStateKind.Disabled,
        CourseKey = "",
        CourseName = "",
        UpdatedAt = DateTimeOffset.UtcNow
    };

    public CourseSnapshot Current => _current;

    public event EventHandler<CourseSnapshot>? StateChanged;

    public int StartCount { get; private set; }
    public int StopCount { get; private set; }
    public int NotifyConfigChangedCount { get; private set; }

    /// <summary>静默设置当前快照（不触发事件）</summary>
    public void SetSilent(CourseSnapshot snapshot)
    {
        _current = snapshot;
    }

    /// <summary>设置当前快照并触发 StateChanged</summary>
    public void Raise(CourseSnapshot snapshot)
    {
        _current = snapshot;
        StateChanged?.Invoke(this, snapshot);
    }

    public void Start() => StartCount++;

    public void Stop() => StopCount++;

    public void NotifyConfigChanged() => NotifyConfigChangedCount++;
}

/// <summary>
/// 测试用 Unix 域套接字服务端：接受连接、按行读取消息并记录。
/// </summary>
internal sealed class TestUnixSocketServer : IDisposable
{
    private readonly Socket _listener;
    private readonly string _socketPath;
    private readonly CancellationTokenSource _cts = new();
    private volatile bool _disposed;

    public ConcurrentQueue<string> Received { get; } = new();

    public TestUnixSocketServer(string socketPath)
    {
        _socketPath = socketPath;
        var dir = Path.GetDirectoryName(socketPath);
        if (!string.IsNullOrEmpty(dir))
        {
            Directory.CreateDirectory(dir);
        }
        if (File.Exists(socketPath))
        {
            try { File.Delete(socketPath); } catch { /* 忽略 */ }
        }
        _listener = new Socket(AddressFamily.Unix, SocketType.Stream, ProtocolType.Unspecified);
        _listener.Bind(new UnixDomainSocketEndPoint(socketPath));
        _listener.Listen(16);
        Task.Run(AcceptLoop);
    }

    public bool WaitForCount(int count, int timeoutMs = 3000)
    {
        return Wait.Until(() => Received.Count >= count, timeoutMs);
    }

    public List<string> Snapshot()
    {
        return Received.ToList();
    }

    private void AcceptLoop()
    {
        while (!_disposed)
        {
            Socket client;
            try
            {
                client = _listener.Accept();
            }
            catch
            {
                break;
            }
            _ = Task.Run(() => HandleClient(client));
        }
    }

    private void HandleClient(Socket client)
    {
        try
        {
            using (client)
            {
                client.ReceiveTimeout = 2000;
                using var ms = new MemoryStream();
                var buffer = new byte[4096];
                while (true)
                {
                    int n;
                    try
                    {
                        n = client.Receive(buffer);
                    }
                    catch
                    {
                        break;
                    }
                    if (n <= 0) break;
                    ms.Write(buffer, 0, n);
                    if (Array.IndexOf(buffer, (byte)'\n', 0, n) >= 0) break;
                }
                var text = Encoding.UTF8.GetString(ms.ToArray());
                var line = text.TrimEnd('\n');
                if (!string.IsNullOrEmpty(line))
                {
                    Received.Enqueue(line);
                }
            }
        }
        catch
        {
            // 测试服务端忽略连接处理异常
        }
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        try { _cts.Cancel(); } catch { /* 忽略 */ }
        try { _listener.Close(); } catch { /* 忽略 */ }
        try
        {
            if (File.Exists(_socketPath))
            {
                File.Delete(_socketPath);
            }
        }
        catch
        {
            // 忽略清理失败
        }
        _cts.Dispose();
    }
}
