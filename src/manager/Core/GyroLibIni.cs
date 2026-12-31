// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

using System.Globalization;
using System.Text;

namespace Gyro4AllManager.Core;

/// <summary>One view of gyrolib.ini: its inherited settings and its own overrides.</summary>
public sealed class GyroLibView
{
    public uint Id { get; init; }
    public uint ParentId { get; set; }
    public Dictionary<string, double> Values { get; } = new(StringComparer.Ordinal);
    public HashSet<string> ExplicitInherits { get; } = new(StringComparer.Ordinal);
}

/// <summary>
/// gyrolib.ini (schema 0.2.0, as GyroLib 1.5.0 writes and reads it): its parser, validator, inheritance, coupled
/// settings and atomic writer.
/// </summary>
public sealed class GyroLibIni
{
    public const string CurrentSchema = "0.2.0";
    public const string FileName = "gyrolib.ini";

    public const uint CameraViewId = 1;   // root, parent 0
    public const uint AdsViewId = 1001;   // parent 1
    public const uint AltAdsViewId = 1002; // parent 1001
    public const uint OtherViewId = 1003;  // parent 1
    public const uint Camera = CameraViewId;
    public const uint ADS = AdsViewId;
    public const uint ALT_ADS = AltAdsViewId;
    public const uint OTHER = OtherViewId;

    static readonly string[] CurveIds =
    [
        "gyro.fast_sensitivity_x", "gyro.fast_sensitivity_y", "gyro.slow_threshold_dps", "gyro.fast_threshold_dps",
    ];

    public string Schema { get; set; } = CurrentSchema;
    public string MenuKey { get; set; } = "F10";  // "" or F1..F24
    public bool GamepadMenuShortcut { get; set; } = true;
    public string Language { get; set; } = "en";

    /// <summary>Shared settings by their GyroLib ID (calibration.*).</summary>
    public Dictionary<string, double> Shared { get; } = new(StringComparer.Ordinal);

    /// <summary>Saved controller calibrations, key calibration.device.&lt;16 lowercase hex&gt;.manual to its value text.</summary>
    public SortedDictionary<string, string> Calibrations { get; } = new(StringComparer.Ordinal);

    public SortedDictionary<uint, GyroLibView> Views { get; } = new();

    /// <summary>Keys this schema doesn't know, preserved verbatim.</summary>
    public SortedDictionary<string, string> UnknownKeys { get; } = new(StringComparer.Ordinal);

    public static GyroLibIni CreateDefault(string language = "en")
    {
        var ini = new GyroLibIni { Language = CanonicalLanguage(language) };
        foreach (var def in GyroLibSettings.Shared) ini.Shared[def.Id] = def.Default;
        ini.GetOrCreateView(CameraViewId);
        ini.GetOrCreateView(AdsViewId);
        ini.GetOrCreateView(AltAdsViewId);
        ini.GetOrCreateView(OtherViewId);
        return ini;
    }

    static bool IsKnownLanguage(string language) =>
        GyroLibSettings.SharedLanguages.Any(l => string.Equals(l.Code, language, StringComparison.OrdinalIgnoreCase));

    static string CanonicalLanguage(string language) =>
        GyroLibSettings.SharedLanguages.FirstOrDefault(l => string.Equals(l.Code, language, StringComparison.OrdinalIgnoreCase)).Code ?? "en";

    static uint DefaultParentOf(uint viewId) => viewId switch
    {
        AdsViewId => CameraViewId,
        AltAdsViewId => AdsViewId,
        OtherViewId => CameraViewId,
        _ => 0,
    };

    /// <summary>The view, created with its standard parent (and full defaults for the root camera) if absent.</summary>
    public GyroLibView GetOrCreateView(uint viewId)
    {
        if (Views.TryGetValue(viewId, out var existing)) return existing;
        var view = new GyroLibView { Id = viewId, ParentId = DefaultParentOf(viewId) };
        if (viewId == CameraViewId)
            foreach (var def in GyroLibSettings.ViewSettings)
                view.Values[def.Id] = def.Id == "gyro.zoom_compensation" ? 1 : def.Default;
        Views[viewId] = view;
        return view;
    }

