using ClassIsland.Core;
using ClassIsland.Core.Abstractions;
using ClassIsland.Core.Abstractions.Services;
using ClassIsland.Core.Attributes;
using ClassIsland.Core.Extensions.Registry;
using ClassIsland.Shared;
using Loongpen.ClassIsland.CourseCollab.Abstractions;
using Loongpen.ClassIsland.CourseCollab.Helpers;
using Loongpen.ClassIsland.CourseCollab.Models;
using Loongpen.ClassIsland.CourseCollab.Services;
using Loongpen.ClassIsland.CourseCollab.Views.SettingsPages;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.Hosting;

namespace Loongpen.ClassIsland.CourseCollab;

/// <summary>
/// 课程批注协作插件入口：注册配置存储、课程状态服务、单向下发器与设置页，
/// 并在应用启动后启动订阅、应用退出时执行同步清理（不执行异步操作）。
/// </summary>
[PluginEntrance]
public sealed class Plugin : PluginBase
{
    private CourseProfileStore? _store;
    private CourseStateService? _stateService;
    private ICourseStateService? _stateServiceInterface;
    private CollabPublisher? _publisher;
    private bool _wired;

    /// <inheritdoc />
    public override void Initialize(HostBuilderContext context, IServiceCollection services)
    {
        string? configFolder = null;
        try
        {
            configFolder = PluginConfigFolder;
        }
        catch
        {
            configFolder = null;
        }

        if (string.IsNullOrEmpty(configFolder))
        {
            // 正常运行时 PluginConfigFolder 由宿主提供；测试或异常环境下回退到临时目录
            configFolder = Path.Combine(Path.GetTempPath(), $"LoongpenCourseCollab_{Guid.NewGuid():N}");
            try
            {
                Directory.CreateDirectory(configFolder);
            }
            catch
            {
                // 创建失败时后续存储会自行记录并回退默认配置
            }
        }

        PluginLog.Configure(configFolder);
        PluginLog.Info("课程批注协作插件初始化中");

        // 配置存储：构造即加载 course-profiles.json（损坏时备份并回退默认配置）
        var store = new CourseProfileStore(configFolder!);
        _store = store;
        services.AddSingleton(store);

        // 当前科目提供者：适配 ILessonsService / IProfileService，隔离含 internal 成员的接口
        services.AddSingleton<ICurrentSubjectProvider>(sp =>
            new CurrentSubjectFromLessonsProvider(
                sp.GetRequiredService<ILessonsService>(),
                sp.GetRequiredService<IProfileService>()));

        // 课程状态服务：先注册具体类，再让接口指向同一单例
        services.AddSingleton<CourseStateService>(sp =>
            new CourseStateService(
                sp.GetRequiredService<ICurrentSubjectProvider>(),
                () => _store != null && _store.IsCollabEnabled()));
        services.AddSingleton<ICourseStateService>(sp => sp.GetRequiredService<CourseStateService>());

        // 单向下发器
        services.AddSingleton<CollabPublisher>(sp =>
            new CollabPublisher(
                sp.GetRequiredService<CourseProfileStore>(),
                sp.GetRequiredService<ICourseStateService>()));

        // 注册设置页到 ClassIsland 设置窗口（扩展设置类别）
        services.AddSettingsPage<CourseCollabSettingsPage>();

        try
        {
            AppBase.Current.AppStarted += OnAppStarted;
            AppBase.Current.AppStopping += OnAppStopping;
        }
        catch (Exception ex)
        {
            PluginLog.Error("订阅应用生命周期事件失败", ex);
        }
    }

    private void OnAppStarted(object? sender, EventArgs e)
    {
        try
        {
            // 按官方规范：优先使用 TryGetService 获取服务，避免服务未注册时抛异常
            var store = IAppHost.TryGetService<CourseProfileStore>() ?? _store;
            var stateService = IAppHost.TryGetService<CourseStateService>();
            var stateInterface = IAppHost.TryGetService<ICourseStateService>() ?? stateService;
            var publisher = IAppHost.TryGetService<CollabPublisher>();

            _store = store;
            _stateService = stateService;
            _stateServiceInterface = stateInterface;
            _publisher = publisher;

            if (store != null && stateInterface != null && publisher != null)
            {
                // 配置变化：通知课程状态服务重算（防抖），并立即唤醒下发器
                store.ConfigChanged += OnConfigChanged;
                // 课程状态变化：唤醒下发器发送最新快照（发布器内部同样订阅了这两个事件，会合并为同一次最新快照下发）
                stateInterface.StateChanged += OnStateChanged;
                _wired = true;
            }

            try
            {
                stateInterface?.Start();
            }
            catch (Exception ex)
            {
                PluginLog.Error("启动课程状态服务失败", ex);
            }

            try
            {
                publisher?.Start();
            }
            catch (Exception ex)
            {
                PluginLog.Error("启动下发器失败", ex);
            }

            PluginLog.Info("课程批注协作插件已启动");
        }
        catch (Exception ex)
        {
            PluginLog.Error("课程批注协作插件启动失败", ex);
        }
    }

    private void OnConfigChanged(object? sender, EventArgs e)
    {
        try
        {
            _stateService?.NotifyConfigChanged();
            _publisher?.RequestResend();
        }
        catch (Exception ex)
        {
            PluginLog.Error("处理配置变更失败", ex);
        }
    }

    private void OnStateChanged(object? sender, CourseSnapshot snapshot)
    {
        try
        {
            _publisher?.RequestResend();
        }
        catch (Exception ex)
        {
            PluginLog.Error("处理课程状态变化失败", ex);
        }
    }

    private void OnAppStopping(object? sender, EventArgs e)
    {
        // 应用退出阶段只做同步清理，禁止任何异步等待
        try
        {
            if (_wired)
            {
                try
                {
                    if (_stateServiceInterface != null)
                    {
                        _stateServiceInterface.StateChanged -= OnStateChanged;
                    }
                    if (_store != null)
                    {
                        _store.ConfigChanged -= OnConfigChanged;
                    }
                }
                catch (Exception ex)
                {
                    PluginLog.Error("取消事件订阅失败", ex);
                }
                _wired = false;
            }

            try
            {
                _publisher?.Stop();
            }
            catch (Exception ex)
            {
                PluginLog.Error("停止下发器失败", ex);
            }

            try
            {
                _stateServiceInterface?.Stop();
            }
            catch (Exception ex)
            {
                PluginLog.Error("停止课程状态服务失败", ex);
            }

            try
            {
                _store?.SaveNow();
            }
            catch (Exception ex)
            {
                PluginLog.Error("退出前保存配置失败", ex);
            }

            try
            {
                _store?.Dispose();
            }
            catch (Exception ex)
            {
                PluginLog.Error("释放配置存储失败", ex);
            }

            try
            {
                _publisher?.Dispose();
            }
            catch (Exception ex)
            {
                PluginLog.Error("释放下发器失败", ex);
            }

            try
            {
                (_stateService as IDisposable)?.Dispose();
            }
            catch (Exception ex)
            {
                PluginLog.Error("释放课程状态服务失败", ex);
            }

            PluginLog.Info("课程批注协作插件已停止");
        }
        catch (Exception ex)
        {
            PluginLog.Error("课程批注协作插件停止清理失败", ex);
        }
        finally
        {
            try
            {
                AppBase.Current.AppStarted -= OnAppStarted;
                AppBase.Current.AppStopping -= OnAppStopping;
            }
            catch
            {
                // 取消生命周期订阅失败不影响退出
            }
        }
    }
}
