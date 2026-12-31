// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

using System.Globalization;
using System.Text;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Layout;
using Avalonia.Media;
using Gyro4AllManager.Core;
using static Gyro4AllManager.Core.Texts;

namespace Gyro4AllManager;

/// <summary>The tabbed editor of gyrolib.ini (schema 0.2.0) and of the profile trigger keys in Gyro4All.ini.</summary>
sealed class GyroLibForm : StackPanel
{
    sealed class Row
    {
        public required GyroLibSettingDef Def { get; init; }
        public required uint ViewId { get; init; }
        public required bool Shared { get; init; }
        public required bool Child { get; init; }
        public required Control Element { get; init; }
        public required Button Reset { get; init; }
        public required TextBlock State { get; init; }
        public required Func<double> Get { get; init; }
        public required Action<double> Put { get; init; }
    }

    sealed class TriggerState
    {
        public string Button = "";
        public string Mode = "";
        public double Threshold = 24.4;
        public string StartButton = "";
        public string StartMode = "";
        public double StartThreshold = 24.4;
        public bool Locked;
    }

    readonly string _dir;
    readonly GyroLibIni _ini;
    readonly Dictionary<string, (string Value, bool FromProfile)> _gameValues;
    readonly Dictionary<string, TriggerState> _triggers = new(StringComparer.Ordinal);
    readonly InfoBar _problem = new() { Severity = Severity.Error, IsClosable = false };
    readonly TabStrip _tabs = new() { Classes = { "Views" } };
    readonly StackPanel _addPanel = new() { IsVisible = false, Spacing = 8 };
    readonly TextBox _addId = new() { Width = 110 };
    readonly ComboBox _addParent = new() { HorizontalAlignment = HorizontalAlignment.Stretch };
    readonly StackPanel _content = new() { Spacing = 12 };
    readonly List<uint> _viewIds = [];
    readonly List<Row> _rows = [];
    readonly List<(TextBlock Header, List<Row> Rows)> _sections = [];
    bool _newFile;
    bool _refreshing;
    bool _switching;
    string _initialGyroLib;

    public GyroLibForm(Game game)
        : this(Installer.ModDir(game), Texts.Language, GameSettings.LoadFromDir(Installer.ModDir(game), GameSettings.ProfileIni(game))) { }

    public GyroLibForm(string dir, string language = "en")
        : this(dir, language, GameSettings.LoadFromDir(dir)) { }

    GyroLibForm(string dir, string language, Dictionary<string, (string Value, bool FromProfile)> gameValues)
    {
        _dir = dir;
        _gameValues = gameValues;
        (_ini, _newFile) = LoadIni(dir, language);
        _ini.EnsureStandardViews();
        _initialGyroLib = _ini.Serialize();
        BuildTriggers();
        Width = 720;
        Spacing = 12;
        Margin = new(0, 0, 20, 0);  // the scroll bar's place
        BuildLayout();
    }

    public bool HasChanges => _newFile || _ini.Serialize() != _initialGyroLib || ProfileChanges().Count > 0;

    /// <summary>False, with the reason on top, when a value isn't valid.</summary>
    public bool Check()
    {
        var message = "";
        if (!IsMenuKey(_ini.MenuKey)) message = Tr("The menu shortcut must be None or F1 to F24.");
        if (message.Length == 0) message = CheckValues();
        if (message.Length == 0) message = CheckTriggers();
        _problem.Message = message;
        _problem.IsOpen = message.Length > 0;
        if (_problem.IsOpen) _problem.BringIntoView();
        return !_problem.IsOpen;
    }

    public void Save()
    {
        _ini.SaveToDir(_dir);
        var changes = ProfileChanges();
        if (changes.Count > 0) GameSettings.SaveToDir(_dir, changes);
        _initialGyroLib = _ini.Serialize();
        _newFile = false;
        foreach (var state in _triggers.Values)
        {
            state.StartButton = state.Button;
            state.StartMode = state.Mode;
            state.StartThreshold = state.Threshold;
        }
    }

    static (GyroLibIni, bool) LoadIni(string dir, string language)
    {
        var path = Platform.FindFileIgnoreCase(dir, GyroLibIni.FileName);
        if (path is null) return (GyroLibIni.CreateDefault(language), true);
        if (Path.GetFileName(path) == GyroLibIni.FileName) return (GyroLibIni.LoadFromDir(dir, language), false);
        return (GyroLibIni.Parse(File.ReadAllText(path, Encoding.UTF8)), false);
    }

