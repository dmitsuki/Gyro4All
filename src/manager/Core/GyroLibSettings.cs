// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

namespace Gyro4AllManager.Core;

public enum GyroLibSettingKind { Bool, Number, Enum, Button, TriggerSide, ContactSide }

public sealed record GyroLibChoice(double Value, string Label);

/// <summary>
/// One setting of GyroLib (schema 0.2.0, src/detail/settings.def): its INI key, limits, default and when the panel shows it.
/// IniSuffix is the part after "context.&lt;id&gt;." in gyrolib.ini (sensitivity_x and sensitivity_y omit the gyro. prefix).
/// VisibleWhen gets a resolver of the effective value of a setting ID (for the view being edited).
/// </summary>
public sealed record GyroLibSettingDef(
    string Id,
    string IniSuffix,
    GyroLibSettingKind Kind,
    string Section,
    string Label,
    string Help,
    double Default,
    double Min = 0,
    double Max = 1,
    double Step = 1,
    string Unit = "",
    GyroLibChoice[]? Choices = null,
    Func<Func<string, double>, bool>? VisibleWhen = null);

/// <summary>The controller buttons GyroLib accepts (SDL_GamepadButton and its legacy combinations).</summary>
public static class GyroLibButtons
{
    public static readonly GyroLibChoice[] All =
    [
        new(0, "Off"),
        new(1, "A / Cross"),
        new(2, "B / Circle"),
        new(3, "X / Square"),
        new(4, "Y / Triangle"),
        new(5, "Back / Create / View"),
        new(6, "Guide"),
        new(7, "Start / Options / Menu"),
        new(8, "LS / L3"),
        new(9, "RS / R3"),
        new(10, "LB / L1"),
        new(11, "RB / R1"),
        new(12, "D-pad Up"),
        new(13, "D-pad Down"),
        new(14, "D-pad Left"),
        new(15, "D-pad Right"),
        new(16, "Misc 1"),
        new(17, "RP1 / R4"),
        new(18, "LP1 / L4"),
        new(19, "RP2 / R5"),
        new(20, "LP2 / L5"),
        new(21, "Touchpad click"),
        new(22, "Misc 2"),
        new(23, "Misc 3"),
        new(24, "Misc 4"),
        new(25, "Misc 5"),
        new(26, "Misc 6"),
        new(27, "Button 26"),
        new(28, "Button 27"),
        new(29, "Button 28"),
        new(30, "Button 29"),
        new(31, "Button 30"),
        new(32, "Button 31"),
        new(33, "L1 or R1 (legacy)"),
        new(34, "L1 and R1 (legacy)"),
        new(35, "L3 or R3 (legacy)"),
        new(36, "L3 and R3 (legacy)"),
        new(37, "L4 or R4 (legacy)"),
        new(38, "L4 and R4 (legacy)"),
        new(39, "L5 or R5 (legacy)"),
        new(40, "L5 and R5 (legacy)"),
    ];

    /// <summary>Buttons 0 to 32: the ones single-button bindings (camera.recenter_button, new bindings) take.</summary>
    public static readonly GyroLibChoice[] SingleButtons = All[..33];
}

/// <summary>The GyroLib 1.5.0 settings (schema 0.2.0), in the panel's order and grouped by section.</summary>
public static class GyroLibSettings
{
    public static readonly (string Code, string Name)[] SharedLanguages =
    [
        ("en", "English"), ("fr", "Français"), ("de", "Deutsch"), ("es", "Español"),
        ("it", "Italiano"), ("pt", "Português"), ("ru", "Русский"), ("zh-CN", "简体中文"),
    ];

    static readonly GyroLibChoice[] OffOnCalibration =
    [
        new(0, "Off"), new(1, "Menus only"), new(2, "Any time"),
    ];

    static readonly GyroLibChoice[] ActivationChoices =
    [
        new(0, "Always on"), new(3, "Hold to enable"), new(4, "Toggle"), new(5, "Hold to disable"), new(6, "Gyro off"),
    ];

