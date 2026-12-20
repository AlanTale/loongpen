using System.Net.Sockets;
using Loongpen.ClassIsland.CourseCollab.Abstractions;
using Loongpen.ClassIsland.CourseCollab.Helpers;
using Loongpen.ClassIsland.CourseCollab.Models;

namespace Loongpen.ClassIsland.CourseCollab.Services;

/// <summary>
/// 单向下发器：在后台任务中把最新待用预设通过本机 Unix 域套接字发送给 loongpen。
/// 只保留最新快照；发送失败进入退避重试；连接恢复后立即补发；稳定连接期间按心跳周期重发同版本快照。
/// 不等待也不解析回执，任何失败都不会抛出到调用线程。
/// </summary>
public sealed class CollabPublisher : IDisposable
{
    /// <summary>默认心跳周期（同版本重发间隔）</summary>
    public static readonly TimeSpan DefaultHeartbeat = TimeSpan.FromSeconds(5);

    /// <summary>默认初始重连退避</summary>
    public static readonly TimeSpan DefaultInitialBackoff = TimeSpan.FromSeconds(1);

    /// <summary>默认最大重连退避</summary>
    public static readonly TimeSpan DefaultMaxBackoff = TimeSpan.FromSeconds(5);

    private const int ConnectTimeoutMs = 1000;
    private const int SendTimeoutMs = 1000;
    private const int MaxCourseNameLength = 80;

    private readonly CourseProfileStore _store;
    private readonly ICourseStateService _stateService;
    private readonly string _socketPath;
    private readonly TimeSpan _heartbeat;
    private readonly TimeSpan _initialBackoff;
    private readonly TimeSpan _maxBackoff;
    private readonly SemaphoreSlim _wakeSignal = new(0);
    private readonly object _lifecycleLock = new();
    private readonly object _statusLock = new();
    private readonly object _revisionLock = new();

    private CancellationTokenSource? _cts;
    private Task? _worker;
    private bool _started;
    private bool _disposed;
    private bool _sourcesHooked;
    private long _revision;
    private string? _lastPayloadKey;
    private CollabPublishStatus _status;

    /// <summary>下发状态变化（含成功、失败、心跳重发）时触发</summary>
    public event EventHandler<CollabPublishStatus>? StatusChanged;

    /// <summary>当前下发状态快照</summary>
    public CollabPublishStatus Status
    {
        get
        {
            lock (_statusLock)
            {
                return _status;
            }
        }
    }

    /// <summary>当前使用的套接字路径</summary>
    public string SocketPath => _socketPath;

    /// <param name="store">课程配置存储</param>
    /// <param name="stateService">课程状态服务</param>
    /// <param name="socketPath">套接字路径；为空时按 <see cref="CollabSocketPath.Resolve()"/> 解析</param>
    /// <param name="heartbeat">心跳周期，默认 5s</param>
    /// <param name="initialBackoff">初始退避，默认 1s</param>
    /// <param name="maxBackoff">最大退避，默认 5s</param>
    public CollabPublisher(
        CourseProfileStore store,
        ICourseStateService stateService,
        string? socketPath = null,
        TimeSpan? heartbeat = null,
        TimeSpan? initialBackoff = null,
        TimeSpan? maxBackoff = null)
    {
        _store = store ?? throw new ArgumentNullException(nameof(store));
        _stateService = stateService ?? throw new ArgumentNullException(nameof(stateService));
        _socketPath = socketPath ?? CollabSocketPath.Resolve() ?? "";

        _heartbeat = heartbeat ?? DefaultHeartbeat;
        if (_heartbeat <= TimeSpan.Zero) _heartbeat = DefaultHeartbeat;

        _initialBackoff = initialBackoff ?? DefaultInitialBackoff;
        if (_initialBackoff <= TimeSpan.Zero) _initialBackoff = TimeSpan.FromMilliseconds(10);

        _maxBackoff = maxBackoff ?? DefaultMaxBackoff;
        if (_maxBackoff < _initialBackoff) _maxBackoff = _initialBackoff;

        _status = new CollabPublishStatus
        {
            Enabled = SafeReadEnabled(),
            Connected = false,
            LastResultText = "尚未发送",
            LastSentAt = null,
            Revision = 0,
            Snapshot = null,
            SocketPath = _socketPath
        };
    }

    /// <summary>
    /// 启动后台下发任务（幂等：重复调用忽略）。启动后立即发送一次当前快照。
    /// </summary>
    public void Start()
    {
        lock (_lifecycleLock)
        {
            if (_disposed || _started) return;
            _started = true;
            // 清理上一次停止前可能残留的信号
            while (_wakeSignal.Wait(0))
            {
                // 丢弃残留计数
            }
            _stateService.StateChanged += OnStateChanged;
            _store.ConfigChanged += OnConfigChanged;
            _sourcesHooked = true;
            _cts = new CancellationTokenSource();
            var token = _cts.Token;
            _worker = Task.Run(() => RunLoopAsync(token));
        }
        // 立即唤醒一次，不等心跳周期
        RequestResend();
    }