    void BuildTriggers()
    {
        foreach (var prefix in GameSettings.ProfilePrefixes)
        {
            var button = _gameValues.TryGetValue(prefix + "ProfileButton", out var b) ? b : ("", false);
            var mode = _gameValues.TryGetValue(prefix + "ProfileMode", out var m) ? m : ("", false);
            var threshold = _gameValues.TryGetValue(prefix + "ProfileTriggerThreshold", out var t) ? t : ("24.4", false);
            var value = double.TryParse(threshold.Item1, NumberStyles.Float, CultureInfo.InvariantCulture, out var parsed) && double.IsFinite(parsed)
                ? Math.Clamp(parsed, 1, 100) : 24.4;
            _triggers[prefix] = new TriggerState
            {
                Button = button.Item1,
                Mode = mode.Item1,
                Threshold = value,
                StartButton = button.Item1,
                StartMode = mode.Item1,
                StartThreshold = value,
                Locked = button.Item2 || mode.Item2 || threshold.Item2,
            };
        }
    }

    void BuildLayout()
    {
        Children.Add(_problem);
        if (_newFile)
            Children.Add(new InfoBar
            {
                Severity = Severity.Informational,
                IsClosable = false,
                IsOpen = true,
                Message = Tr("gyrolib.ini will be created with Gyro4All defaults when you save."),
            });

        _tabs.SelectionChanged += (_, _) => { if (!_switching) ShowTab(); };
        Children.Add(new ScrollViewer
        {
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            VerticalScrollBarVisibility = ScrollBarVisibility.Disabled,
            Content = _tabs,
        });

        var addToggle = new Button { Content = Tr("Add view..."), Padding = new(10, 4), FontSize = 12, HorizontalAlignment = HorizontalAlignment.Left };
        BuildAddPanel();
        addToggle.Click += (_, _) =>
        {
            FillParentList();
            _addPanel.IsVisible = !_addPanel.IsVisible;
        };
        Children.Add(new StackPanel { Spacing = 8, Children = { addToggle, _addPanel } });
        Children.Add(_content);
        RebuildTabs();
    }

    void BuildAddPanel()
    {
        _addId.PlaceholderText = Tr("View ID");
        AutomationProperties.SetName(_addId, Tr("View ID"));
        AutomationProperties.SetName(_addParent, Tr("Parent view"));
        var add = new Button { Content = Tr("Add"), Classes = { "accent" } };
        var cancel = new Button { Content = Tr("Cancel") };
        add.Click += (_, _) => AddView();
        cancel.Click += (_, _) => _addPanel.IsVisible = false;
        var grid = new Grid { ColumnSpacing = 8, ColumnDefinitions = new("Auto,*,Auto,Auto") };
        Grid.SetColumn(_addParent, 1);
        Grid.SetColumn(add, 2);
        Grid.SetColumn(cancel, 3);
        grid.Children.Add(_addId);
        grid.Children.Add(_addParent);
        grid.Children.Add(add);
        grid.Children.Add(cancel);
        _addPanel.Children.Add(new TextBlock { Classes = { "Dim" }, FontSize = 12, Text = Tr("A view inherits its parent's settings until you change one. View IDs start at 2.") });
        _addPanel.Children.Add(grid);
    }

    void FillParentList()
    {
        var selected = _addParent.SelectedIndex;
        _refreshing = true;
        try
        {
            _addParent.Items.Clear();
            foreach (var id in _viewIds)
                _addParent.Items.Add(new ComboBoxItem { Content = ViewName(id), Tag = id });
            if (selected >= 0 && selected < _addParent.Items.Count) _addParent.SelectedIndex = selected;
            else _addParent.SelectedIndex = Math.Max(0, _viewIds.IndexOf(GyroLibIni.CameraViewId));
        }
        finally { _refreshing = false; }
    }

    void AddView()
    {
        _problem.IsOpen = false;
        if (!uint.TryParse((_addId.Text ?? "").Trim(), NumberStyles.None, CultureInfo.InvariantCulture, out var id) || id < 2)
        {
            ShowProblem(Tr("Enter a view ID from 2 up."));
            return;
        }
        if (_ini.Views.ContainsKey(id))
        {
            ShowProblem(TrF($"View {id} already exists."));
            return;
        }
        if (_addParent.SelectedItem is not ComboBoxItem { Tag: uint parentId })
        {
            ShowProblem(Tr("Choose a parent view."));
            return;
        }
        try { _ini.SetParent(id, parentId); }
        catch (UserError e)
        {
            ShowProblem(e.Message);
            return;
        }
        _addId.Text = "";
        _addPanel.IsVisible = false;
        RebuildTabs(id);
    }