    static readonly GyroLibChoice[] TriggerChoices =
    [
        new(0, "Off"), new(1, "Left (L2 / LT)"), new(2, "Right (R2 / RT)"), new(3, "Either"), new(4, "Both"),
    ];

    static readonly GyroLibChoice[] ContactChoices =
    [
        new(0, "Off"), new(1, "Left"), new(2, "Right"), new(3, "Either"), new(4, "Both"),
    ];

    static readonly GyroLibChoice[] AxesChoices =
    [
        new(0, "X"), new(1, "Y"), new(2, "Both"),
    ];

    static readonly GyroLibChoice[] SpaceChoices =
    [
        new(0, "Player Space"), new(1, "Local Yaw"), new(2, "Local Roll"), new(3, "World Space"),
        new(4, "Yaw + Roll"), new(5, "Local Space (Advanced)"), new(6, "Laser Pointer"),
        new(7, "Player Lean"), new(8, "World Lean"),
    ];

    static readonly GyroLibChoice[] TriggerDampingChoices =
    [
        new(0, "Off"), new(1, "Left (L2 / LT)"), new(2, "Right (R2 / RT)"), new(3, "Either"),
    ];

    static readonly GyroLibChoice[] TriggerDampingModeChoices =
    [
        new(0, "While moving"), new(1, "Light press (10%)"), new(2, "Full press (95%)"),
    ];

    static readonly GyroLibChoice[] AccelerationChoices =
    [
        new(0, "Off"), new(1, "Low (1.5x)"), new(2, "Medium (2x)"), new(3, "High (3x)"), new(4, "Custom"),
    ];

    static readonly GyroLibChoice[] FlickModeChoices =
    [
        new(0, "Off"), new(2, "Stick"), new(4, "Touchpad"), new(5, "Both"),
    ];

    static readonly GyroLibChoice[] FlickStyleChoices =
    [
        new(0, "Full"), new(1, "Pivot only"), new(2, "Rotate only"),
    ];

    static readonly GyroLibChoice[] FlickSnapChoices =
    [
        new(0, "Off"), new(1, "90 deg"), new(2, "45 deg"),
    ];

    static readonly GyroLibChoice[] SteamMouseChoices =
    [
        new(0, "Pass through"), new(1, "Block"), new(2, "Convert movement"),
    ];

    static string Suffix(string id) => id switch
    {
        "gyro.sensitivity_x" => "sensitivity_x",
        "gyro.sensitivity_y" => "sensitivity_y",
        _ => id,
    };

    static GyroLibSettingDef Num(string id, string section, string label, string help, double def, double min, double max,
        double step, string unit = "", Func<Func<string, double>, bool>? when = null) =>
        new(id, Suffix(id), GyroLibSettingKind.Number, section, label, help, def, min, max, step, unit, null, when);

    static GyroLibSettingDef Bool(string id, string section, string label, string help, double def,
        Func<Func<string, double>, bool>? when = null) =>
        new(id, Suffix(id), GyroLibSettingKind.Bool, section, label, help, def, 0, 1, 1, "", null, when);

    static GyroLibSettingDef Enum(string id, string section, string label, string help, double def,
        GyroLibChoice[] choices, Func<Func<string, double>, bool>? when = null) =>
        new(id, Suffix(id), GyroLibSettingKind.Enum, section, label, help, def, 0, choices.Max(c => c.Value), 1, "", choices, when);

    static GyroLibSettingDef Button(string id, string section, string label, string help, double def, double min, double max,
        Func<Func<string, double>, bool>? when = null) =>
        new(id, Suffix(id), GyroLibSettingKind.Button, section, label, help, def, min, max, 1, "", null, when);

    static GyroLibSettingDef Side(string id, GyroLibSettingKind kind, string section, string label, string help,
        GyroLibChoice[] choices, Func<Func<string, double>, bool>? when = null) =>
        new(id, Suffix(id), kind, section, label, help, 0, 0, choices.Max(c => c.Value), 1, "", choices, when);