    /// <summary>
    /// 停止后台下发任务（同步等待退出，可重复调用；供应用退出阶段同步清理使用）。
    /// </summary>
    public void Stop()
    {
        CancellationTokenSource? cts = null;
        Task? worker = null;
        var unhook = false;

        lock (_lifecycleLock)
        {
            if (!_started) return;
            _started = false;
            cts = _cts;
            _cts = null;
            worker = _worker;
            _worker = null;
            if (_sourcesHooked)
            {
                _sourcesHooked = false;
                unhook = true;
            }
        }

        if (unhook)
        {
            try { _stateService.StateChanged -= OnStateChanged; } catch { /* 退订失败不影响退出 */ }
            try { _store.ConfigChanged -= OnConfigChanged; } catch { /* 退订失败不影响退出 */ }
        }

        try { cts?.Cancel(); } catch { /* 已释放则忽略 */ }
        try
        {
            // 唤醒可能处于等待中的后台循环
            if (!_disposed) _wakeSignal.Release();
        }
        catch
        {
            // 信号量已满或已释放，忽略
        }
        try
        {
            worker?.Wait(TimeSpan.FromSeconds(3));
        }
        catch
        {
            // 后台任务退出异常不应影响应用停止
        }
        try { cts?.Dispose(); } catch { /* 忽略释放异常 */ }
    }

    /// <summary>
    /// 请求立即重发最新快照（课程/配置变化或手动重新下发时调用）。未启动时忽略。
    /// </summary>
    public void RequestResend()
    {
        lock (_lifecycleLock)
        {
            if (!_started || _disposed) return;
        }
        try
        {
            _wakeSignal.Release();
        }
        catch (SemaphoreFullException)
        {
            // 已有挂起信号，合并即可
        }
        catch (ObjectDisposedException)
        {
            // 已释放，忽略
        }
    }

    /// <summary>停止任务并释放内部句柄</summary>
    public void Dispose()
    {
        Stop();
        lock (_lifecycleLock)
        {
            if (_disposed) return;
            _disposed = true;
            try { _wakeSignal.Dispose(); } catch { /* 忽略释放异常 */ }
        }
    }

    private void OnStateChanged(object? sender, CourseSnapshot snapshot)
    {
        RequestResend();
    }

    private void OnConfigChanged(object? sender, EventArgs e)
    {
        RequestResend();
    }

    private async Task RunLoopAsync(CancellationToken ct)
    {
        var backoff = _initialBackoff;
        var delay = TimeSpan.Zero;
        var firstRound = true;

        while (!ct.IsCancellationRequested)
        {
            if (!firstRound && delay > TimeSpan.Zero)
            {
                bool signaled;
                try
                {
                    signaled = await _wakeSignal.WaitAsync(delay, ct).ConfigureAwait(false);
                }
                catch (OperationCanceledException)
                {
                    break;
                }
                catch (ObjectDisposedException)
                {
                    break;
                }
                if (signaled)
                {
                    // 退避期间收到新信号：立即用最新负载重试，不等待剩余退避
                    backoff = _initialBackoff;
                }
            }
            firstRound = false;

            // 合并已经排队的重复信号（本轮就会发送最新快照）
            while (_wakeSignal.Wait(0))
            {
                // 丢弃多余唤醒
            }

            if (ct.IsCancellationRequested) break;

            bool ok;
            try
            {
                ok = await TryPublishOnceAsync(ct).ConfigureAwait(false);
            }
            catch (OperationCanceledException)
            {
                break;
            }
            catch (Exception ex)
            {
                PluginLog.Error("下发任务发生未预期异常", ex);
                ok = false;
            }

            if (ok)
            {
                backoff = _initialBackoff;
                delay = _heartbeat;
            }
            else
            {
                delay = backoff;
                var nextTicks = backoff.Ticks * 2;
                var next = TimeSpan.FromTicks(nextTicks);
                if (next > _maxBackoff) next = _maxBackoff;
                if (next < _initialBackoff) next = _initialBackoff;
                backoff = next;
            }
        }
    }