    void ShowProblem(string message)
    {
        _problem.Message = message;
        _problem.IsOpen = message.Length > 0;
        if (_problem.IsOpen) _problem.BringIntoView();
    }

    void RebuildTabs(uint? selectViewId = null)
    {
        var oldIndex = _tabs.SelectedIndex;
        _switching = true;
        try
        {
            _viewIds.Clear();
            _viewIds.Add(GyroLibIni.CameraViewId);
            _viewIds.Add(GyroLibIni.AdsViewId);
            _viewIds.Add(GyroLibIni.AltAdsViewId);
            _viewIds.Add(GyroLibIni.OtherViewId);
            foreach (var id in _ini.Views.Keys)
                if (!_viewIds.Contains(id)) _viewIds.Add(id);
            _tabs.Items.Clear();
            _tabs.Items.Add(new TabStripItem { Content = Tr("General") });
            foreach (var id in _viewIds) _tabs.Items.Add(new TabStripItem { Content = ViewName(id) });
            var index = selectViewId is { } chosen ? _viewIds.IndexOf(chosen) + 1
                : oldIndex >= 0 && oldIndex < _tabs.Items.Count ? oldIndex : 0;
            _tabs.SelectedIndex = Math.Max(0, index);
        }
        finally { _switching = false; }
        ShowTab();
    }

    void ShowTab()
    {
        var index = _tabs.SelectedIndex;
        if (index < 0) return;
        _refreshing = true;
        _content.Children.Clear();
        _rows.Clear();
        _sections.Clear();
        try
        {
            if (index == 0)
            {
                BuildGeneral();
            }
            else
            {
                var viewIndex = index - 1;
                if (viewIndex < 0 || viewIndex >= _viewIds.Count) return;
                BuildView(_viewIds[viewIndex]);
            }
        }
        finally { _refreshing = false; }
        RefreshCurrent();
    }

    void BuildGeneral()
    {
        var menuKey = new ComboBox { HorizontalAlignment = HorizontalAlignment.Stretch };
        menuKey.Items.Add(Tr("None"));
        for (var n = 1; n <= 24; n++) menuKey.Items.Add($"F{n}");
        menuKey.SelectedIndex = MenuKeyIndex(_ini.MenuKey);
        menuKey.SelectionChanged += (_, _) =>
        {
            if (_refreshing || menuKey.SelectedIndex < 0) return;
            _ini.MenuKey = menuKey.SelectedIndex == 0 ? "" : $"F{menuKey.SelectedIndex}";
        };
        AutomationProperties.SetName(menuKey, Tr("Menu shortcut"));
        _content.Children.Add(SettingRow(Tr("Menu shortcut"), "", menuKey));

        var padMenu = new ToggleSwitch { OnContent = Tr("On"), OffContent = Tr("Off") };
        padMenu.IsChecked = _ini.GamepadMenuShortcut;
        padMenu.IsCheckedChanged += (_, _) =>
        {
            if (_refreshing) return;
            _ini.GamepadMenuShortcut = padMenu.IsChecked == true;
        };
        AutomationProperties.SetName(padMenu, Tr("Controller menu shortcut (Back + Start)"));
        _content.Children.Add(SettingRow(Tr("Controller menu shortcut (Back + Start)"), "", padMenu));

        var language = new ComboBox { HorizontalAlignment = HorizontalAlignment.Stretch };
        foreach (var l in GyroLibSettings.SharedLanguages) language.Items.Add(l.Name);
        language.SelectedIndex = Math.Max(0, Array.FindIndex(GyroLibSettings.SharedLanguages, l => string.Equals(l.Code, _ini.Language, StringComparison.OrdinalIgnoreCase)));
        language.SelectionChanged += (_, _) =>
        {
            if (_refreshing || language.SelectedIndex < 0) return;
            _ini.Language = GyroLibSettings.SharedLanguages[language.SelectedIndex].Code;
        };
        AutomationProperties.SetName(language, Tr("Panel language"));
        _content.Children.Add(SettingRow(Tr("Panel language"), "", language));

        AddSettings(_content, 0, GyroLibSettings.Shared, shared: true);

        _content.Children.Add(new TextBlock
        {
            Classes = { "Dim" }, FontSize = 12,
            Text = TrF($"{_ini.Calibrations.Count} saved controller calibration(s) and {_ini.UnknownKeys.Count} unknown key(s) are preserved as they are."),
        });
    }