    /// <summary>Shared settings (top-level keys, not per view).</summary>
    public static readonly GyroLibSettingDef[] Shared =
    [
        Enum("calibration.automatic", "Calibration", "Automatic calibration",
            "Calibrate the gyro while the game is in menus, or at any time (also during play).", 1, OffOnCalibration),
        Num("calibration.active_residual_limit_dps", "Calibration", "Active drift limit",
            "The largest leftover drift calibration may learn while the gyro is in use. Higher values follow a worn controller's wandering bias, but can absorb very slow turns.",
            0.15, 0, 2, 0.01, "deg/s", get => get("calibration.automatic") == 2),
        Num("calibration.active_time_constant_s", "Calibration", "Active calibration time",
            "How fast the drift correction is applied while the gyro is in use. Lower adapts faster.",
            8, 0.5, 30, 0.25, "s", get => get("calibration.automatic") == 2),
        Num("calibration.manual_reference_limit_dps", "Calibration", "Manual reference range",
            "How far automatic calibration may move away from a finished manual calibration.",
            0.5, 0, 2, 0.05, "deg/s", get => get("calibration.automatic") != 0),
    ];

    /// <summary>Per-view settings, in the panel's order.</summary>
    public static readonly GyroLibSettingDef[] ViewSettings =
    [
        // Activation
        Enum("gyro.activation", "Activation", "Gyro activation",
            "When the gyro turns the view: always, held or toggled with a button, or held to turn it off.", 0, ActivationChoices),
        Button("activation.button", "Activation", "Activation button", "The button that enables or disables the gyro.",
            0, 0, 40, get => get("gyro.activation") is var a && a != 0 && a != 6),
        Bool("activation.block_long_press", "Activation", "Block long press",
            "Stop the game from seeing a long press of the activation button.",
            0, get => get("gyro.activation") is var a && (a == 3 || a == 5)
                && get("activation.button") is var b && b >= 1 && b <= 32),
        Side("activation.trigger", GyroLibSettingKind.TriggerSide, "Activation", "Activation trigger",
            "A trigger also enables the gyro while pulled past the threshold.", TriggerChoices,
            get => get("gyro.activation") is var a && a != 0 && a != 6),
        Num("activation.trigger_threshold", "Activation", "Trigger threshold",
            "How far the activation trigger must be pulled.", 0.2, 0, 1, 0.05,
            when: get => get("gyro.activation") is var a && a != 0 && a != 6 && get("activation.trigger") != 0),
        Side("activation.touchpad", GyroLibSettingKind.ContactSide, "Activation", "Touchpad touch",
            "Touching this part of the touchpad enables the gyro.", ContactChoices,
            get => get("gyro.activation") is var a && a != 0 && a != 6),
        Side("activation.stick_touch", GyroLibSettingKind.ContactSide, "Activation", "Stick touch",
            "Touching a stick enables the gyro.", ContactChoices,
            get => get("gyro.activation") is var a && a != 0 && a != 6),
        Side("activation.grip_touch", GyroLibSettingKind.ContactSide, "Activation", "Grip touch",
            "Touching a grip enables the gyro.", ContactChoices,
            get => get("gyro.activation") is var a && a != 0 && a != 6),
        Side("activation.stick_deflection", GyroLibSettingKind.ContactSide, "Activation", "Stick deflection",
            "Moving a stick past the threshold enables the gyro.", ContactChoices,
            get => get("gyro.activation") is var a && a != 0 && a != 6),
        Num("activation.stick_threshold", "Activation", "Stick threshold",
            "How far the stick must move.", 0.2, 0, 1, 0.05,
            when: get => get("gyro.activation") is var a && a != 0 && a != 6 && get("activation.stick_deflection") != 0),
        Bool("activation.temporary_invert", "Activation", "Temporarily invert axes",
            "Invert the gyro while held to disable it.", 0, get => get("gyro.activation") == 5),
        Enum("gyro.temporary_invert_axes", "Activation", "Temporary invert axes",
            "Which axes are inverted while the gyro is held off.", 2, AxesChoices,
            get => get("gyro.activation") == 5 && get("activation.temporary_invert") != 0),
        Bool("activation.trackball", "Activation", "Trackball",
            "Keep turning after the gyro stops, slowing down over time.", 0, get => get("gyro.activation") == 5),
        Enum("gyro.trackball_axes", "Activation", "Trackball axes",
            "Which axes keep turning in trackball mode.", 2, AxesChoices,
            get => get("gyro.activation") == 5 && get("activation.trackball") != 0),
        Num("gyro.trackball_decay", "Activation", "Trackball decay",
            "How fast the trackball turn slows down.", 1, 0, 10, 0.1, "/s",
            get => get("gyro.activation") == 5 && get("activation.trackball") != 0),

        // Sensitivity and space
        Num("gyro.sensitivity_x", "Sensitivity and space", "Horizontal sensitivity",
            "How fast the gyro turns the view sideways.", 2.5, 0, 20, 0.1, "x",
            get => get("gyro.activation") != 6),
        Num("gyro.sensitivity_y", "Sensitivity and space", "Vertical sensitivity",
            "How fast the gyro turns the view up and down.", 2.5, 0, 20, 0.1, "x",
            get => get("gyro.activation") != 6),
        Bool("gyro.invert_x", "Sensitivity and space", "Invert horizontal",
            "Turn the view the other way sideways.", 0, get => get("gyro.activation") != 6),
        Bool("gyro.invert_y", "Sensitivity and space", "Invert vertical",
            "Turn the view the other way up and down.", 0, get => get("gyro.activation") != 6),
        Bool("gyro.invert_roll", "Sensitivity and space", "Invert roll",
            "Turn the view the other way around the roll axis.", 0, get => get("gyro.activation") != 6),
        Enum("gyro.space", "Sensitivity and space", "Gyro space",
            "How controller rotation maps to view movement.", 0, SpaceChoices,
            get => get("gyro.activation") != 6),
        Num("gyro.local_angle_degrees", "Sensitivity and space", "Local space angle",
            "The angle of the local space axes.", 0, -180, 180, 1, "deg",
            get => get("gyro.activation") != 6 && get("gyro.space") == 5),
        Num("gyro.local_roll_percent", "Sensitivity and space", "Local space roll",
            "How much of the controller's roll turns the view in local space.", 100, -100, 100, 1, "%",
            get => get("gyro.activation") != 6 && get("gyro.space") == 5),
        Bool("gyro.zoom_compensation", "Sensitivity and space", "Adapt to Zoom",
            "Scale the gyro sensitivity with the camera's field of view.", 0,
            get => get("gyro.activation") != 6),

        // Smoothing and trigger damping
        Num("gyro.smoothing_ms", "Smoothing and trigger damping", "Smoothing",
            "Average sensor motion over this time. 0 = off.", 0, 0, 500, 5, "ms",
            get => get("gyro.activation") != 6),
        Num("gyro.smoothing_threshold_dps", "Smoothing and trigger damping", "Smoothing threshold",
            "Smooth only motion slower than this.", 5, 0, 100, 0.5, "deg/s",
            get => get("gyro.activation") != 6 && get("gyro.smoothing_ms") > 0),
        Num("gyro.tightening_dps", "Smoothing and trigger damping", "Small movement stabilization",
            "Scale motion below this speed down. 0 = off.", 0, 0, 10, 0.05, "deg/s",
            get => get("gyro.activation") != 6),
        Num("gyro.speed_deadzone_dps", "Smoothing and trigger damping", "Gyro speed deadzone",
            "Stop the camera at or below this speed. 0 = off.", 0, 0, 10, 0.05, "deg/s",
            get => get("gyro.activation") != 6),
        Enum("gyro.trigger_damping", "Smoothing and trigger damping", "Trigger damping",
            "The trigger that slows the gyro.", 0, TriggerDampingChoices,
            get => get("gyro.activation") != 6),
        Enum("gyro.trigger_damping_mode", "Smoothing and trigger damping", "Damping timing",
            "When trigger damping applies.", 0, TriggerDampingModeChoices,
            get => get("gyro.activation") != 6 && get("gyro.trigger_damping") != 0),
        Num("gyro.trigger_damping_percent", "Smoothing and trigger damping", "Damping amount",
            "How much the gyro slows. 100% stops it.", 50, 0, 100, 5, "%",
            get => get("gyro.activation") != 6 && get("gyro.trigger_damping") != 0),

        // Acceleration
        Enum("gyro.acceleration", "Acceleration", "Acceleration",
            "Turn faster when the controller moves fast.", 0, AccelerationChoices,
            get => get("gyro.activation") != 6),
        Num("gyro.fast_sensitivity_x", "Acceleration", "Fast horizontal sensitivity",
            "Horizontal sensitivity when the controller moves fast.", 2.5, 0, 60, 0.05, "x",
            get => get("gyro.activation") != 6 && get("gyro.acceleration") != 0),
        Num("gyro.fast_sensitivity_y", "Acceleration", "Fast vertical sensitivity",
            "Vertical sensitivity when the controller moves fast.", 2.5, 0, 60, 0.05, "x",
            get => get("gyro.activation") != 6 && get("gyro.acceleration") != 0),
        Num("gyro.slow_threshold_dps", "Acceleration", "Slow threshold",
            "Below this speed the normal sensitivity applies.", 5, 0, 200, 1, "deg/s",
            get => get("gyro.activation") != 6 && get("gyro.acceleration") != 0),
        Num("gyro.fast_threshold_dps", "Acceleration", "Fast threshold",
            "Above this speed the fast sensitivity applies.", 75, 0, 500, 1, "deg/s",
            get => get("gyro.activation") != 6 && get("gyro.acceleration") != 0),

        // Flick stick
        Enum("flick.mode", "Flick stick", "Flick stick",
            "Turn the view with quick flicks of the right stick or touchpad.", 0, FlickModeChoices),
        Enum("flick.style", "Flick stick", "Style",
            "What a flick does: turn to the direction and then rotate, or only one of them.", 0, FlickStyleChoices,
            get => get("flick.mode") != 0),
        Num("flick.duration_ms", "Flick stick", "Flick duration",
            "How long the turn of a flick takes.", 150, 0, 1000, 5, "ms",
            get => get("flick.mode") != 0 && get("flick.style") != 2),
        Num("flick.duration_exponent", "Flick stick", "Duration curve",
            "How the flick duration changes with the flick's angle.", 0, 0, 2, 0.1,
            when: get => get("flick.mode") != 0 && get("flick.style") != 2),
        Enum("flick.snap", "Flick stick", "Snap",
            "Snap flicks to 90 or 45 degree directions.", 0, FlickSnapChoices,
            get => get("flick.mode") != 0 && get("flick.style") != 2),
        Num("flick.snap_strength", "Flick stick", "Snap strength",
            "How strongly flicks snap to the nearest direction.", 1, 0, 1, 0.05,
            when: get => get("flick.mode") != 0 && get("flick.style") != 2 && get("flick.snap") != 0),
        Num("flick.forward_deadzone_degrees", "Flick stick", "Forward deadzone",
            "Angles near straight ahead don't flick.", 0, 0, 45, 1, "deg",
            get => get("flick.mode") != 0 && get("flick.style") != 2),
        Num("flick.smoothing_ms", "Flick stick", "Flick smoothing",
            "Smooth the rotation after a flick.", 30, 0, 100, 5, "ms",
            get => get("flick.mode") != 0 && get("flick.style") != 1),
        Num("flick.smoothing_threshold_dps", "Flick stick", "Flick smoothing threshold",
            "Smooth only rotation slower than this.", 45, 0, 360, 5, "deg/s",
            get => get("flick.mode") != 0 && get("flick.style") != 1),
        Num("flick.stick_release_threshold", "Flick stick", "Stick release threshold",
            "How far the stick must return to its centre to end a flick.", 0.65, 0, 0.95, 0.05,
            when: get => get("flick.mode") == 2 || get("flick.mode") == 5),
        Num("flick.stick_start_threshold", "Flick stick", "Stick start threshold",
            "How far the stick must move to start a flick.", 0.9, 0.05, 1, 0.05,
            when: get => get("flick.mode") == 2 || get("flick.mode") == 5),
        Num("flick.touchpad_release_threshold", "Flick stick", "Touchpad release threshold",
            "How close to the touchpad centre a flick must end.", 0.2, 0, 0.95, 0.05,
            when: get => get("flick.mode") == 4 || get("flick.mode") == 5),
        Num("flick.touchpad_start_threshold", "Flick stick", "Touchpad start threshold",
            "How far from the touchpad centre a flick starts.", 0.35, 0.05, 1, 0.05,
            when: get => get("flick.mode") == 4 || get("flick.mode") == 5),

        // Recenter and Steam Input
        Button("camera.recenter_button", "Recenter and Steam Input", "Recenter button",
            "Press to level the view's pitch again.", 0, 0, 32),
        Num("camera.recenter_duration_ms", "Recenter and Steam Input", "Recenter duration",
            "How long recentering takes. 0 = at once.", 0, 0, 1000, 5, "ms",
            get => get("camera.recenter_button") != 0),
        Enum("input.steam_mouse", "Recenter and Steam Input", "Steam Input mouse",
            "What to do with Steam Input's mouse movement while the gyro is active.", 1, SteamMouseChoices),
    ];