    /// <summary>Adds the standard views (and their defaults) the file didn't have yet, for the UI.</summary>
    public void EnsureStandardViews()
    {
        foreach (var def in GyroLibSettings.Shared) Shared.TryAdd(def.Id, def.Default);
        var root = GetOrCreateView(CameraViewId);
        foreach (var def in GyroLibSettings.ViewSettings)
            root.Values.TryAdd(def.Id, def.Id == "gyro.zoom_compensation" ? 1 : def.Default);
        GetOrCreateView(AdsViewId);
        GetOrCreateView(AltAdsViewId);
        GetOrCreateView(OtherViewId);
    }

    public static GyroLibIni Parse(string text)
    {
        if (text.StartsWith('\uFEFF')) text = text[1..];

        var entries = new List<(string Key, string Value, int Line)>();
        var seen = new HashSet<string>(StringComparer.Ordinal);
        var lineNo = 0;
        foreach (var raw in text.Split('\n'))
        {
            lineNo++;
            var line = raw.TrimEnd('\r');
            if (Encoding.UTF8.GetByteCount(line) > 4096)
                throw new UserError($"gyrolib.ini: line {lineNo} is longer than 4096 bytes.");
            var trimmed = line.Trim();
            if (trimmed.Length == 0 || trimmed.StartsWith('#') || trimmed.StartsWith(';')) continue;
            var eq = trimmed.IndexOf('=');
            if (eq < 0)
                throw new UserError($"gyrolib.ini: line {lineNo} has no '='.");
            var key = trimmed[..eq].Trim();
            var value = trimmed[(eq + 1)..].Trim();
            if (key.Length == 0)
                throw new UserError($"gyrolib.ini: line {lineNo} has an empty key.");
            if (!seen.Add(key))
                throw new UserError($"gyrolib.ini: duplicate key '{key}'.");
            entries.Add((key, value, lineNo));
        }

        var schemaEntry = entries.FirstOrDefault(e => e.Key == "schema");
        if (schemaEntry.Key is null)
            throw new UserError("gyrolib.ini has no schema line.");
        var schema = schemaEntry.Value;
        var comparison = CompareSchema(schema, CurrentSchema);
        if (comparison > 0)
            throw new UserError($"gyrolib.ini uses schema {schema}, newer than this manager supports ({CurrentSchema}); a newer GyroLib schema cannot be overwritten safely.");
        if (comparison != 0)
            throw new UserError($"gyrolib.ini uses schema {schema}; expected {CurrentSchema}.");

        var ini = new GyroLibIni();
        foreach (var def in GyroLibSettings.Shared) ini.Shared[def.Id] = def.Default;

        foreach (var (key, value, _) in entries)
        {
            if (key == "schema") continue;

            if (key == "ui.menu_key")
            {
                ini.MenuKey = ParseMenuKey(value);
                continue;
            }
            if (key == "ui.gamepad_menu_shortcut")
            {
                ini.GamepadMenuShortcut = value switch
                {
                    "0" => false,
                    "1" => true,
                    _ => throw new UserError($"gyrolib.ini: ui.gamepad_menu_shortcut must be 0 or 1, not '{value}'."),
                };
                continue;
            }
            if (key == "ui.language")
            {
                if (IsKnownLanguage(value)) ini.Language = CanonicalLanguage(value);
                continue;  // unknown language: keep "en"
            }

            if (key.StartsWith("calibration.device.", StringComparison.Ordinal))
            {
                ValidateCalibration(key, value);
                ini.Calibrations[key] = value;
                continue;
            }

            if (GyroLibSettings.FindShared(key) is { } shared)
            {
                var number = ParseNumber(key, value);
                CheckRangeAndValue(shared, number, key);
                ini.Shared[shared.Id] = GyroLibSettings.Quantize(shared, number);
                continue;
            }

            if (key.StartsWith("context.", StringComparison.Ordinal))
            {
                var rest = key["context.".Length..];
                var dot = rest.IndexOf('.');
                if (dot <= 0 || !uint.TryParse(rest[..dot], NumberStyles.None, CultureInfo.InvariantCulture, out var viewId))
                    throw new UserError($"gyrolib.ini: invalid context key '{key}'.");
                var suffix = rest[(dot + 1)..];
                if (suffix.Length == 0)
                    throw new UserError($"gyrolib.ini: invalid context key '{key}'.");

                if (suffix == "inherit")
                {
                    if (!uint.TryParse(value, NumberStyles.None, CultureInfo.InvariantCulture, out var parentId))
                        throw new UserError($"gyrolib.ini: {key} must be a view ID, not '{value}'.");
                    ini.GetOrCreateView(viewId).ParentId = parentId;
                    continue;
                }

                var def = GyroLibSettings.FindViewBySuffix(suffix);
                if (def is null)
                {
                    ini.UnknownKeys[key] = value;
                    continue;
                }
                var view = ini.GetOrCreateView(viewId);
                if (string.Equals(value, "inherit", StringComparison.OrdinalIgnoreCase))
                {
                    view.ExplicitInherits.Add(def.Id);
                    view.Values.Remove(def.Id);
                    continue;
                }
                var number = ParseNumber(key, value);
                CheckRangeAndValue(def, number, key);
                view.Values[def.Id] = GyroLibSettings.Quantize(def, number);
                continue;
            }

            ini.UnknownKeys[key] = value;
        }

        ini.DeriveAccelerationPresets();
        return ini;
    }