    void BuildView(uint viewId)
    {
        var view = _ini.GetOrCreateView(viewId);
        if (GyroLibIni.ProfilePrefixOf(viewId) is { } prefix) _content.Children.Add(BuildTriggerCard(prefix));
        if (view.ParentId != 0)
            _content.Children.Add(new Border
            {
                Classes = { "Card" }, Padding = new(12, 8),
                Child = new TextBlock { Classes = { "Dim" }, Text = TrF($"Inherits from {ViewName(view.ParentId)}") },
            });
        AddSettings(_content, viewId, GyroLibSettings.ViewSettings, shared: false);
    }

    Border BuildTriggerCard(string prefix)
    {
        var state = _triggers[prefix];
        var card = new StackPanel { Spacing = 10 };
        card.Children.Add(new TextBlock { Text = Tr("Profile activator (Gyro4All.ini)"), Classes = { "CardTitle" }, TextWrapping = TextWrapping.Wrap });
        card.Children.Add(new TextBlock
        {
            Classes = { "Dim" }, FontSize = 12,
            Text = Tr("Enables this view while a button is held or toggled. It needs both a button and a mode."),
        });
        if (state.Locked)
            card.Children.Add(new TextBlock
            {
                Classes = { "Dim" }, FontSize = 12,
                Text = Tr("Set by this game's profile: change it there (Profile button)."),
            });

        var buttonChoices = new List<(string Value, string Label)> { ("", Tr("(none)")) };
        foreach (var names in PadButtons.Names) buttonChoices.Add((names[0], string.Join(" / ", names.Take(2))));
        var modeChoices = new (string Value, string Label)[] { ("", Tr("(needs a button)")), ("Hold", Tr("Hold")), ("Toggle", Tr("Toggle")) };

        var buttonBox = new ComboBox { HorizontalAlignment = HorizontalAlignment.Stretch, IsEnabled = !state.Locked };
        foreach (var choice in buttonChoices) buttonBox.Items.Add(choice.Label);
        var modeBox = new ComboBox { HorizontalAlignment = HorizontalAlignment.Stretch, IsEnabled = !state.Locked };
        foreach (var choice in modeChoices) modeBox.Items.Add(choice.Label);
        var threshold = new NumericUpDown
        {
            Minimum = 1, Maximum = 100, Increment = 1, ClipValueToMinMax = true, FormatString = "0.0",
            IsEnabled = !state.Locked, HorizontalAlignment = HorizontalAlignment.Stretch,
        };
        AutomationProperties.SetName(buttonBox, Tr("Profile button"));
        AutomationProperties.SetName(modeBox, Tr("Profile mode"));
        AutomationProperties.SetName(threshold, Tr("Trigger threshold (%)"));

        var modeRow = SettingRow(Tr("Mode"), "", modeBox);
        var thresholdRow = SettingRow(Tr("Trigger threshold (%)"), Tr("How far the trigger must be pulled. 100 = only a full pull."), threshold);

        _refreshing = true;
        try
        {
            buttonBox.SelectedIndex = Math.Max(0, PadButtons.Index(state.Button) + 1);
            modeBox.SelectedIndex = Math.Max(0, Array.FindIndex(modeChoices, c => Text.Same(c.Value, state.Mode)));
            threshold.Value = (decimal)state.Threshold;
        }
        finally { _refreshing = false; }

        void UpdateVisibility()
        {
            modeRow.IsVisible = state.Button.Length > 0;
            thresholdRow.IsVisible = PadButtons.IsTrigger(state.Button);
        }
        buttonBox.SelectionChanged += (_, _) =>
        {
            if (_refreshing || buttonBox.SelectedIndex < 0) return;
            state.Button = buttonChoices[buttonBox.SelectedIndex].Value;
            UpdateVisibility();
        };
        modeBox.SelectionChanged += (_, _) =>
        {
            if (_refreshing || modeBox.SelectedIndex < 0) return;
            state.Mode = modeChoices[modeBox.SelectedIndex].Value;
        };
        threshold.ValueChanged += (_, _) =>
        {
            if (_refreshing || threshold.Value is null) return;
            state.Threshold = (double)threshold.Value;
        };
        UpdateVisibility();

        card.Children.Add(SettingRow(Tr("Button"), "", buttonBox));
        card.Children.Add(modeRow);
        card.Children.Add(thresholdRow);
        return new Border { Classes = { "Card" }, Child = card };
    }

