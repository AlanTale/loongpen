namespace Loongpen.ClassIsland.CourseCollab.Models;

/// <summary>
/// 单套批注预设：描述 loongpen 下一次进入放映时应采用的侧边栏与批注工具初始状态。
/// </summary>
public sealed class CourseProfile : IEquatable<CourseProfile>
{
    /// <summary>笔迹宽度下限</summary>
    public const int PenWidthMin = 1;

    /// <summary>笔迹宽度上限</summary>
    public const int PenWidthMax = 20;

    /// <summary>笔迹宽度默认值</summary>
    public const int DefaultPenWidth = 5;

    /// <summary>橡皮尺寸默认值</summary>
    public const int DefaultEraserSize = 64;

    /// <summary>默认批注模式</summary>
    public const string DefaultMode = "none";

    /// <summary>默认笔型</summary>
    public const string DefaultPenKind = "soft";

    /// <summary>默认颜色名</summary>
    public const string DefaultPenColor = "red";

    /// <summary>批注快捷选色默认关闭</summary>
    public const bool DefaultQuickColorEnabled = false;

    /// <summary>批注快捷选色槽位数（从上至下）</summary>
    public const int QuickColorSlotCount = 3;

    /// <summary>批注快捷选色默认顺序：红 / 蓝 / 绿（从上至下）</summary>
    public static readonly IReadOnlyList<string> DefaultQuickColors = new[] { "red", "blue", "green" };

    /// <summary>可选批注模式：不启用 / 批注 / 橡皮</summary>
    public static readonly IReadOnlyList<string> Modes = new[] { "none", "pen", "eraser" };

    /// <summary>可选笔型：软笔 / 硬笔</summary>
    public static readonly IReadOnlyList<string> PenKinds = new[] { "soft", "hard" };

    /// <summary>可选颜色名（顺序与设置页色板一致）</summary>
    public static readonly IReadOnlyList<string> PenColors = new[] { "black", "white", "red", "yellow", "green", "blue" };

    /// <summary>可选橡皮尺寸档位</summary>
    public static readonly IReadOnlyList<int> EraserSizes = new[] { 32, 64, 128 };

    /// <summary>颜色名到 #RRGGBB 的映射表</summary>
    public static readonly IReadOnlyDictionary<string, string> PenColorHex = new Dictionary<string, string>(StringComparer.Ordinal)
    {
        ["black"] = "#000000",
        ["white"] = "#FFFFFF",
        ["red"] = "#E60000",
        ["yellow"] = "#F2C200",
        ["green"] = "#00A651",
        ["blue"] = "#0072C6"
    };

    /// <summary>侧边栏初始状态：false 展开 / true 收起</summary>
    public bool Collapsed { get; set; } = false;

    /// <summary>初始批注模式：none | pen | eraser</summary>
    public string Mode { get; set; } = DefaultMode;

    /// <summary>笔型：soft | hard</summary>
    public string PenKind { get; set; } = DefaultPenKind;

    /// <summary>笔迹宽度（1..20）</summary>
    public int PenWidth { get; set; } = DefaultPenWidth;

    /// <summary>笔迹颜色名：black | white | red | yellow | green | blue</summary>
    public string PenColor { get; set; } = DefaultPenColor;

    /// <summary>橡皮尺寸：32 | 64 | 128</summary>
    public int EraserSize { get; set; } = DefaultEraserSize;

    /// <summary>批注快捷选色开关（默认关闭）</summary>
    public bool QuickColorEnabled { get; set; } = DefaultQuickColorEnabled;

    /// <summary>批注快捷选色：从上至下 3 个颜色名（六色调色板内，默认红/蓝/绿）</summary>
    public List<string> QuickColors { get; set; } = new(DefaultQuickColors);