    private async Task<bool> TryPublishOnceAsync(CancellationToken ct)
    {
        // 后台线程读取配置必须使用锁内深拷贝快照，避免与设置页 UI 线程修改产生数据竞争
        var config = _store.SnapshotConfig();
        var snapshot = _stateService.Current;
        var resolved = CoursePresetResolver.Resolve(snapshot, config);
        var enabled = config != null && config.Enabled;

        var payloadKey = CollabMessage.ComputePayloadKey(resolved);
        long revision;
        lock (_revisionLock)
        {
            if (!string.Equals(payloadKey, _lastPayloadKey, StringComparison.Ordinal))
            {
                _revision++;
                _lastPayloadKey = payloadKey;
            }
            revision = _revision;
        }

        var bytes = CollabMessage.SerializeToBytes(resolved, revision);
        var effectivePreset = resolved;
        if (bytes.Length > CollabSocketPath.MaxMessageBytes)
        {
            // 超出大小上限：先把课程名截断到 80 字符再检查
            if (!string.IsNullOrEmpty(resolved.CourseName) && resolved.CourseName.Length > MaxCourseNameLength)
            {
                effectivePreset = new ResolvedPreset
                {
                    Kind = resolved.Kind,
                    WireState = resolved.WireState,
                    CourseKey = resolved.CourseKey,
                    CourseName = resolved.CourseName.Substring(0, MaxCourseNameLength),
                    NextProfile = resolved.NextProfile
                };
                bytes = CollabMessage.SerializeToBytes(effectivePreset, revision);
            }
            if (bytes.Length > CollabSocketPath.MaxMessageBytes)
            {
                PluginLog.Warn($"待下发消息大小 {bytes.Length} 字节超过上限 {CollabSocketPath.MaxMessageBytes}，放弃本次发送");
                PublishStatus(false, "消息过大，已放弃发送", false, null, revision, effectivePreset, enabled);
                return false;
            }
        }

        var outcome = await SendBytesAsync(bytes, ct).ConfigureAwait(false);
        if (outcome.Success)
        {
            PublishStatus(true, "已发送", true, DateTimeOffset.UtcNow, revision, effectivePreset, enabled);
            return true;
        }

        PublishStatus(false, outcome.ResultText, false, null, revision, effectivePreset, enabled);
        return false;
    }

    private async Task<SendOutcome> SendBytesAsync(byte[] bytes, CancellationToken ct)
    {
        var path = _socketPath;
        if (string.IsNullOrEmpty(path))
        {
            return new SendOutcome(false, "未连接");
        }
        if (!File.Exists(path))
        {
            // 套接字文件不存在：loongpen 未启动
            return new SendOutcome(false, "未连接");
        }

        try
        {
            using var socket = new Socket(AddressFamily.Unix, SocketType.Stream, ProtocolType.Unspecified);
            using (var connectCts = CancellationTokenSource.CreateLinkedTokenSource(ct))
            {
                connectCts.CancelAfter(ConnectTimeoutMs);
                try
                {
                    await socket.ConnectAsync(new UnixDomainSocketEndPoint(path), connectCts.Token).ConfigureAwait(false);
                }
                catch (OperationCanceledException) when (!ct.IsCancellationRequested)
                {
                    PluginLog.Warn("连接 loongpen 套接字超时");
                    return new SendOutcome(false, "发送失败");
                }
            }

            var payload = new byte[bytes.Length + 1];
            Buffer.BlockCopy(bytes, 0, payload, 0, bytes.Length);
            payload[bytes.Length] = (byte)'\n';

            using (var sendCts = CancellationTokenSource.CreateLinkedTokenSource(ct))
            {
                sendCts.CancelAfter(SendTimeoutMs);
                var offset = 0;
                while (offset < payload.Length)
                {
                    var sent = await socket.SendAsync(payload.AsMemory(offset), SocketFlags.None, sendCts.Token).ConfigureAwait(false);
                    if (sent <= 0)
                    {
                        throw new SocketException((int)SocketError.ConnectionReset);
                    }
                    offset += sent;
                }
            }

            try
            {
                socket.Shutdown(SocketShutdown.Send);
            }
            catch
            {
                // 对端可能已关闭连接，忽略
            }

            return new SendOutcome(true, "已发送");
        }
        catch (OperationCanceledException) when (ct.IsCancellationRequested)
        {
            throw;
        }
        catch (OperationCanceledException)
        {
            PluginLog.Warn("发送消息到 loongpen 超时");
            return new SendOutcome(false, "发送失败");
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"发送消息到 loongpen 失败: {ex.Message}");
            return new SendOutcome(false, "发送失败");
        }
    }

    private void PublishStatus(
        bool connected,
        string resultText,
        bool sent,
        DateTimeOffset? sentAt,
        long revision,
        ResolvedPreset? snapshot,
        bool enabled)
    {
        CollabPublishStatus status;
        lock (_statusLock)
        {
            status = new CollabPublishStatus
            {
                Enabled = enabled,
                Connected = connected,
                LastResultText = resultText,
                LastSentAt = sent ? (sentAt ?? DateTimeOffset.UtcNow) : _status.LastSentAt,
                Revision = revision,
                Snapshot = snapshot,
                SocketPath = _socketPath
            };
            _status = status;
        }
        RaiseStatusChanged(status);
    }

    private void RaiseStatusChanged(CollabPublishStatus status)
    {
        var handlers = StatusChanged;
        if (handlers == null) return;
        foreach (EventHandler<CollabPublishStatus> handler in handlers.GetInvocationList())
        {
            try
            {
                handler(this, status);
            }
            catch (Exception ex)
            {
                PluginLog.Warn($"下发状态事件处理失败: {ex.Message}");
            }
        }
    }

    private bool SafeReadEnabled()
    {
        try
        {
            return _store.IsCollabEnabled();
        }
        catch
        {
            return false;
        }
    }

    private readonly record struct SendOutcome(bool Success, string ResultText);
}