    void AddSettings(StackPanel parent, uint viewId, IEnumerable<GyroLibSettingDef> defs, bool shared)
    {
        string? section = null;
        List<Row>? currentRows = null;
        foreach (var def in defs)
        {
            if (!string.Equals(section, def.Section, StringComparison.Ordinal))
            {
                section = def.Section;
                var header = new TextBlock
                {
                    Text = Tr(def.Section), Classes = { "CardTitle" }, Margin = new(0, 10, 0, 0), TextWrapping = TextWrapping.Wrap,
                };
                parent.Children.Add(header);
                currentRows = [];
                _sections.Add((header, currentRows));
            }
            var row = BuildRow(viewId, def, shared);
            parent.Children.Add(row.Element);
            _rows.Add(row);
            currentRows!.Add(row);
        }
    }

    Row BuildRow(uint viewId, GyroLibSettingDef def, bool shared)
    {
        var current = _ini.Resolve(viewId, def.Id).Value;
        var (control, get, put) = Editor(viewId, def, current);
        var oldRefreshing = _refreshing;
        _refreshing = true;
        try { put(current); }
        finally { _refreshing = oldRefreshing; }
        control.VerticalAlignment = VerticalAlignment.Center;
        AutomationProperties.SetName(control, Tr(def.Label));

        var label = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
        label.Children.Add(new TextBlock { Text = Tr(def.Label), TextWrapping = TextWrapping.Wrap });
        if (def.Help.Length > 0)
            label.Children.Add(new TextBlock { Text = Tr(def.Help), Classes = { "Dim" }, FontSize = 12 });
        var state = new TextBlock { FontSize = 11, TextWrapping = TextWrapping.Wrap, IsVisible = false };
        label.Children.Add(state);

        var view = shared ? null : _ini.GetOrCreateView(viewId);
        var child = !shared && view is { ParentId: not 0 };
        Button reset;
        if (child)
        {
            reset = new Button
            {
                Content = Tr("Inherit"), Padding = new(8, 4), FontSize = 12, VerticalAlignment = VerticalAlignment.Center,
            };
            AutomationProperties.SetName(reset, TrF($"Inherit {Tr(def.Label)}"));
            ToolTip.SetTip(reset, Tr("Back to the parent's value"));
            reset.Click += (_, _) =>
            {
                _ini.ClearOverride(viewId, def.Id);
                SyncCurrent();
            };
        }
        else
        {
            reset = new Button { Content = Ui.Icon("UndoIcon", 12), VerticalAlignment = VerticalAlignment.Center };
            AutomationProperties.SetName(reset, TrF($"Reset {Tr(def.Label)}"));
            ToolTip.SetTip(reset, Tr("Back to the default"));
            var fallback = shared ? def.Default : DefaultOf(viewId, def);
            reset.Click += (_, _) =>
            {
                _ini.Set(shared ? 0u : viewId, def.Id, fallback);
                SyncCurrent();
            };
        }

        Grid.SetColumn(control, 1);
        Grid.SetColumn(reset, 2);
        var element = new Grid
        {
            ColumnSpacing = 12,
            ColumnDefinitions = new("*,200,Auto"),
            Children = { label, control, reset },
        };
        return new Row
        {
            Def = def, ViewId = viewId, Shared = shared, Child = child, Element = element, Reset = reset, State = state, Get = get, Put = put,
        };
    }