    static int CompareSchema(string text, string expected)
    {
        var a = ParseSchemaVersion(text);
        var b = ParseSchemaVersion(expected);
        for (var i = 0; i < 3; i++)
            if (a[i] != b[i]) return a[i].CompareTo(b[i]);
        return 0;
    }

    static int[] ParseSchemaVersion(string text)
    {
        var parts = text.Split('.');
        if (parts.Length is < 2 or > 3)
            throw new UserError($"gyrolib.ini: invalid schema '{text}'.");
        var version = new int[3];
        for (var i = 0; i < parts.Length; i++)
        {
            if (!int.TryParse(parts[i], NumberStyles.None, CultureInfo.InvariantCulture, out version[i]) || version[i] < 0)
                throw new UserError($"gyrolib.ini: invalid schema '{text}'.");
        }
        return version;
    }

    static string ParseMenuKey(string value)
    {
        if (value.Length == 0) return "";
        if ((value[0] == 'F' || value[0] == 'f') && value.Length is >= 2 and <= 3 && value[1] != '0'
            && int.TryParse(value[1..], NumberStyles.None, CultureInfo.InvariantCulture, out var n) && n is >= 1 and <= 24)
            return "F" + n.ToString(CultureInfo.InvariantCulture);
        throw new UserError($"gyrolib.ini: ui.menu_key must be empty or F1 to F24, not '{value}'.");
    }

    static bool IsLowerHex(string text) => text.All(c => c is (>= '0' and <= '9') or (>= 'a' and <= 'f'));

    static void ValidateCalibration(string key, string value)
    {
        var parts = key.Split('.');
        if (parts.Length != 4 || parts[0] != "calibration" || parts[1] != "device" || parts[3] != "manual"
            || parts[2].Length != 16 || !IsLowerHex(parts[2]))
            throw new UserError($"gyrolib.ini: invalid calibration key '{key}'.");
        var values = value.Split(',');
        if (values.Length != 4 || values.Any(v => !double.TryParse(v.Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out var d) || !double.IsFinite(d)))
            throw new UserError($"gyrolib.ini: {key} must be four finite numbers separated by commas.");
    }