    /// <summary>
    /// 归一化：非法或缺失的枚举值回退默认值，笔迹宽度夹紧到 1..20，
    /// 快捷颜色补齐为 3 位并逐位校验调色板白名单。
    /// 返回自身，便于链式调用。
    /// </summary>
    public CourseProfile Normalize()
    {
        Mode = NormalizeChoice(Mode, Modes, DefaultMode);
        PenKind = NormalizeChoice(PenKind, PenKinds, DefaultPenKind);
        PenColor = NormalizeChoice(PenColor, PenColors, DefaultPenColor);
        PenWidth = Math.Clamp(PenWidth, PenWidthMin, PenWidthMax);
        if (EraserSize != 32 && EraserSize != 64 && EraserSize != 128)
        {
            EraserSize = DefaultEraserSize;
        }

        var quickSource = QuickColors;
        var normalizedQuick = new List<string>(QuickColorSlotCount);
        for (var i = 0; i < QuickColorSlotCount; i++)
        {
            var candidate = quickSource != null && i < quickSource.Count ? quickSource[i] : null;
            normalizedQuick.Add(NormalizeChoice(candidate, PenColors, DefaultQuickColors[i]));
        }
        QuickColors = normalizedQuick;
        return this;
    }

    /// <summary>复制一份独立的预设副本</summary>
    public CourseProfile Clone()
    {
        return new CourseProfile
        {
            Collapsed = Collapsed,
            Mode = Mode,
            PenKind = PenKind,
            PenWidth = PenWidth,
            PenColor = PenColor,
            EraserSize = EraserSize,
            QuickColorEnabled = QuickColorEnabled,
            QuickColors = QuickColors is null
                ? new List<string>(DefaultQuickColors)
                : new List<string>(QuickColors)
        };
    }

    /// <summary>按字段值判断两套预设是否等价</summary>
    public bool Equals(CourseProfile? other)
    {
        if (other is null) return false;
        if (ReferenceEquals(this, other)) return true;
        return Collapsed == other.Collapsed
            && string.Equals(Mode, other.Mode, StringComparison.Ordinal)
            && string.Equals(PenKind, other.PenKind, StringComparison.Ordinal)
            && PenWidth == other.PenWidth
            && string.Equals(PenColor, other.PenColor, StringComparison.Ordinal)
            && EraserSize == other.EraserSize
            && QuickColorEnabled == other.QuickColorEnabled
            && QuickColorsEqual(QuickColors, other.QuickColors);
    }

    public override bool Equals(object? obj) => obj is CourseProfile other && Equals(other);

    public override int GetHashCode()
    {
        var hash = new HashCode();
        hash.Add(Collapsed);
        hash.Add(Mode, StringComparer.Ordinal);
        hash.Add(PenKind, StringComparer.Ordinal);
        hash.Add(PenWidth);
        hash.Add(PenColor, StringComparer.Ordinal);
        hash.Add(EraserSize);
        hash.Add(QuickColorEnabled);
        if (QuickColors != null)
        {
            foreach (var color in QuickColors)
            {
                hash.Add(color, StringComparer.Ordinal);
            }
        }
        return hash.ToHashCode();
    }

    private static bool QuickColorsEqual(List<string>? left, List<string>? right)
    {
        if (ReferenceEquals(left, right)) return true;
        if (left is null || right is null) return false;
        if (left.Count != right.Count) return false;
        for (var i = 0; i < left.Count; i++)
        {
            if (!string.Equals(left[i], right[i], StringComparison.Ordinal))
            {
                return false;
            }
        }
        return true;
    }

    public static bool operator ==(CourseProfile? left, CourseProfile? right)
    {
        if (ReferenceEquals(left, right)) return true;
        if (left is null || right is null) return false;
        return left.Equals(right);
    }

    public static bool operator !=(CourseProfile? left, CourseProfile? right) => !(left == right);

    /// <summary>按颜色名取得 #RRGGBB，未知颜色回退红色对应值</summary>
    public static string ResolveColorHex(string? colorName)
    {
        if (!string.IsNullOrEmpty(colorName) && PenColorHex.TryGetValue(colorName!, out var hex))
        {
            return hex;
        }
        return PenColorHex[DefaultPenColor];
    }

    private static string NormalizeChoice(string? value, IReadOnlyList<string> allowed, string fallback)
    {
        if (string.IsNullOrEmpty(value)) return fallback;
        foreach (var item in allowed)
        {
            if (string.Equals(item, value, StringComparison.Ordinal))
            {
                return item;
            }
        }
        return fallback;
    }
}