    (Control, Func<double>, Action<double>) Editor(uint viewId, GyroLibSettingDef def, double current)
    {
        void Set(double value)
        {
            _ini.Set(viewId, def.Id, value);
            SyncCurrent();
        }

        switch (def.Kind)
        {
            case GyroLibSettingKind.Bool:
            {
                var toggle = new ToggleSwitch { OnContent = Tr("On"), OffContent = Tr("Off") };
                toggle.IsCheckedChanged += (_, _) =>
                {
                    if (_refreshing) return;
                    Set(toggle.IsChecked == true ? 1 : 0);
                };
                return (toggle, () => toggle.IsChecked == true ? 1 : 0, value => toggle.IsChecked = value != 0);
            }
            case GyroLibSettingKind.Number:
            {
                var number = new NumericUpDown
                {
                    Minimum = (decimal)def.Min, Maximum = (decimal)def.Max, Increment = (decimal)def.Step,
                    ClipValueToMinMax = true, FormatString = FormatOf(def.Step), HorizontalAlignment = HorizontalAlignment.Stretch,
                };
                number.ValueChanged += (_, _) =>
                {
                    if (_refreshing || number.Value is null) return;
                    Set((double)number.Value);
                };
                return (number, () => number.Value is { } n ? (double)n : def.Default,
                    value => number.Value = (decimal)Math.Clamp(value, def.Min, def.Max));
            }
            case GyroLibSettingKind.Button:
            {
                var choices = def.Id == "camera.recenter_button" ? GyroLibButtons.SingleButtons : ButtonChoices(current);
                return Choices(choices, Set);
            }
            case GyroLibSettingKind.Enum:
            case GyroLibSettingKind.TriggerSide:
            case GyroLibSettingKind.ContactSide:
                return Choices(def.Choices ?? [], Set);
            default:
                throw new InvalidOperationException($"Unknown setting kind {def.Kind}.");
        }
    }

    (Control, Func<double>, Action<double>) Choices(GyroLibChoice[] choices, Action<double> set)
    {
        var list = new ComboBox { HorizontalAlignment = HorizontalAlignment.Stretch };
        foreach (var choice in choices) list.Items.Add(Tr(choice.Label));
        list.SelectionChanged += (_, _) =>
        {
            if (_refreshing || list.SelectedIndex < 0) return;
            set(choices[list.SelectedIndex].Value);
        };
        return (list,
            () => choices.Length == 0 ? 0 : choices[Math.Clamp(list.SelectedIndex, 0, choices.Length - 1)].Value,
            value => list.SelectedIndex = IndexOf(choices, value));
    }

    static GyroLibChoice[] ButtonChoices(double current)
    {
        if (current <= 32 && GyroLibButtons.SingleButtons.Any(c => Math.Abs(c.Value - current) < 1e-9))
            return GyroLibButtons.SingleButtons;
        var extra = GyroLibButtons.All.FirstOrDefault(c => Math.Abs(c.Value - current) < 1e-9);
        return extra is null ? GyroLibButtons.SingleButtons : [.. GyroLibButtons.SingleButtons, extra];
    }

    static int IndexOf(GyroLibChoice[] choices, double value)
    {
        var index = Array.FindIndex(choices, c => Math.Abs(c.Value - value) < 1e-9);
        return Math.Max(0, index);
    }

    void SyncCurrent()
    {
        _refreshing = true;
        try
        {
            foreach (var row in _rows) row.Put(_ini.Resolve(row.ViewId, row.Def.Id).Value);
        }
        finally { _refreshing = false; }
        RefreshCurrent();
    }

    void RefreshCurrent()
    {
        foreach (var row in _rows)
            row.Element.IsVisible = row.Def.VisibleWhen is null || row.Def.VisibleWhen(id => _ini.Resolve(row.ViewId, id).Value);
        foreach (var (header, rows) in _sections)
            header.IsVisible = rows.Any(r => r.Element.IsVisible);
        foreach (var row in _rows)
        {
            if (row.Shared)
            {
                row.State.IsVisible = false;
                row.Reset.IsVisible = Math.Abs(row.Get() - row.Def.Default) > 1e-9;
                continue;
            }
            var resolved = _ini.Resolve(row.ViewId, row.Def.Id);
            if (row.Child)
            {
                row.State.IsVisible = true;
                var inherited = resolved.IsInherited;
                var source = resolved.SourceViewId is { } sid ? ViewName(sid) : Tr("default");
                row.State.Text = inherited ? TrF($"Inherited from {source}") : Tr("Overridden");
                row.State.Classes.Clear();
                if (inherited) row.State.Classes.Add("Dim");
                row.State.FontWeight = inherited ? FontWeight.Normal : FontWeight.SemiBold;
                row.Reset.IsVisible = !inherited;
            }
            else
            {
                row.State.IsVisible = false;
                row.Reset.IsVisible = Math.Abs(row.Get() - DefaultOf(row.ViewId, row.Def)) > 1e-9;
            }
        }
    }