    public static GyroLibSettingDef? FindShared(string id) => Shared.FirstOrDefault(s => s.Id == id);

    public static GyroLibSettingDef? FindView(string id) => ViewSettings.FirstOrDefault(s => s.Id == id);

    public static GyroLibSettingDef? FindViewBySuffix(string suffix) =>
        ViewSettings.FirstOrDefault(s => s.IniSuffix == suffix || s.Id == suffix);

    /// <summary>Clamps to the setting's range and rounds to its step without floating-point noise.</summary>
    public static double Quantize(GyroLibSettingDef def, double value)
    {
        if (!double.IsFinite(value)) value = def.Default;
        var clamped = Math.Clamp(value, def.Min, def.Max);
        if (def.Step <= 0) return clamped;
        var steps = Math.Round(clamped / def.Step, MidpointRounding.AwayFromZero);
        var result = Math.Round(steps * def.Step, DecimalsOf(def.Step), MidpointRounding.AwayFromZero);
        return Math.Clamp(result, def.Min, def.Max);
    }

    static int DecimalsOf(double step)
    {
        var scaled = Math.Abs(step);
        var decimals = 0;
        while (decimals < 6 && Math.Abs(scaled - Math.Round(scaled)) > 1e-9)
        {
            scaled *= 10;
            decimals++;
        }
        return decimals;
    }

    /// <summary>GyroLib's valid_profile_value: the activation modes and flick modes it accepts, and the enum choices.</summary>
    public static bool IsValidProfileValue(string id, double value) => id switch
    {
        "gyro.activation" => value is 0 or 3 or 4 or 5 or 6,
        "flick.mode" => value is 0 or 2 or 4 or 5,
        _ => (FindView(id) ?? FindShared(id)) is { } def
            ? def.Choices is null || def.Choices.Any(c => Math.Abs(c.Value - value) < 1e-9)
            : true,
    };

    public static bool IsValidValue(GyroLibSettingDef def, double value) => IsValidProfileValue(def.Id, value);

    /// <summary>Acceleration preset gain: Off 1x, Low 1.5x, Medium 2x, High 3x.</summary>
    public static double PresetGain(int preset) => preset switch
    {
        1 => 1.5,
        2 => 2,
        3 => 3,
        _ => 1,
    };
}