    static double ParseNumber(string key, string text)
    {
        if (!double.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out var value) || !double.IsFinite(value))
            throw new UserError($"gyrolib.ini: {key} has invalid number '{text}'.");
        return value;
    }

    static void CheckRangeAndValue(GyroLibSettingDef def, double value, string key)
    {
        if (value < def.Min || value > def.Max)
            throw new UserError($"gyrolib.ini: {key}={value.ToString("G12", CultureInfo.InvariantCulture)} is outside {def.Min.ToString("G12", CultureInfo.InvariantCulture)}..{def.Max.ToString("G12", CultureInfo.InvariantCulture)}.");
        if (!GyroLibSettings.IsValidValue(def, value))
            throw new UserError($"gyrolib.ini: {key}={value.ToString("G12", CultureInfo.InvariantCulture)} is not a valid value.");
    }

    void DeriveAccelerationPresets()
    {
        foreach (var view in Views.Values.ToList())
        {
            if (view.ParentId == 0) continue;
            if (!view.Values.TryGetValue("gyro.acceleration", out var accel)) continue;
            var preset = (int)Math.Round(accel);
            if (Math.Abs(accel - preset) > 1e-9 || preset is < 0 or > 3) continue;
            var gain = GyroLibSettings.PresetGain(preset);
            var sensX = Resolve(view.Id, "gyro.sensitivity_x").Value;
            var sensY = Resolve(view.Id, "gyro.sensitivity_y").Value;
            DeriveIfMissing(view, "gyro.fast_sensitivity_x", sensX * gain);
            DeriveIfMissing(view, "gyro.fast_sensitivity_y", sensY * gain);
            DeriveIfMissing(view, "gyro.slow_threshold_dps", 5);
            DeriveIfMissing(view, "gyro.fast_threshold_dps", 75);
        }
    }

    static void DeriveIfMissing(GyroLibView view, string settingId, double value)
    {
        if (view.Values.ContainsKey(settingId) || view.ExplicitInherits.Contains(settingId)) return;
        var def = GyroLibSettings.FindView(settingId)!;
        view.Values[settingId] = GyroLibSettings.Quantize(def, value);
    }

    public (double Value, bool IsInherited, uint? SourceViewId) Resolve(uint viewId, string settingId)
    {
        if (GyroLibSettings.FindShared(settingId) is { } shared)
        {
            var sharedValue = Shared.TryGetValue(shared.Id, out var sv) ? sv : shared.Default;
            return (sharedValue, false, null);
        }

        var def = GyroLibSettings.FindView(settingId) ?? GyroLibSettings.FindViewBySuffix(settingId);
        if (def is null) return (0, false, null);

        var visited = new HashSet<uint>();
        var current = viewId;
        while (current != 0 && visited.Add(current))
        {
            if (!Views.TryGetValue(current, out var view)) break;
            if (view.Values.TryGetValue(def.Id, out var value))
                return (value, current != viewId, current);
            current = view.ParentId;
        }
        return (def.Default, false, null);
    }

    public void Set(uint viewId, string settingId, double value)
    {
        if (GyroLibSettings.FindShared(settingId) is { } shared)
        {
            Shared[shared.Id] = GyroLibSettings.Quantize(shared, value);
            return;
        }

        var def = GyroLibSettings.FindView(settingId) ?? GyroLibSettings.FindViewBySuffix(settingId)
            ?? throw new UserError($"Unknown GyroLib setting '{settingId}'.");
        var view = GetOrCreateView(viewId);
        var quantized = GyroLibSettings.Quantize(def, value);

        switch (def.Id)
        {
            case "flick.stick_release_threshold":
                SetLocal(view, def, quantized);
                CoupleRelease(view, def, quantized, "flick.stick_start_threshold", 1.0);
                return;
            case "flick.stick_start_threshold":
                SetLocal(view, def, quantized);
                CoupleStart(view, def, quantized, "flick.stick_release_threshold", 0.0);
                return;
            case "flick.touchpad_release_threshold":
                SetLocal(view, def, quantized);
                CoupleRelease(view, def, quantized, "flick.touchpad_start_threshold", 1.0);
                return;
            case "flick.touchpad_start_threshold":
                SetLocal(view, def, quantized);
                CoupleStart(view, def, quantized, "flick.touchpad_release_threshold", 0.0);
                return;
            case "gyro.acceleration":
                SetLocal(view, def, quantized);
                if (quantized >= 0 && quantized <= 3 && Math.Abs(quantized - Math.Round(quantized)) < 1e-9)
                    ApplyPreset(view, (int)Math.Round(quantized));
                return;
            case "gyro.sensitivity_x":
            case "gyro.sensitivity_y":
                SetLocal(view, def, quantized);
                var accel = Resolve(viewId, "gyro.acceleration").Value;
                if (accel >= 0 && accel <= 3 && Math.Abs(accel - Math.Round(accel)) < 1e-9)
                    ApplyPreset(view, (int)Math.Round(accel));
                return;
        }

        if (CurveIds.Contains(def.Id))
        {
            var resolved = Resolve(viewId, def.Id).Value;
            if (Math.Abs(quantized - resolved) > 1e-9)
            {
                if (view.ParentId != 0)
                {
                    var materialized = new Dictionary<string, double>(StringComparer.Ordinal);
                    foreach (var curveId in CurveIds)
                        if (!view.Values.ContainsKey(curveId))
                            materialized[curveId] = Resolve(viewId, curveId).Value;
                    foreach (var (curveId, curveValue) in materialized)
                    {
                        var curveDef = GyroLibSettings.FindView(curveId)!;
                        view.Values[curveId] = GyroLibSettings.Quantize(curveDef, curveValue);
                        view.ExplicitInherits.Remove(curveId);
                    }
                }
                view.Values["gyro.acceleration"] = 4;
                view.ExplicitInherits.Remove("gyro.acceleration");
            }
            SetLocal(view, def, quantized);
            return;
        }

        SetLocal(view, def, quantized);
    }

    static void SetLocal(GyroLibView view, GyroLibSettingDef def, double value)
    {
        view.Values[def.Id] = GyroLibSettings.Quantize(def, value);
        view.ExplicitInherits.Remove(def.Id);
    }

    void CoupleRelease(GyroLibView view, GyroLibSettingDef releaseDef, double releaseValue, string startId, double maxStart)
    {
        var startDef = GyroLibSettings.FindView(startId)!;
        var start = Resolve(view.Id, startId).Value;
        if (releaseValue >= start - 1e-9)
            SetLocal(view, startDef, Math.Min(maxStart, releaseValue + startDef.Step));
    }

    void CoupleStart(GyroLibView view, GyroLibSettingDef startDef, double startValue, string releaseId, double minRelease)
    {
        var releaseDef = GyroLibSettings.FindView(releaseId)!;
        var release = Resolve(view.Id, releaseId).Value;
        if (startValue <= release + 1e-9)
            SetLocal(view, releaseDef, Math.Max(minRelease, startValue - releaseDef.Step));
    }

    void ApplyPreset(GyroLibView view, int preset)
    {
        var gain = GyroLibSettings.PresetGain(preset);
        var sensX = Resolve(view.Id, "gyro.sensitivity_x").Value;
        var sensY = Resolve(view.Id, "gyro.sensitivity_y").Value;
        SetLocal(view, GyroLibSettings.FindView("gyro.fast_sensitivity_x")!, sensX * gain);
        SetLocal(view, GyroLibSettings.FindView("gyro.fast_sensitivity_y")!, sensY * gain);
        SetLocal(view, GyroLibSettings.FindView("gyro.slow_threshold_dps")!, 5);
        SetLocal(view, GyroLibSettings.FindView("gyro.fast_threshold_dps")!, 75);
    }

    public void ClearOverride(uint viewId, string settingId)
    {
        if (!Views.TryGetValue(viewId, out var view) || view.ParentId == 0) return;
        var def = GyroLibSettings.FindView(settingId) ?? GyroLibSettings.FindViewBySuffix(settingId);
        if (def is null) return;
        view.Values.Remove(def.Id);
        if (def.Id == "gyro.acceleration")
        {
            view.ExplicitInherits.Clear();
            return;
        }
        if (CurveIds.Contains(def.Id))
        {
            if (view.Values.TryGetValue("gyro.acceleration", out var accel) && accel >= 0 && accel < 4)
                view.ExplicitInherits.Add(def.Id);
            else
                view.ExplicitInherits.Remove(def.Id);
        }
        else
        {
            view.ExplicitInherits.Remove(def.Id);
        }
    }

    public void SetParent(uint viewId, uint parentId)
    {
        var view = GetOrCreateView(viewId);
        if (parentId == viewId)
            throw new UserError("A view can't inherit from itself.");
        if (parentId != 0)
        {
            if (!Views.ContainsKey(parentId))
                throw new UserError($"Parent view {parentId} doesn't exist.");
            var cursor = parentId;
            var visited = new HashSet<uint>();
            while (cursor != 0 && visited.Add(cursor))
            {
                if (cursor == viewId)
                    throw new UserError("A view can't inherit from itself through a cycle.");
                cursor = Views.TryGetValue(cursor, out var parent) ? parent.ParentId : 0;
            }
        }
        view.ParentId = parentId;
    }

    static string Format(double value) =>
        (value == 0 ? 0 : value).ToString("G12", CultureInfo.InvariantCulture);

    public string Serialize()
    {
        var lines = new List<string>
        {
            "# GyroLib settings",
            $"schema={CurrentSchema}",
            $"ui.menu_key={MenuKey}",
            $"ui.gamepad_menu_shortcut={(GamepadMenuShortcut ? 1 : 0)}",
            $"ui.language={Language}",
        };

        foreach (var def in GyroLibSettings.Shared)
        {
            var value = Shared.TryGetValue(def.Id, out var sharedValue) ? sharedValue : def.Default;
            lines.Add($"{def.IniSuffix}={Format(value)}");
        }

        foreach (var (key, value) in Calibrations)
            lines.Add($"{key}={value}");

        foreach (var view in Views.Values)
        {
            lines.Add($"# View {view.Id}");
            var prefix = $"context.{view.Id}.";
            if (view.ParentId == 0)
            {
                foreach (var def in GyroLibSettings.ViewSettings)
                {
                    var value = view.Values.TryGetValue(def.Id, out var own) ? own : def.Default;
                    lines.Add($"{prefix}{def.IniSuffix}={Format(value)}");
                }
                continue;
            }

            lines.Add($"{prefix}inherit={view.ParentId}");
            var presetOverride = view.Values.TryGetValue("gyro.acceleration", out var accel) && accel >= 0 && accel < 4;
            foreach (var def in GyroLibSettings.ViewSettings)
            {
                if (view.Values.TryGetValue(def.Id, out var value))
                    lines.Add($"{prefix}{def.IniSuffix}={Format(value)}");
                else if (presetOverride && view.ExplicitInherits.Contains(def.Id))
                    lines.Add($"{prefix}{def.IniSuffix}=inherit");
            }
        }

        foreach (var (key, value) in UnknownKeys)
            lines.Add($"{key}={value}");

        return string.Join("\n", lines) + "\n";
    }

    public static bool ExistsInDir(string dir) => File.Exists(Path.Combine(dir, FileName));

    public static GyroLibIni LoadFromDir(string dir, string language = "en")
    {
        var path = Path.Combine(dir, FileName);
        return File.Exists(path) ? Parse(File.ReadAllText(path, Encoding.UTF8)) : CreateDefault(language);
    }

    public void SaveToDir(string dir)
    {
        Directory.CreateDirectory(dir);
        var target = Path.Combine(dir, FileName);
        var tmp = target + ".tmp";
        File.WriteAllText(tmp, Serialize(), new UTF8Encoding(false));
        File.Move(tmp, target, true);
    }

    public static string ViewDisplayName(uint viewId) => viewId switch
    {
        CameraViewId => "Camera",
        AdsViewId => "ADS",
        AltAdsViewId => "ALT_ADS",
        OtherViewId => "OTHER",
        _ => $"View {viewId}",
    };

    public static string? ProfilePrefixOf(uint viewId) => viewId switch
    {
        AdsViewId => "Ads",
        AltAdsViewId => "AltAds",
        OtherViewId => "Other",
        _ => null,
    };
}
