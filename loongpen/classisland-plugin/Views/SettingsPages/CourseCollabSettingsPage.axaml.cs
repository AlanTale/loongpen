using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Controls.Shapes;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;
using Avalonia.VisualTree;
using ClassIsland.Core.Abstractions.Controls;
using ClassIsland.Core.Attributes;
using ClassIsland.Core.Enums.SettingsWindow;
using ClassIsland.Shared;
using Loongpen.ClassIsland.CourseCollab.Abstractions;
using Loongpen.ClassIsland.CourseCollab.Helpers;
using Loongpen.ClassIsland.CourseCollab.Models;
using Loongpen.ClassIsland.CourseCollab.Services;

namespace Loongpen.ClassIsland.CourseCollab.Views.SettingsPages;

/// <summary>
/// 课程批注协作设置页：主从双栏布局。
/// 顶部展示协作总开关、生效时机提示与状态条（当前课程、待用课程预设、下发通道、最近下发）；
/// 左侧为搜索框、当前档案科目列表、孤立配置分组与统计；
/// 右侧编辑选中课程的独立批注预设，支持复制到其他课程、恢复默认参数与实时笔迹预览。
/// 全局默认预设由 loongpen 自带设置页维护，未启用独立配置的课程由 loongpen 本地默认兜底。
/// </summary>
[SettingsPageInfo("loongpen.coursecollab.settings", "课程批注协作", SettingsPageCategory.External)]
[HidePageTitle]
public partial class CourseCollabSettingsPage : SettingsPageBase
{
    private CourseProfileStore? _store;
    private ICourseStateService? _stateService;
    private CollabPublisher? _publisher;
    private ICurrentSubjectProvider? _provider;

    private string _selectedKey = "";
    private string _searchQuery = "";
    private string _renderedCurrentKey = "";
    private string _renderedSubjectsSignature = "";
    private bool _updatingUi;
    private bool _subscribed;
    private bool _attached;

    private bool _pendingSave;
    private bool _saveFailed;
    private bool _savedTextInitialized;
    private string _savedText = "已自动保存 · --:--:--";

    private DispatcherTimer? _refreshTimer;
    private readonly List<(Button Button, string Color)> _swatchButtons = new();
    private readonly List<(Button Button, int Slot, string Color)> _quickColorSwatchButtons = new();
    private readonly List<(CheckBox Box, string Key, string Name)> _copyOptions = new();
    private string? _copySourceKey;

    public CourseCollabSettingsPage()
    {
        InitializeComponent();

        _swatchButtons.Add((SwatchBlack, "black"));
        _swatchButtons.Add((SwatchWhite, "white"));
        _swatchButtons.Add((SwatchRed, "red"));
        _swatchButtons.Add((SwatchYellow, "yellow"));
        _swatchButtons.Add((SwatchGreen, "green"));
        _swatchButtons.Add((SwatchBlue, "blue"));

        BuildQuickColorRows();

        // 捕获 Esc 以关闭页内复制弹窗（隧道阶段确保焦点在任意子控件内也能响应）
        AddHandler(KeyDownEvent, OnPageKeyDown, RoutingStrategies.Tunnel);

        try
        {
            InitializeServices();
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"设置页获取服务失败: {ex.Message}");
        }