    Dictionary<string, string> ProfileChanges()
    {
        var changes = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var (prefix, state) in _triggers)
        {
            if (state.Locked) continue;
            if (!Text.Same(state.Button, state.StartButton)) changes[prefix + "ProfileButton"] = state.Button;
            if (!Text.Same(state.Mode, state.StartMode)) changes[prefix + "ProfileMode"] = state.Mode;
            if (Math.Abs(state.Threshold - state.StartThreshold) > 1e-9)
                changes[prefix + "ProfileTriggerThreshold"] = GameSettings.NumberText(state.Threshold);
        }
        return changes;
    }

    string CheckValues()
    {
        foreach (var def in GyroLibSettings.Shared)
            if (ProblemOf(def, _ini.Shared.GetValueOrDefault(def.Id, def.Default)) is { Length: > 0 } problem) return problem;
        foreach (var view in _ini.Views.Values)
            foreach (var def in GyroLibSettings.ViewSettings)
                if (view.Values.TryGetValue(def.Id, out var value) && ProblemOf(def, value) is { Length: > 0 } problem) return problem;
        return "";
    }

    static string ProblemOf(GyroLibSettingDef def, double value)
    {
        if (!double.IsFinite(value) || value < def.Min || value > def.Max)
            return TrF($"{Tr(def.Label)} must be between {def.Min} and {def.Max}.");
        if (!GyroLibSettings.IsValidValue(def, value))
            return TrF($"{Tr(def.Label)} has an invalid value.");
        return "";
    }

    string CheckTriggers()
    {
        foreach (var (_, state) in _triggers)
        {
            if (state.Button.Length > 0 && PadButtons.Index(state.Button) < 0)
                return TrF($"Profile activator: \"{state.Button}\" isn't a button name.");
            if (state.Button.Length > 0 && state.Mode.Length > 0 && !Text.Same(state.Mode, "Hold") && !Text.Same(state.Mode, "Toggle"))
                return Tr("Profile activator: mode must be Hold or Toggle.");
            if (!double.IsFinite(state.Threshold) || state.Threshold < 1 || state.Threshold > 100)
                return Tr("The trigger threshold must be between 1 and 100 percent.");
        }
        return "";
    }

    static bool IsMenuKey(string key)
    {
        if (key.Length == 0) return true;
        return key.Length is >= 2 and <= 3 && key[0] == 'F' && key[1] != '0'
            && int.TryParse(key[1..], NumberStyles.None, CultureInfo.InvariantCulture, out var n) && n is >= 1 and <= 24;
    }

    static int MenuKeyIndex(string key)
    {
        if (key.Length >= 2 && key[0] == 'F' && int.TryParse(key[1..], NumberStyles.None, CultureInfo.InvariantCulture, out var n) && n is >= 1 and <= 24)
            return n;
        return 0;
    }

    static string FormatOf(double step)
    {
        var scaled = Math.Abs(step);
        var decimals = 0;
        while (decimals < 6 && Math.Abs(scaled - Math.Round(scaled)) > 1e-9)
        {
            scaled *= 10;
            decimals++;
        }
        return decimals == 0 ? "0" : "0." + new string('0', decimals);
    }

    static double DefaultOf(uint viewId, GyroLibSettingDef def) =>
        viewId == GyroLibIni.CameraViewId && def.Id == "gyro.zoom_compensation" ? 1 : def.Default;

    static string ViewName(uint viewId) => viewId switch
    {
        GyroLibIni.CameraViewId => Tr("Camera"),
        GyroLibIni.AdsViewId => Tr("ADS"),
        GyroLibIni.AltAdsViewId => Tr("ALT_ADS"),
        GyroLibIni.OtherViewId => Tr("OTHER"),
        _ => TrF($"View {viewId}"),
    };

    static Grid SettingRow(string labelText, string helpText, Control control)
    {
        var texts = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
        texts.Children.Add(new TextBlock { Text = labelText, TextWrapping = TextWrapping.Wrap });
        if (helpText.Length > 0) texts.Children.Add(new TextBlock { Text = helpText, Classes = { "Dim" }, FontSize = 12 });
        control.VerticalAlignment = VerticalAlignment.Center;
        Grid.SetColumn(control, 1);
        return new Grid { ColumnSpacing = 12, ColumnDefinitions = new("*,200"), Children = { texts, control } };
    }
}