        try
        {
            RefreshAll();
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"设置页初始化界面失败: {ex.Message}");
        }
    }

    protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
    {
        base.OnAttachedToVisualTree(e);
        _attached = true;
        try
        {
            InitializeServices();
            SubscribeEvents();
            StartRefreshTimer();
            RefreshAll();
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"设置页附加到界面树时初始化失败: {ex.Message}");
        }
    }

    protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e)
    {
        _attached = false;
        UnsubscribeEvents();
        StopRefreshTimer();
        try
        {
            CopyModalOverlay.IsVisible = false;
        }
        catch
        {
            // 关闭弹窗失败不影响卸载
        }
        base.OnDetachedFromVisualTree(e);
    }

    // ────────────────────────────── 服务与事件 ──────────────────────────────

    private static T? TryGetService<T>() where T : class
    {
        try
        {
            return IAppHost.TryGetService<T>();
        }
        catch
        {
            return null;
        }
    }

    private void InitializeServices()
    {
        _store ??= TryGetService<CourseProfileStore>();
        _stateService ??= TryGetService<ICourseStateService>();
        _publisher ??= TryGetService<CollabPublisher>();
        _provider ??= TryGetService<ICurrentSubjectProvider>();

        if (_store != null)
        {
            EnsureConfigShape(_store.Config);
        }

        if (!_savedTextInitialized)
        {
            _savedTextInitialized = true;
            _savedText = ReadInitialSavedText();
        }
    }

    private string ReadInitialSavedText()
    {
        try
        {
            if (_store != null && System.IO.File.Exists(_store.FilePath))
            {
                var time = System.IO.File.GetLastWriteTime(_store.FilePath);
                return $"已自动保存 · {time:HH:mm:ss}";
            }
        }
        catch
        {
            // 读取文件时间失败时使用占位时间
        }
        return "已自动保存 · --:--:--";
    }

    private void SubscribeEvents()
    {
        if (_subscribed) return;
        try
        {
            if (_store != null)
            {
                _store.Saved += OnStoreSaved;
                _store.SaveFailed += OnStoreSaveFailed;
            }
            if (_stateService != null)
            {
                _stateService.StateChanged += OnStateChanged;
            }
            if (_publisher != null)
            {
                _publisher.StatusChanged += OnPublisherStatusChanged;
            }
            if (_provider != null)
            {
                _provider.Changed += OnProviderChanged;
            }
            _subscribed = true;
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"设置页订阅事件失败: {ex.Message}");
        }
    }

    private void UnsubscribeEvents()
    {
        if (!_subscribed) return;
        _subscribed = false;
        try
        {
            if (_store != null)
            {
                _store.Saved -= OnStoreSaved;
                _store.SaveFailed -= OnStoreSaveFailed;
            }
        }
        catch
        {
            // 退订失败不影响卸载
        }
        try
        {
            if (_stateService != null)
            {
                _stateService.StateChanged -= OnStateChanged;
            }
        }
        catch
        {
            // 退订失败不影响卸载
        }
        try
        {
            if (_publisher != null)
            {
                _publisher.StatusChanged -= OnPublisherStatusChanged;
            }
        }
        catch
        {
            // 退订失败不影响卸载
        }
        try
        {
            if (_provider != null)
            {
                _provider.Changed -= OnProviderChanged;
            }
        }
        catch
        {
            // 退订失败不影响卸载
        }
    }

    private void StartRefreshTimer()
    {
        if (_refreshTimer == null)
        {
            _refreshTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
            _refreshTimer.Tick += OnRefreshTimerTick;
        }
        _refreshTimer.Start();
    }

    private void StopRefreshTimer()
    {
        _refreshTimer?.Stop();
    }

    private void OnRefreshTimerTick(object? sender, EventArgs e)
    {
        try
        {
            if (_store == null)
            {
                UpdateStatusStrip();
                return;
            }
            // 兜底检测当前课程与科目列表是否变化（正常由 StateChanged / Provider.Changed 驱动；
            // 档案在插件启动后异步加载或整体替换时也需要刷新左侧列表）
            var subjectRows = ReadSubjects(out _);
            var currentKey = CurrentCourseKey();
            var signature = SubjectsSignature(subjectRows);
            if (!string.Equals(currentKey, _renderedCurrentKey, StringComparison.Ordinal)
                || !string.Equals(signature, _renderedSubjectsSignature, StringComparison.Ordinal))
            {
                RefreshAll(updateSlider: false);
            }
            else
            {
                UpdateStatusStrip();
            }
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"刷新设置页状态失败: {ex.Message}");
        }
    }

    private void OnStoreSaved(object? sender, EventArgs e)
    {
        RunOnUi(() =>
        {
            _pendingSave = false;
            _saveFailed = false;
            SaveErrorBanner.IsVisible = false;
            _savedText = $"已自动保存 · {DateTime.Now:HH:mm:ss}";
            UpdateSavedIndicator();
        });
    }

    private void OnStoreSaveFailed(object? sender, Exception ex)
    {
        PluginLog.Warn($"设置页收到保存失败通知: {ex.Message}");
        RunOnUi(() =>
        {
            _pendingSave = false;
            _saveFailed = true;
            SaveErrorBanner.IsVisible = true;
            UpdateSavedIndicator();
        });
    }

    private void OnStateChanged(object? sender, CourseSnapshot snapshot)
    {
        RunOnUi(() => RefreshAll(updateSlider: false));
    }

    private void OnPublisherStatusChanged(object? sender, CollabPublishStatus status)
    {
        RunOnUi(UpdateStatusStrip);
    }

    private void OnProviderChanged(object? sender, EventArgs e)
    {
        RunOnUi(() => RefreshAll(updateSlider: false));
    }

    private void RunOnUi(Action action)
    {
        if (!_attached) return;
        if (Dispatcher.UIThread.CheckAccess())
        {
            SafeInvoke(action);
        }
        else
        {
            Dispatcher.UIThread.Post(() =>
            {
                if (_attached)
                {
                    SafeInvoke(action);
                }
            });
        }
    }

    private static void SafeInvoke(Action action)
    {
        try
        {
            action();
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"更新设置页界面失败: {ex.Message}");
        }
    }

    // ────────────────────────────── 数据读取与校验 ──────────────────────────────

    private sealed class SubjectRow
    {
        public string Key { get; init; } = "";
        public string Name { get; init; } = "";
        public string Initial { get; init; } = "";
    }

    private sealed class OrphanRow
    {
        public string Key { get; init; } = "";
        public string Name { get; init; } = "";
        public string Initial { get; init; } = "";
        public bool Enabled { get; init; }
        public CourseProfile? Profile { get; init; }
    }

    private sealed class EditTarget
    {
        public string Key { get; init; } = "";
        public string DisplayName { get; init; } = "";
        public string Subtitle { get; init; } = "";
        public CourseProfile Profile { get; init; } = new();
        public CourseProfileEntry? Entry { get; init; }
        public bool Editable { get; init; }
        public bool IsCurrent { get; init; }
        public bool IsOrphan { get; init; }
    }

    private void EnsureConfigShape(CourseProfilesConfig cfg)
    {
        // UI 线程对配置模型的任何修改都必须与后台线程（下发器/保存定时器）互斥
        if (_store != null)
        {
            lock (_store.SyncRoot)
            {
                EnsureConfigShapeCore(cfg);
            }
        }
        else
        {
            EnsureConfigShapeCore(cfg);
        }
    }

    private static void EnsureConfigShapeCore(CourseProfilesConfig cfg)
    {
        cfg.Courses ??= new Dictionary<string, CourseProfileEntry>();
    }

    private static string MakeInitial(string? name)
    {
        var text = (name ?? "").Trim();
        if (text.Length == 0) return "课";
        if (char.IsHighSurrogate(text[0]) && text.Length > 1)
        {
            return text.Substring(0, 2);
        }
        return text[0].ToString();
    }

    private static string EntryDisplayName(string key, CourseProfileEntry entry)
    {
        if (!string.IsNullOrWhiteSpace(entry.SubjectName))
        {
            return entry.SubjectName.Trim();
        }
        if (key.StartsWith("n:", StringComparison.Ordinal) && key.Length > 2)
        {
            return key.Substring(2);
        }
        if (key.StartsWith("g:", StringComparison.Ordinal))
        {
            return "未命名科目";
        }
        return key;
    }

    private static string ModeLabel(string? mode)
    {
        return mode switch
        {
            "pen" => "批注",
            "eraser" => "橡皮",
            _ => "不启用"
        };
    }

    private static string ModeNote(string? mode)
    {
        return mode switch
        {
            "pen" => "进入放映后自动启用批注并选中批注工具，画面触控直接书写。",
            "eraser" => "进入放映后自动启用批注并选中橡皮，画面触控直接擦除。",
            _ => "进入放映时不启用任何批注工具，画面点击正常翻页。"
        };
    }

    private static string KindLabel(string? kind)
    {
        return string.Equals(kind, "hard", StringComparison.Ordinal) ? "硬笔" : "软笔";
    }

    private static string ColorLabel(string? color)
    {
        return color switch
        {
            "black" => "黑色",
            "white" => "白色",
            "yellow" => "黄色",
            "green" => "绿色",
            "blue" => "蓝色",
            _ => "红色"
        };
    }

    private static string ProfileSummary(CourseProfile profile)
    {
        return $"{(profile.Collapsed ? "收起" : "展开")} · {ModeLabel(profile.Mode)} · {KindLabel(profile.PenKind)} {profile.PenWidth}px";
    }

    /// <summary>
    /// 构建快捷颜色三行色板：每行 6 个色块（上/中/下 × 六色调色板），
    /// 点击经 OnQuickColorSwatchClick 修改当前课程的 QuickColors 对应槽位。
    /// </summary>
    private void BuildQuickColorRows()
    {
        QuickColorRowsPanel.Children.Clear();
        _quickColorSwatchButtons.Clear();
        string[] slotLabels = { "上", "中", "下" };
        for (var slot = 0; slot < CourseProfile.QuickColorSlotCount; slot++)
        {
            var row = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 8
            };
            row.Children.Add(new TextBlock
            {
                Text = slotLabels[slot],
                Width = 18,
                FontSize = 12,
                Opacity = 0.7,
                VerticalAlignment = VerticalAlignment.Center
            });
            foreach (var color in CourseProfile.PenColors)
            {
                var button = new Button
                {
                    Background = new SolidColorBrush(Color.Parse(CourseProfile.ResolveColorHex(color))),
                    Tag = color
                };
                button.Classes.Add("Swatch");
                ToolTip.SetTip(button, $"快捷颜色 {slotLabels[slot]}：{ColorLabel(color)}");
                button.Click += OnQuickColorSwatchClick;
                _quickColorSwatchButtons.Add((button, slot, color));
                row.Children.Add(button);
            }
            QuickColorRowsPanel.Children.Add(row);
        }
    }

    private List<SubjectRow> ReadSubjects(out HashSet<string> subjectKeys)
    {
        var rows = new List<SubjectRow>();
        subjectKeys = new HashSet<string>(StringComparer.Ordinal);

        IReadOnlyDictionary<Guid, global::ClassIsland.Shared.Models.Profile.Subject>? subjects = null;
        try
        {
            subjects = _provider?.Subjects;
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"读取档案科目失败: {ex.Message}");
        }
        if (subjects == null) return rows;

        foreach (var pair in subjects)
        {
            var subject = pair.Value;
            var resolved = CourseKeyResolver.Resolve(subject, subjects);
            if (!resolved.HasValue) continue;
            var key = resolved.Value.Key;
            if (!subjectKeys.Add(key)) continue;
            var name = resolved.Value.Name;
            rows.Add(new SubjectRow
            {
                Key = key,
                Name = name,
                Initial = MakeInitial(name)
            });
        }

        // 稳定排序：按科目名称，其次按课程键
        rows.Sort((a, b) =>
        {
            var compare = string.Compare(a.Name, b.Name, StringComparison.Ordinal);
            return compare != 0 ? compare : string.CompareOrdinal(a.Key, b.Key);
        });
        return rows;
    }

    private List<OrphanRow> ReadOrphans(HashSet<string> subjectKeys)
    {
        var rows = new List<OrphanRow>();
        var cfg = _store?.Config;
        if (cfg == null) return rows;
        EnsureConfigShape(cfg);

        foreach (var pair in cfg.Courses)
        {
            var entry = pair.Value;
            if (entry == null) continue;
            if (subjectKeys.Contains(pair.Key)) continue;
            var name = EntryDisplayName(pair.Key, entry);
            var enabled = entry.Enabled && entry.Profile != null;
            rows.Add(new OrphanRow
            {
                Key = pair.Key,
                Name = name,
                Initial = MakeInitial(name),
                Enabled = enabled,
                Profile = enabled ? entry.Profile : null
            });
        }

        rows.Sort((a, b) =>
        {
            var compare = string.Compare(a.Name, b.Name, StringComparison.Ordinal);
            return compare != 0 ? compare : string.CompareOrdinal(a.Key, b.Key);
        });
        return rows;
    }

    private static string SubjectsSignature(List<SubjectRow> rows)
    {
        if (rows.Count == 0) return "";
        var sb = new System.Text.StringBuilder();
        foreach (var row in rows)
        {
            sb.Append(row.Key).Append('\u001f').Append(row.Name).Append('\u001e');
        }
        return sb.ToString();
    }

    private string CurrentCourseKey()
    {
        try
        {
            var snapshot = _stateService?.Current;
            if (snapshot != null && snapshot.State == CourseStateKind.Class)
            {
                return snapshot.CourseKey ?? "";
            }
        }
        catch
        {
            // 读取当前快照失败时视为无当前课程
        }
        return "";
    }

    private void ValidateSelection(List<SubjectRow> subjectRows, List<OrphanRow> orphans)
    {
        bool Contains(string key) =>
            subjectRows.Any(r => string.Equals(r.Key, key, StringComparison.Ordinal))
            || orphans.Any(o => string.Equals(o.Key, key, StringComparison.Ordinal));

        if (!string.IsNullOrEmpty(_selectedKey) && Contains(_selectedKey))
        {
            return;
        }

        // 默认优先选中当前课程，其次第一门科目，再次第一条孤立配置；都没有则保持未选择
        var currentKey = CurrentCourseKey();
        if (!string.IsNullOrEmpty(currentKey) && Contains(currentKey))
        {
            _selectedKey = currentKey;
        }
        else if (subjectRows.Count > 0)
        {
            _selectedKey = subjectRows[0].Key;
        }
        else if (orphans.Count > 0)
        {
            _selectedKey = orphans[0].Key;
        }
        else
        {
            _selectedKey = "";
        }
    }

    // ────────────────────────────── 整体刷新 ──────────────────────────────

    private void RefreshAll(bool updateSlider = true)
    {
        UpdateServicePlaceholder();

        if (_store == null)
        {
            CourseListPanel.Children.Clear();
            CourseStatsText.Text = "";
            UpdateStatusStrip();
            UpdateSavedIndicator();
            return;
        }

        var cfg = _store.Config;
        EnsureConfigShape(cfg);

        var subjectRows = ReadSubjects(out var subjectKeys);
        var orphans = ReadOrphans(subjectKeys);
        ValidateSelection(subjectRows, orphans);

        _renderedCurrentKey = CurrentCourseKey();
        _renderedSubjectsSignature = SubjectsSignature(subjectRows);

        _updatingUi = true;
        try
        {
            MasterSwitch.IsEnabled = true;
            MasterSwitch.IsChecked = cfg.Enabled;
            SearchBox.IsEnabled = true;
        }
        finally
        {
            _updatingUi = false;
        }

        UpdateNotice();
        RenderList(subjectRows, orphans);
        RefreshForm(updateSlider);
        UpdateStatusStrip();
        UpdateSavedIndicator();
    }

    private void UpdateServicePlaceholder()
    {
        var missingAll = _store == null && _stateService == null && _publisher == null && _provider == null;
        var missingStore = _store == null;
        ServiceMissingNotice.IsVisible = missingAll || missingStore;

        if (!missingStore) return;

        _updatingUi = true;
        try
        {
            MasterSwitch.IsEnabled = false;
            MasterSwitch.IsChecked = false;
            SearchBox.IsEnabled = false;
            CopyButton.IsEnabled = false;
            ResetButton.IsEnabled = false;
            IndependentSwitch.IsEnabled = false;
            FormBody.IsEnabled = false;
            FormTitleText.Text = "无法获取插件服务";
            FormSubtitleText.Text = "请确认插件已由 ClassIsland 正常加载";
            FormAvatarText.Text = "!";
            FormCurrentBadge.IsVisible = false;
            InheritNote.IsVisible = false;
            PreviewCanvas.Children.Clear();
            EraserPreviewCircle.IsVisible = false;
            PreviewMetaText.Text = "—";
            EraserPreviewLabel.Text = "";
        }
        finally
        {
            _updatingUi = false;
        }
    }

    private void UpdateNotice()
    {
        var enabled = _store?.Config.Enabled ?? true;
        if (enabled)
        {
            NoticeTitleText.Text = "下一次放映生效";
            NoticeBodyText.Text = "课程变化只更新待用预设，不打断当前放映；退出 PPT 后重新进入放映时自动应用新预设。";
        }
        else
        {
            NoticeTitleText.Text = "协作已关闭";
            NoticeBodyText.Text = "协作已关闭，loongpen 将保持自身默认行为。";
        }
    }

    private void UpdateSavedIndicator()
    {
        SavedText.Text = _pendingSave
            ? "正在保存…"
            : (_saveFailed ? "保存失败" : _savedText);
    }

    // ────────────────────────────── 左侧列表 ──────────────────────────────

    private void RenderList(List<SubjectRow> subjectRows, List<OrphanRow> orphans)
    {
        CourseListPanel.Children.Clear();
        var cfg = _store?.Config;
        if (cfg == null) return;
        EnsureConfigShape(cfg);

        var currentKey = CurrentCourseKey();
        var query = (_searchQuery ?? "").Trim();
        var matched = 0;

        if (subjectRows.Count == 0 && query.Length == 0)
        {
            AddEmptyHint("当前课表档案暂无科目");
        }

        // 当前档案科目
        foreach (var row in subjectRows)
        {
            if (query.Length > 0 && !row.Name.Contains(query, StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }
            matched++;

            cfg.Courses.TryGetValue(row.Key, out var entry);
            var enabled = entry != null && entry.Enabled && entry.Profile != null;
            var sub = enabled
                ? $"已独立配置 · {ProfileSummary(entry!.Profile!)}"
                : "使用 loongpen 全局默认";

            var button = BuildCourseRowButton(
                row.Name,
                row.Initial,
                sub,
                selected: string.Equals(_selectedKey, row.Key, StringComparison.Ordinal),
                isCurrent: string.Equals(currentKey, row.Key, StringComparison.Ordinal),
                tag: row.Key);
            button.Click += OnCourseRowClick;
            CourseListPanel.Children.Add(button);
        }

        // 孤立配置分组
        var orphanMatches = new List<OrphanRow>();
        foreach (var orphan in orphans)
        {
            if (query.Length > 0
                && !orphan.Name.Contains(query, StringComparison.OrdinalIgnoreCase)
                && !orphan.Key.Contains(query, StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }
            orphanMatches.Add(orphan);
        }

        if (orphanMatches.Count > 0)
        {
            var groupLabel = new TextBlock { Text = "未在当前档案中" };
            groupLabel.Classes.Add("GroupLabel");
            CourseListPanel.Children.Add(groupLabel);

            foreach (var orphan in orphanMatches)
            {
                matched++;
                var sub = orphan.Enabled && orphan.Profile != null
                    ? $"已独立配置 · {ProfileSummary(orphan.Profile)}"
                    : "使用 loongpen 全局默认";

                var rowGrid = new Grid
                {
                    ColumnDefinitions = new ColumnDefinitions("*,Auto")
                };
                var mainButton = BuildCourseRowButton(
                    orphan.Name,
                    orphan.Initial,
                    sub,
                    selected: string.Equals(_selectedKey, orphan.Key, StringComparison.Ordinal),
                    isCurrent: false,
                    tag: orphan.Key);
                mainButton.Click += OnCourseRowClick;
                rowGrid.Children.Add(mainButton);

                var removeButton = new Button
                {
                    Content = "移除",
                    Tag = orphan.Key
                };
                removeButton.Classes.Add("RowRemoveButton");
                removeButton.Click += OnRemoveOrphanClick;
                Grid.SetColumn(removeButton, 1);
                rowGrid.Children.Add(removeButton);

                CourseListPanel.Children.Add(rowGrid);
            }
        }

        if (query.Length > 0 && matched == 0)
        {
            AddEmptyHint("未找到匹配课程");
        }

        var enabledCount = 0;
        foreach (var entry in cfg.Courses.Values)
        {
            if (entry != null && entry.Enabled && entry.Profile != null) enabledCount++;
        }
        CourseStatsText.Text = $"共 {subjectRows.Count} 门课程 · {enabledCount} 门已独立配置";
    }

    private void AddEmptyHint(string text)
    {
        var hint = new TextBlock { Text = text };
        hint.Classes.Add("EmptyHint");
        CourseListPanel.Children.Add(hint);
    }

    private Button BuildCourseRowButton(string name, string initial, string sub, bool selected, bool isCurrent, string tag)
    {
        var button = new Button { Tag = tag };
        button.Classes.Add("CourseRow");
        if (selected)
        {
            button.Classes.Add("selected");
        }

        var grid = new Grid
        {
            ColumnDefinitions = new ColumnDefinitions("Auto,*")
        };

        var avatar = new Border();
        avatar.Classes.Add("ListAvatar");
        avatar.Child = new TextBlock
        {
            Text = initial,
            FontSize = 13,
            FontWeight = FontWeight.SemiBold,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center
        };
        grid.Children.Add(avatar);

        var info = new StackPanel
        {
            Spacing = 2,
            Margin = new Thickness(8, 0, 0, 0),
            VerticalAlignment = VerticalAlignment.Center
        };

        var nameLine = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Spacing = 6
        };
        nameLine.Children.Add(new TextBlock
        {
            Text = name,
            FontWeight = FontWeight.SemiBold,
            TextTrimming = TextTrimming.CharacterEllipsis,
            VerticalAlignment = VerticalAlignment.Center
        });
        if (isCurrent)
        {
            var badge = new Border();
            badge.Classes.Add("CurrentBadge");
            var badgeText = new TextBlock { Text = "当前", FontSize = 10 };
            badgeText.Classes.Add("CurrentBadgeText");
            badge.Child = badgeText;
            nameLine.Children.Add(badge);
        }
        info.Children.Add(nameLine);
        info.Children.Add(new TextBlock
        {
            Text = sub,
            FontSize = 11,
            Opacity = 0.75,
            TextWrapping = TextWrapping.Wrap
        });

        Grid.SetColumn(info, 1);
        grid.Children.Add(info);
        button.Content = grid;
        return button;
    }

    private void OnCourseRowClick(object? sender, RoutedEventArgs e)
    {
        if ((sender as Control)?.Tag is not string key || string.IsNullOrEmpty(key)) return;
        if (string.Equals(key, _selectedKey, StringComparison.Ordinal)) return;
        _selectedKey = key;
        RefreshAll();
    }

    private void OnRemoveOrphanClick(object? sender, RoutedEventArgs e)
    {
        if (_store == null) return;
        if ((sender as Control)?.Tag is not string key) return;

        var cfg = _store.Config;
        lock (_store.SyncRoot)
        {
            EnsureConfigShape(cfg);
            if (!cfg.Courses.Remove(key)) return;
        }

        if (string.Equals(_selectedKey, key, StringComparison.Ordinal))
        {
            _selectedKey = "";
        }

        MarkPendingSave();
        NotifyConfigChanged();
        RefreshAll();
    }

    private void OnSearchTextChanged(object? sender, TextChangedEventArgs e)
    {
        _searchQuery = SearchBox.Text ?? "";
        if (_store == null) return;

        var cfg = _store.Config;
        EnsureConfigShape(cfg);
        var subjectRows = ReadSubjects(out var subjectKeys);
        var orphans = ReadOrphans(subjectKeys);
        ValidateSelection(subjectRows, orphans);
        RenderList(subjectRows, orphans);
    }

    // ────────────────────────────── 右侧表单 ──────────────────────────────

    private EditTarget? ResolveTarget()
    {
        if (_store == null) return null;
        var cfg = _store.Config;
        EnsureConfigShape(cfg);

        var key = _selectedKey;
        if (string.IsNullOrEmpty(key)) return null;

        var subjectRows = ReadSubjects(out var subjectKeys);
        var isOrphan = !subjectKeys.Contains(key);
        cfg.Courses.TryGetValue(key, out var entry);
        if (entry == null && isOrphan)
        {
            _selectedKey = "";
            return null;
        }

        var subjectName = subjectRows.FirstOrDefault(r => string.Equals(r.Key, key, StringComparison.Ordinal))?.Name;
        if (string.IsNullOrEmpty(subjectName))
        {
            subjectName = entry != null ? EntryDisplayName(key, entry) : key;
        }

        var independentOn = entry != null && entry.Enabled && entry.Profile != null;
        var profile = independentOn ? entry!.Profile! : new CourseProfile();
        var currentKey = CurrentCourseKey();
        var isCurrent = currentKey.Length > 0 && string.Equals(currentKey, key, StringComparison.Ordinal);

        return new EditTarget
        {
            Key = key,
            DisplayName = subjectName!,
            Subtitle = isOrphan
                ? "未在当前档案中"
                : (independentOn ? "独立配置已启用" : "使用 loongpen 全局默认预设"),
            Profile = profile,
            Entry = entry,
            Editable = independentOn,
            IsCurrent = isCurrent,
            IsOrphan = isOrphan
        };
    }

    private void RefreshForm(bool updateSlider = true)
    {
        var cfg = _store?.Config;
        if (cfg == null) return;
        EnsureConfigShape(cfg);

        var target = ResolveTarget();
        _updatingUi = true;
        try
        {
            if (target == null)
            {
                FormAvatarText.Text = "课";
                FormTitleText.Text = "未选择课程";
                FormCurrentBadge.IsVisible = false;
                FormSubtitleText.Text = "请在左侧选择一门课程进行配置";
                CopyButton.IsVisible = true;
                CopyButton.IsEnabled = false;
                ResetButton.IsVisible = true;
                ResetButton.IsEnabled = false;
                IndependentLabel.Text = "启用独立配置";
                IndependentHint.Text = "关闭后使用 loongpen 设置中的全局默认预设";
                IndependentSwitch.IsChecked = false;
                IndependentSwitch.IsEnabled = false;
                InheritNote.IsVisible = false;
                FormBody.IsEnabled = false;
                QuickColorSwitch.IsEnabled = false;
                QuickColorSwitch.IsChecked = false;
                QuickColorBody.IsEnabled = false;
                PreviewCanvas.Children.Clear();
                EraserPreviewCircle.IsVisible = false;
                PreviewMetaText.Text = "—";
                EraserPreviewLabel.Text = "";
                return;
            }

            // 标题区
            FormAvatarText.Text = MakeInitial(target.DisplayName);
            FormTitleText.Text = target.DisplayName;
            FormCurrentBadge.IsVisible = target.IsCurrent;
            FormSubtitleText.Text = target.Subtitle;

            CopyButton.IsVisible = true;
            CopyButton.IsEnabled = target.Editable;
            ResetButton.IsVisible = true;
            ResetButton.IsEnabled = target.Editable;

            // 独立配置开关
            IndependentLabel.Text = "启用独立配置";
            IndependentHint.Text = "关闭后使用 loongpen 设置中的全局默认预设";
            IndependentSwitch.IsChecked = target.Entry?.Enabled == true && target.Entry.Profile != null;
            IndependentSwitch.IsEnabled = true;

            // 只读默认态与可编辑态
            InheritNote.IsVisible = !target.Editable;
            FormBody.IsEnabled = target.Editable;

            var profile = target.Profile;
            lock (_store!.SyncRoot)
            {
                profile.Normalize();
            }

            // 侧边栏
            SetSelected(CollapsedExpandedButton, !profile.Collapsed);
            SetSelected(CollapsedCollapsedButton, profile.Collapsed);

            // 批注模式
            SetSelected(ModeNoneButton, string.Equals(profile.Mode, "none", StringComparison.Ordinal));
            SetSelected(ModePenButton, string.Equals(profile.Mode, "pen", StringComparison.Ordinal));
            SetSelected(ModeEraserButton, string.Equals(profile.Mode, "eraser", StringComparison.Ordinal));
            ModeNoteText.Text = ModeNote(profile.Mode);

            // 笔型
            SetSelected(PenSoftButton, !string.Equals(profile.PenKind, "hard", StringComparison.Ordinal));
            SetSelected(PenHardButton, string.Equals(profile.PenKind, "hard", StringComparison.Ordinal));

            // 笔迹大小
            if (updateSlider)
            {
                WidthSlider.Value = Math.Clamp(profile.PenWidth, CourseProfile.PenWidthMin, CourseProfile.PenWidthMax);
            }
            WidthValueText.Text = $"{profile.PenWidth} px";

            // 颜色
            foreach (var (button, color) in _swatchButtons)
            {
                SetSelected(button, string.Equals(profile.PenColor, color, StringComparison.Ordinal));
            }
            ColorNameText.Text = ColorLabel(profile.PenColor);

            // 橡皮尺寸
            SetSelected(Eraser32Button, profile.EraserSize == 32);
            SetSelected(Eraser64Button, profile.EraserSize == 64);
            SetSelected(Eraser128Button, profile.EraserSize == 128);

            // 快捷颜色（批注按钮下方展开的 3 个色块）
            QuickColorSwitch.IsEnabled = true;
            QuickColorSwitch.IsChecked = profile.QuickColorEnabled;
            QuickColorBody.IsEnabled = profile.QuickColorEnabled;
            foreach (var (button, slot, color) in _quickColorSwatchButtons)
            {
                var slotColor = slot < profile.QuickColors.Count
                    ? profile.QuickColors[slot]
                    : CourseProfile.DefaultQuickColors[slot];
                SetSelected(button, string.Equals(slotColor, color, StringComparison.Ordinal));
            }

            // 预览
            UpdatePreview(target, profile);
        }
        finally
        {
            _updatingUi = false;
        }
    }

    private static void SetSelected(Button button, bool selected)
    {
        if (selected)
        {
            if (!button.Classes.Contains("selected"))
            {
                button.Classes.Add("selected");
            }
        }
        else
        {
            button.Classes.Remove("selected");
        }
    }

    private void UpdatePreview(EditTarget target, CourseProfile profile)
    {
        PreviewCanvas.Children.Clear();

        var hex = CourseProfile.ResolveColorHex(profile.PenColor);
        var color = Color.Parse(hex);
        var brush = new SolidColorBrush(color);
        var baseWidth = 1.4 + Math.Clamp(profile.PenWidth, CourseProfile.PenWidthMin, CourseProfile.PenWidthMax) * 0.82;
        var isSoft = !string.Equals(profile.PenKind, "hard", StringComparison.Ordinal);

        // 三次贝塞尔曲线采样：软笔两端收锋，硬笔恒宽
        var p0 = new Point(14, 62);
        var p1 = new Point(54, 8);
        var p2 = new Point(134, 86);
        var p3 = new Point(196, 28);
        const int samples = 140;

        for (var i = 0; i <= samples; i++)
        {
            var t = i / (double)samples;
            var u = 1 - t;
            var x = u * u * u * p0.X + 3 * u * u * t * p1.X + 3 * u * t * t * p2.X + t * t * t * p3.X;
            var y = u * u * u * p0.Y + 3 * u * u * t * p1.Y + 3 * u * t * t * p2.Y + t * t * t * p3.Y;

            var factor = 1.0;
            if (isSoft)
            {
                var startTaper = Math.Min(1.0, 0.52 + (t / 0.14) * 0.48);
                var endTaper = 1.0 - 0.45 * Math.Max(0.0, (t - 0.7) / 0.3);
                factor = startTaper * endTaper;
            }

            var diameter = Math.Max(1.2, baseWidth * factor);
            var dot = new Ellipse
            {
                Width = diameter,
                Height = diameter,
                Fill = brush
            };
            Canvas.SetLeft(dot, x - diameter / 2);
            Canvas.SetTop(dot, y - diameter / 2);
            PreviewCanvas.Children.Add(dot);
        }

        // 橡皮预览圈
        var eraserDiameter = Math.Clamp(profile.EraserSize * 0.45, 14, 58);
        EraserPreviewCircle.Width = eraserDiameter;
        EraserPreviewCircle.Height = eraserDiameter;
        Canvas.SetLeft(EraserPreviewCircle, 216 - eraserDiameter);
        Canvas.SetTop(EraserPreviewCircle, 4);
        EraserPreviewCircle.IsVisible = true;
        EraserPreviewLabel.Text = $"橡皮 {profile.EraserSize} px 预览圈";

        PreviewMetaText.Text = $"{target.DisplayName} · {KindLabel(profile.PenKind)} {profile.PenWidth}px · {ColorLabel(profile.PenColor)} · 橡皮 {profile.EraserSize}px";
    }

    // ────────────────────────────── 参数与开关交互 ──────────────────────────────

    private void MarkPendingSave()
    {
        _pendingSave = true;
        UpdateSavedIndicator();
    }

    private void NotifyConfigChanged()
    {
        if (_store == null) return;
        try
        {
            _store.NotifyConfigChanged();
        }
        catch (Exception ex)
        {
            PluginLog.Error("通知配置变更失败", ex);
        }
    }

    private void ApplyProfileEdit(Action<CourseProfile> edit, bool updateSlider = true)
    {
        if (_updatingUi || _store == null) return;
        var target = ResolveTarget();
        if (target == null || !target.Editable) return;

        lock (_store!.SyncRoot)
        {
            edit(target.Profile);
            target.Profile.Normalize();
        }

        MarkPendingSave();
        NotifyConfigChanged();
        RefreshAll(updateSlider);
    }

    private void OnMasterSwitchChanged(object? sender, RoutedEventArgs e)
    {
        if (_updatingUi || _store == null) return;
        var isOn = MasterSwitch.IsChecked == true;
        var cfg = _store.Config;
        lock (_store.SyncRoot)
        {
            EnsureConfigShape(cfg);
            if (cfg.Enabled == isOn) return;

            cfg.Enabled = isOn;
        }
        MarkPendingSave();
        NotifyConfigChanged();
        RefreshAll();
    }

    private void OnIndependentSwitchChanged(object? sender, RoutedEventArgs e)
    {
        if (_updatingUi || _store == null) return;

        var cfg = _store.Config;
        var isOn = IndependentSwitch.IsChecked == true;
        if (string.IsNullOrEmpty(_selectedKey)) return;
        lock (_store.SyncRoot)
        {
            EnsureConfigShape(cfg);

            var key = _selectedKey;
            var subjectRows = ReadSubjects(out _);
            var subjectKeys = new HashSet<string>(subjectRows.Select(r => r.Key), StringComparer.Ordinal);
            var orphans = ReadOrphans(subjectKeys);

            var subjectName = subjectRows.FirstOrDefault(r => string.Equals(r.Key, key, StringComparison.Ordinal))?.Name
                ?? orphans.FirstOrDefault(o => string.Equals(o.Key, key, StringComparison.Ordinal))?.Name
                ?? (cfg.Courses.TryGetValue(key, out var existingEntry) && existingEntry != null
                    ? EntryDisplayName(key, existingEntry)
                    : key);

            cfg.Courses.TryGetValue(key, out var entry);
            var currentlyOn = entry != null && entry.Enabled && entry.Profile != null;
            if (currentlyOn == isOn) return;

            if (isOn)
            {
                CourseProfileOperations.EnableIndependent(cfg, key, subjectName);
            }
            else
            {
                CourseProfileOperations.DisableIndependent(cfg, key);
            }
        }

        MarkPendingSave();
        NotifyConfigChanged();
        RefreshAll();
    }

    private void OnCollapsedClick(object? sender, RoutedEventArgs e)
    {
        var collapsed = string.Equals((sender as Control)?.Tag as string, "true", StringComparison.Ordinal);
        ApplyProfileEdit(profile => profile.Collapsed = collapsed);
    }

    private void OnModeClick(object? sender, RoutedEventArgs e)
    {
        var mode = (sender as Control)?.Tag as string ?? "none";
        ApplyProfileEdit(profile => profile.Mode = mode);
    }

    private void OnPenKindClick(object? sender, RoutedEventArgs e)
    {
        var kind = (sender as Control)?.Tag as string ?? "soft";
        ApplyProfileEdit(profile => profile.PenKind = kind);
    }

    private void OnSwatchClick(object? sender, RoutedEventArgs e)
    {
        var color = (sender as Control)?.Tag as string ?? "red";
        ApplyProfileEdit(profile => profile.PenColor = color);
    }

    private void OnQuickColorSwitchChanged(object? sender, RoutedEventArgs e)
    {
        if (_updatingUi || _store == null) return;
        var isOn = QuickColorSwitch.IsChecked == true;
        ApplyProfileEdit(profile => profile.QuickColorEnabled = isOn);
    }

    private void OnQuickColorSwatchClick(object? sender, RoutedEventArgs e)
    {
        if (sender is not Button button) return;
        foreach (var entry in _quickColorSwatchButtons)
        {
            if (!ReferenceEquals(entry.Button, button)) continue;
            var slot = entry.Slot;
            var color = entry.Color;
            ApplyProfileEdit(profile =>
            {
                profile.QuickColors ??= new List<string>(CourseProfile.DefaultQuickColors);
                while (profile.QuickColors.Count < CourseProfile.QuickColorSlotCount)
                {
                    profile.QuickColors.Add(CourseProfile.DefaultQuickColors[profile.QuickColors.Count]);
                }
                profile.QuickColors[slot] = color;
            });
            return;
        }
    }

    private void OnEraserClick(object? sender, RoutedEventArgs e)
    {
        if (!int.TryParse((sender as Control)?.Tag as string, out var size)) return;
        ApplyProfileEdit(profile => profile.EraserSize = size);
    }

    private void OnWidthSliderValueChanged(object? sender, RangeBaseValueChangedEventArgs e)
    {
        if (_updatingUi || _store == null) return;

        var width = (int)Math.Round(e.NewValue);
        width = Math.Clamp(width, CourseProfile.PenWidthMin, CourseProfile.PenWidthMax);
        WidthValueText.Text = $"{width} px";

        var target = ResolveTarget();
        if (target == null || !target.Editable) return;
        lock (_store.SyncRoot)
        {
            if (target.Profile.PenWidth == width) return;
            target.Profile.PenWidth = width;
        }

        MarkPendingSave();
        NotifyConfigChanged();

        // 拖动过程中不重置滑杆值，仅刷新列表摘要、预览与状态条
        var cfg = _store.Config;
        EnsureConfigShape(cfg);
        var subjectRows = ReadSubjects(out var subjectKeys);
        var orphans = ReadOrphans(subjectKeys);
        ValidateSelection(subjectRows, orphans);
        _renderedCurrentKey = CurrentCourseKey();
        RenderList(subjectRows, orphans);
        RefreshForm(updateSlider: false);
        UpdateStatusStrip();
    }

    private void OnResetClick(object? sender, RoutedEventArgs e)
    {
        if (_updatingUi || _store == null) return;
        if (string.IsNullOrEmpty(_selectedKey)) return;

        var target = ResolveTarget();
        if (target == null || !target.Editable) return;

        var cfg = _store.Config;
        lock (_store.SyncRoot)
        {
            EnsureConfigShape(cfg);
            CourseProfileOperations.ResetToDefaults(cfg, _selectedKey);
        }

        MarkPendingSave();
        NotifyConfigChanged();
        RefreshAll();
    }

    private void OnResendClick(object? sender, RoutedEventArgs e)
    {
        if (_publisher == null) return;
        try
        {
            _publisher.RequestResend();
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"手动重新下发失败: {ex.Message}");
        }
    }

    // ────────────────────────────── 复制弹窗 ──────────────────────────────

    private void OnCopyClick(object? sender, RoutedEventArgs e)
    {
        if (_store == null) return;
        var target = ResolveTarget();
        if (target == null || !target.Editable) return;

        _copySourceKey = _selectedKey;
        CopyModalDescText.Text = $"将「{target.DisplayName}」的当前参数复制到以下课程，并启用这些课程的独立配置。";
        CopyErrorText.IsVisible = false;
        CopyListPanel.Children.Clear();
        _copyOptions.Clear();

        var cfg = _store.Config;
        EnsureConfigShape(cfg);
        var subjectRows = ReadSubjects(out _);

        foreach (var row in subjectRows)
        {
            if (string.Equals(row.Key, _copySourceKey, StringComparison.Ordinal)) continue;

            cfg.Courses.TryGetValue(row.Key, out var entry);
            var hasIndependent = entry != null && entry.Enabled && entry.Profile != null;
            var statusText = hasIndependent
                ? "已独立配置 · 将覆盖已有的独立配置"
                : "当前使用 loongpen 全局默认 · 复制后将启用独立配置";

            var content = new StackPanel { Spacing = 2 };
            content.Children.Add(new TextBlock { Text = row.Name, FontWeight = FontWeight.SemiBold });
            content.Children.Add(new TextBlock
            {
                Text = statusText,
                FontSize = 11,
                Opacity = 0.75,
                TextWrapping = TextWrapping.Wrap
            });

            var box = new CheckBox
            {
                Content = content,
                Tag = row.Key,
                Margin = new Thickness(0, 2)
            };
            _copyOptions.Add((box, row.Key, row.Name));
            CopyListPanel.Children.Add(box);
        }

        CopyEmptyText.IsVisible = _copyOptions.Count == 0;
        CopyConfirmButton.IsEnabled = _copyOptions.Count > 0;
        CopyModalOverlay.IsVisible = true;
        if (_copyOptions.Count > 0)
        {
            try
            {
                _copyOptions[0].Box.Focus();
            }
            catch
            {
                // 聚焦失败不影响弹窗展示
            }
        }
    }

    private void OnCopyCancelClick(object? sender, RoutedEventArgs e)
    {
        CloseCopyModal();
    }

    private void OnCopyBackdropPressed(object? sender, PointerPressedEventArgs e)
    {
        CloseCopyModal();
        e.Handled = true;
    }

    private void OnPageKeyDown(object? sender, KeyEventArgs e)
    {
        if (e.Key == Key.Escape && CopyModalOverlay.IsVisible)
        {
            CloseCopyModal();
            e.Handled = true;
        }
    }

    private void CloseCopyModal()
    {
        CopyModalOverlay.IsVisible = false;
        CopyErrorText.IsVisible = false;
        CopyListPanel.Children.Clear();
        _copyOptions.Clear();
        _copySourceKey = null;
    }

    private void OnCopyConfirmClick(object? sender, RoutedEventArgs e)
    {
        if (_store == null) return;

        var selected = _copyOptions.Where(o => o.Box.IsChecked == true).ToList();
        if (selected.Count == 0)
        {
            CopyErrorText.IsVisible = true;
            return;
        }

        var cfg = _store.Config;
        lock (_store.SyncRoot)
        {
            EnsureConfigShape(cfg);

            CourseProfile source;
            if (!string.IsNullOrEmpty(_copySourceKey)
                && cfg.Courses.TryGetValue(_copySourceKey!, out var sourceEntry)
                && sourceEntry != null
                && sourceEntry.Enabled
                && sourceEntry.Profile != null)
            {
                source = sourceEntry.Profile.Clone();
            }
            else
            {
                CloseCopyModal();
                return;
            }

            foreach (var (_, key, name) in selected)
            {
                if (cfg.Courses.TryGetValue(key, out var targetEntry) && targetEntry != null && targetEntry.Enabled && targetEntry.Profile != null)
                {
                    // 已启用独立配置：直接覆盖参数并保持启用
                    targetEntry.Profile = source.Clone();
                    if (string.IsNullOrEmpty(targetEntry.SubjectName) && !string.IsNullOrEmpty(name))
                    {
                        targetEntry.SubjectName = name;
                    }
                }
                else
                {
                    // 未启用或不存在：先启用独立配置，再写入来源参数
                    CourseProfileOperations.EnableIndependent(cfg, key, name);
                    if (cfg.Courses.TryGetValue(key, out var enabledEntry) && enabledEntry != null)
                    {
                        enabledEntry.Profile = source.Clone();
                        enabledEntry.Enabled = true;
                        enabledEntry.SubjectName = name;
                    }
                }
            }
        }

        CloseCopyModal();
        MarkPendingSave();
        NotifyConfigChanged();
        RefreshAll();
    }

    // ────────────────────────────── 状态条 ──────────────────────────────

    private void UpdateStatusStrip()
    {
        UpdateStatusCourse();
        UpdateStatusPreset();
        UpdateStatusChannel();
        UpdateStatusSend();

        if (_publisher == null || _store == null)
        {
            ResendButton.IsEnabled = false;
        }
        else
        {
            ResendButton.IsEnabled = _store.Config.Enabled;
        }
    }

    private void UpdateStatusCourse()
    {
        var cfg = _store?.Config;
        CourseSnapshot? snapshot = null;
        try
        {
            snapshot = _stateService?.Current;
        }
        catch
        {
            snapshot = null;
        }

        if (_stateService == null)
        {
            StatusCourseText.Text = "服务不可用";
            StatusCoursePillText.Text = "—";
            StatusCourseSubText.Text = "无法获取课程状态服务";
            return;
        }

        if (cfg != null && !cfg.Enabled)
        {
            StatusCourseText.Text = "协作已关闭";
            StatusCoursePillText.Text = "已关闭";
            StatusCourseSubText.Text = "已暂停向 loongpen 下发预设";
            return;
        }

        switch (snapshot?.State ?? CourseStateKind.NoPlan)
        {
            case CourseStateKind.Class:
                StatusCourseText.Text = string.IsNullOrWhiteSpace(snapshot?.CourseName) ? "上课中" : snapshot!.CourseName;
                StatusCoursePillText.Text = "上课中";
                StatusCourseSubText.Text = "当前正在授课";
                break;
            case CourseStateKind.Breaking:
                StatusCourseText.Text = "课间";
                StatusCoursePillText.Text = "课间";
                StatusCourseSubText.Text = "当前没有授课科目";
                break;
            case CourseStateKind.AfterSchool:
                StatusCourseText.Text = "放学";
                StatusCoursePillText.Text = "放学";
                StatusCourseSubText.Text = "今日课程已结束";
                break;
            case CourseStateKind.Disabled:
                StatusCourseText.Text = "协作已关闭";
                StatusCoursePillText.Text = "已关闭";
                StatusCourseSubText.Text = "可在右上角重新启用";
                break;
            case CourseStateKind.NoPlan:
            default:
                StatusCourseText.Text = "未加载课表";
                StatusCoursePillText.Text = "无课表";
                StatusCourseSubText.Text = "未加载课表档案或课表未启用";
                break;
        }
    }

    private void UpdateStatusPreset()
    {
        var cfg = _store?.Config;
        if (cfg == null)
        {
            StatusPresetText.Text = "—";
            StatusPresetSubText.Text = "无法读取配置";
            return;
        }
        EnsureConfigShape(cfg);

        if (!cfg.Enabled)
        {
            StatusPresetText.Text = "协作已关闭";
            StatusPresetSubText.Text = "不发送课程预设";
            return;
        }

        CourseSnapshot snapshot;
        try
        {
            snapshot = _stateService?.Current ?? new CourseSnapshot { State = CourseStateKind.NoPlan };
        }
        catch
        {
            snapshot = new CourseSnapshot { State = CourseStateKind.NoPlan };
        }

        ResolvedPreset resolved;
        try
        {
            resolved = CoursePresetResolver.Resolve(snapshot, cfg);
        }
        catch (Exception ex)
        {
            PluginLog.Warn($"计算待用预设摘要失败: {ex.Message}");
            resolved = new ResolvedPreset();
        }

        var profile = resolved.NextProfile;
        if (profile == null)
        {
            StatusPresetText.Text = "保持 loongpen 默认";
            StatusPresetSubText.Text = "由 loongpen 全局默认预设决定";
            return;
        }

        StatusPresetText.Text = $"{(profile.Collapsed ? "收起" : "展开")} · {ModeLabel(profile.Mode)}";
        StatusPresetSubText.Text = $"{KindLabel(profile.PenKind)} {profile.PenWidth}px · {ColorLabel(profile.PenColor)} · 橡皮 {profile.EraserSize}";
    }

    private void UpdateStatusChannel()
    {
        if (_publisher == null)
        {
            StatusChannelText.Text = "服务不可用";
            StatusChannelSubText.Text = "无法获取下发器";
            ToolTip.SetTip(StatusChannelSubText, "无法获取下发器");
            return;
        }

        var status = _publisher.Status;
        var result = status.LastResultText ?? "";
        var socketPath = string.IsNullOrEmpty(status.SocketPath) ? _publisher.SocketPath : status.SocketPath;
        var socketDisplay = string.IsNullOrEmpty(socketPath) ? "套接字未配置" : socketPath;

        if (status.Connected)
        {
            StatusChannelText.Text = "已连接 · 已发送";
            StatusChannelSubText.Text = $"Unix Socket 仅本地单向 · {socketDisplay}";
        }
        else
        {
            switch (result)
            {
                case "未连接":
                    StatusChannelText.Text = "未连接";
                    StatusChannelSubText.Text = $"loongpen 未启动或套接字不存在 · 仅本地单向 · {socketDisplay}";
                    break;
                case "发送失败":
                    StatusChannelText.Text = "发送失败";
                    StatusChannelSubText.Text = $"本地写入失败，将自动重试 · 仅本地单向 · {socketDisplay}";
                    break;
                case "尚未发送":
                    StatusChannelText.Text = "尚未发送";
                    StatusChannelSubText.Text = $"等待首次发送 · 仅本地单向 · {socketDisplay}";
                    break;
                default:
                    StatusChannelText.Text = string.IsNullOrEmpty(result) ? "未连接" : result;
                    StatusChannelSubText.Text = $"仅本地单向 · {socketDisplay}";
                    break;
            }
        }

        ToolTip.SetTip(
            StatusChannelSubText,
            string.IsNullOrEmpty(socketPath)
                ? "Unix 域套接字（仅本地单向，不等待回执）"
                : $"Unix 域套接字（仅本地单向，不等待回执）：{socketPath}");
    }

    private void UpdateStatusSend()
    {
        if (_publisher == null)
        {
            StatusSendText.Text = "—";
            StatusSendSubText.Text = "无法获取下发器";
            return;
        }

        var status = _publisher.Status;
        var result = string.IsNullOrEmpty(status.LastResultText) ? "尚未发送" : status.LastResultText;
        if (status.LastSentAt is { } sentAt)
        {
            StatusSendText.Text = $"{sentAt.ToLocalTime():HH:mm:ss} · {result}";
        }
        else
        {
            StatusSendText.Text = result;
        }
        StatusSendSubText.Text = $"消息版本 {status.Revision} · 仅本地发送结果";
    }
}
