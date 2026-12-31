// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

using System.Diagnostics;
using System.Text;
using System.Text.Json;
using Microsoft.Win32;

namespace Gyro4AllManager.Core;

/// <summary>How far a scan is: the game being read, and its place among those found.</summary>
public sealed record ScanStep(string Name, int Number, int Total);

/// <summary>Finds the installed games: the stores' own records, then the user's folders and exes.</summary>
public sealed class Scanner(Catalog catalog, ManagerSettings settings)
{
    // Valve's online games (CS2, Dota 2, TF2, Deadlock): VAC leaves no file to find.
    static readonly HashSet<string> VacApps = ["730", "570", "440", "1422450"];
    // Steam apps that aren't games: redistributables, SteamVR, Steam Linux Runtime, and common tools.
    static readonly HashSet<string> ToolApps = ["228980", "250820", "1070560", "1391110", "1628350", "993090", "908520", "431960", "1173510"];

    readonly List<Game> _found = [];  // what the stores and the user's folders list, not read yet
    readonly List<Game> _games = [];

    /// <summary>`read` gets each game once it is complete: the scan neither changes it nor takes it back later.</summary>
    public List<Game> Scan(IProgress<ScanStep>? progress = null, Action<Game>? read = null)
    {
        var started = Stopwatch.GetTimestamp();
        _found.Clear();
        _games.Clear();
        var delivered = 0;
        // One store's broken or unreadable record must not hide the other stores' games.
        Action[] stores = OperatingSystem.IsWindows() ? [Steam, Epic, Gog, Xbox, RegistryStores, UserFolders]
            : OperatingSystem.IsLinux() ? [Steam, Heroic, Lutris, Bottles, UserFolders]
            : [Steam, UserFolders];
        foreach (Action store in stores) Try(store.Method.Name, store);
        var (slowest, slowestTime) = ("", TimeSpan.Zero);
        // Several at a time: reading the folders is mostly waiting for the disk. One that may be another record of a game before it waits
        // for its turn: that game decides whether it is read at all.
        var slots = new SemaphoreSlim(4);
        var ahead = _found.Select((game, i) => _found.Take(i).Any(g => SameGame(g, game)) ? null : ReadAsync(game, slots)).ToList();
        for (var i = 0; i < _found.Count; ++i)
        {
            var game = _found[i];
            progress?.Report(new(game.Name, i + 1, _found.Count));
            Try(game.Name, () =>
            {
                if (_games.Any(g => SameGame(g, game))) return;
                var (isGame, time) = (ahead[i] ?? ReadAsync(game, slots)).GetAwaiter().GetResult();
                if (isGame) _games.Add(game);
                if (time > slowestTime) (slowest, slowestTime) = (game.Name, time);
            });
            Deliver();
        }
        Try(nameof(UserExes), UserExes);
        Deliver();
        Log.Write($"scan: {_games.Count} games in {Stopwatch.GetElapsedTime(started).TotalMilliseconds:0} ms" +
                  (slowest.Length > 0 ? $", the slowest {slowest} in {slowestTime.TotalMilliseconds:0} ms" : ""));
        return [.. _games.OrderBy(g => g.Name, ByName)];

        void Deliver() { for (; delivered < _games.Count; ++delivered) read?.Invoke(_games[delivered]); }
    }

    /// <summary>The order of the list.</summary>
    public static readonly StringComparer ByName = StringComparer.CurrentCultureIgnoreCase;

    static void Try(string what, Action action)
    {
        try { action(); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException or System.Security.SecurityException or ArgumentException or InvalidOperationException)
        {
            Log.Write($"scan: {what}: {e.Message}");
        }
    }

    /// <summary>Reads each of a store's records: one that is damaged, or that the store is writing now, doesn't hide the others.</summary>
    public static void EachRecord(string dir, string pattern, Action<string> read)
    {
        foreach (var file in Directory.EnumerateFiles(dir, pattern)) Try(Path.GetFileName(file), () => read(file));
    }

    void Add(string name, string store, string dir, string launch = "", string id = "")
    {
        if (string.IsNullOrWhiteSpace(name) || string.IsNullOrWhiteSpace(dir) || !Directory.Exists(dir)) return;
        dir = Text.FullDir(dir);
        _found.Add(new Game { Name = name.Trim().TrimEnd('™', '®').Trim(), Store = store, InstallDir = dir, Launch = launch, StoreId = id, OnlineOnly = store == "Steam" && VacApps.Contains(id) });
    }

    async Task<(bool IsGame, TimeSpan Time)> ReadAsync(Game game, SemaphoreSlim slots)
    {
        await slots.WaitAsync().ConfigureAwait(false);
        try
        {
            var began = Stopwatch.GetTimestamp();
            var isGame = await Task.Run(() => Describe(game, catalog, settings)).ConfigureAwait(false);
            return (isGame, Stopwatch.GetElapsedTime(began));
        }
        finally { slots.Release(); }
    }

    /// <summary>
    /// One game, two records: a Steam game that its publisher's launcher lists too, maybe by a folder inside (GTA IV), or whose library
    /// has two paths (on Linux ~/.steam/steam is a link to ~/.local/share/Steam).
    /// </summary>
    public static bool SameGame(Game a, Game b)
    {
        if (a.SteamAppId.Length > 0 && a.SteamAppId == b.SteamAppId) return true;
        // Both are whole paths already (Add).
        var (outer, inner) = a.InstallDir.Length <= b.InstallDir.Length ? (a.InstallDir, b.InstallDir) : (b.InstallDir, a.InstallDir);
        return inner.StartsWith(outer, StringComparison.OrdinalIgnoreCase) && (inner.Length == outer.Length || inner[outer.Length] is '\\' or '/');
    }

    /// <summary>Finds the game's exe and folder and reads what is installed there. False when the folder holds no game.</summary>
    public static bool Describe(Game game, Catalog catalog, ManagerSettings settings)
    {
        var row = catalog.FindByName(game.Name);
        var found = ExeFinder.Find(game.InstallDir, game.Name, row, catalog);
        game.AntiCheat = found.AntiCheat;
        var chosen = settings.ChosenExes.GetValueOrDefault(game.InstallDir, "");
        game.FolderChosenByUser = File.Exists(chosen);
        var exe = game.FolderChosenByUser ? chosen : found.Exes.FirstOrDefault();
        if (exe is null) return false;
        game.OtherExes = [.. found.Exes.Where(e => !Text.Same(e, exe)).Take(8)];
        UseExe(game, exe, row, catalog);
        return true;
    }

    static void UseExe(Game game, string exe, TestedGame? row, Catalog catalog)
    {
        game.Exe = exe;
        game.X86 = ExeFinder.IsX86(exe);
        game.Engine = ExeFinder.EngineOf(exe);
        game.Tested = row ?? catalog.FindByExe(exe);
        game.HasProfile = catalog.Profiles.Contains(game.ExeStem);
        game.Rule = catalog.RuleFor(exe, exe.Replace('\\', '/').Contains("/steamapps/", StringComparison.OrdinalIgnoreCase) ? "Steam" : game.Store);
        var dir = Path.GetDirectoryName(exe)!;
        var ruled = game.Rule is { Folder.Length: > 0 } rule ? Path.Combine(dir, rule.Folder) : dir;
        game.TargetDir = !game.FolderChosenByUser && Directory.Exists(ruled) ? ruled : dir;
        Installer.Refresh(game);
    }

    void Steam()
    {
        if (SteamDir() is not { } steam) return;
        var file = Path.Combine(steam, "steamapps", "libraryfolders.vdf");
        var libraries = (File.Exists(file) ? VdfValues(File.ReadAllText(file), "path") : []).Append(steam);
        var paths = Platform.IsLinux ? libraries : libraries.Select(Wine.WindowsPath);
        foreach (var library in paths.Select(Text.FullDir).Distinct(StringComparer.OrdinalIgnoreCase))
        {
            var apps = Path.Combine(library, "steamapps");
            if (!Directory.Exists(apps)) continue;
            EachRecord(apps, "appmanifest_*.acf", manifest =>
            {
                var text = File.ReadAllText(manifest);
                string Value(string key) => VdfValues(text, key).FirstOrDefault() ?? "";
                var (name, id) = (Value("name"), Value("appid"));
                if (Value("installdir").Length == 0 || ToolApps.Contains(id) || name.StartsWith("Proton ") || name.StartsWith("Steam Linux")) return;
                Add(name, "Steam", Path.Combine(apps, "common", Value("installdir")), id.Length > 0 ? "steam://rungameid/" + id : "", id);
            });
        }
    }

    /// <summary>Under Wine, the registry's Steam is the prefix's stand-in, without the user's pictures: the Linux one goes first.</summary>
    public static string? SteamDir()
    {
        if (Wine.SteamDirs().FirstOrDefault(d => File.Exists(Path.Combine(d, "steamapps", "libraryfolders.vdf"))) is { } linux)
            return Text.FullDir(linux);
        if (OperatingSystem.IsWindows()
            && Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam", "SteamPath", null) is string { Length: > 0 } dir
            && Directory.Exists(dir))
            return Text.FullDir(dir);
        return null;
    }

    void Heroic()
    {
        if (!OperatingSystem.IsLinux()) return;
        string[] dirs =
        [
            Path.Combine(Platform.XdgConfigHome(), "heroic"),
            Path.Combine(Platform.UserHome(), ".var", "app", "com.heroicgameslauncher.hgl", "config", "heroic"),
        ];
        foreach (var heroic in dirs.Where(Directory.Exists).Select(Text.FullDir).Distinct(StringComparer.Ordinal))
        {
            var titles = HeroicTitles(heroic);
            Try("Heroic legendary", () => ReadHeroicInstalled(Path.Combine(heroic, "legendaryConfig", "legendary", "installed.json"), "legendary", titles));
            Try("Heroic gog", () => ReadHeroicInstalled(Path.Combine(heroic, "gog_store", "installed.json"), "gog", titles));
            Try("Heroic nile", () => ReadHeroicInstalled(Path.Combine(heroic, "nile_config", "nile", "installed.json"), "nile", titles));
            Try("Heroic sideload", () => ReadHeroicInstalled(Path.Combine(heroic, "sideload_apps", "library.json"), "sideload", titles));
        }
    }

    static Dictionary<string, string> HeroicTitles(string heroic)
    {
        var titles = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var cache = Path.Combine(heroic, "store_cache");
        if (!Directory.Exists(cache)) return titles;
        try
        {
            foreach (var file in Directory.EnumerateFiles(cache, "*_library.json"))
                Try($"Heroic {Path.GetFileName(file)}", () =>
                {
                    using var json = JsonDocument.Parse(File.ReadAllText(file));
                    if (json.RootElement.ValueKind != JsonValueKind.Object) return;
                    foreach (var property in json.RootElement.EnumerateObject())
                    {
                        if (property.Value.ValueKind != JsonValueKind.Array) continue;
                        foreach (var game in property.Value.EnumerateArray())
                        {
                            var id = JsonText(game, "app_name", "appName", "id");
                            var title = JsonText(game, "title", "name");
                            if (id.Length > 0 && title.Length > 0) titles.TryAdd(id, title);
                        }
                    }
                });
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            Log.Write($"heroic store cache: {e.Message}");
        }
        return titles;
    }

    static string JsonText(JsonElement element, params string[] names)
    {
        if (element.ValueKind != JsonValueKind.Object) return "";
        foreach (var property in element.EnumerateObject())
        {
            if (property.Value.ValueKind != JsonValueKind.String) continue;
            if (!names.Any(n => string.Equals(n, property.Name, StringComparison.OrdinalIgnoreCase))) continue;
            var value = property.Value.GetString();
            if (!string.IsNullOrEmpty(value)) return value;
        }
        return "";
    }

    static List<(string Key, JsonElement Entry)> JsonEntries(JsonElement root)
    {
        var entries = new List<(string, JsonElement)>();
        if (root.ValueKind == JsonValueKind.Array)
        {
            foreach (var entry in root.EnumerateArray()) entries.Add(("", entry));
            return entries;
        }
        if (root.ValueKind != JsonValueKind.Object) return entries;
        foreach (var property in root.EnumerateObject())
            if (property.Value.ValueKind == JsonValueKind.Array)
            {
                foreach (var entry in property.Value.EnumerateArray()) entries.Add(("", entry));
                return entries;
            }
        foreach (var property in root.EnumerateObject())
            if (property.Value.ValueKind == JsonValueKind.Object) entries.Add((property.Name, property.Value));
        return entries;
    }

    void ReadHeroicInstalled(string file, string runner, Dictionary<string, string> titles)
    {
        if (!File.Exists(file)) return;
        using var json = JsonDocument.Parse(File.ReadAllText(file));
        foreach (var (key, entry) in JsonEntries(json.RootElement))
        {
            if (entry.ValueKind != JsonValueKind.Object) continue;
            var appName = JsonText(entry, "app_name", "appName", "id");
            if (appName.Length == 0) appName = key;
            if (appName.Length == 0) continue;
            var install = entry.TryGetProperty("install", out var nested) && nested.ValueKind == JsonValueKind.Object ? nested : entry;
            var dir = JsonText(install, "install_path", "installPath", "path");
            if (dir.Length == 0) dir = JsonText(entry, "install_path", "installPath", "path");
            if (dir.Length == 0) continue;
            var title = JsonText(entry, "title", "name");
            if (title.Length == 0) title = JsonText(install, "title", "name");
            if (title.Length == 0) title = titles.GetValueOrDefault(appName, "");
            if (title.Length == 0) title = appName;
            Add(title, "Heroic", dir, $"heroic://launch/{runner}/{appName}", appName);
        }
    }

    void Lutris()
    {
        if (!OperatingSystem.IsLinux()) return;
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        string[] dataDirs =
        [
            Path.Combine(Platform.XdgDataHome(), "lutris"),
            Path.Combine(Platform.UserHome(), ".var", "app", "net.lutris.Lutris", "data", "lutris"),
        ];
        foreach (var data in dataDirs.Distinct(StringComparer.Ordinal))
        {
            var db = Path.Combine(data, "pga.db");
            if (!File.Exists(db)) continue;
            try
            {
                const string sql = "SELECT name, slug, runner, directory FROM games WHERE installed = 1 AND runner IN ('wine', 'proton')";
                foreach (var row in Pictures.Sqlite.Rows(db, sql, 4))
                {
                    var (name, slug, dir) = (row[0], row[1], row[3]);
                    if (slug.Length == 0) slug = Path.GetFileNameWithoutExtension(Text.FullDir(dir));
                    if (slug.Length > 0 && name.Trim().Length > 0 && Directory.Exists(dir)) seen.Add(slug);
                    Add(name, "Lutris", dir, slug.Length > 0 ? $"lutris:rungame/{slug}" : "", slug);
                }
            }
            catch (Exception e)
            {
                Log.Write($"lutris database: {e.Message}");
            }
        }
        string[] configDirs =
        [
            Path.Combine(Platform.XdgConfigHome(), "lutris", "games"),
            Path.Combine(Platform.UserHome(), ".var", "app", "net.lutris.Lutris", "config", "lutris", "games"),
        ];
        foreach (var dir in configDirs.Distinct(StringComparer.Ordinal))
        {
            if (!Directory.Exists(dir)) continue;
            try { EachRecord(dir, "*.yml", file => ReadLutrisYml(file, seen)); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                Log.Write($"lutris configs: {e.Message}");
            }
        }
    }

    void ReadLutrisYml(string file, HashSet<string> seen)
    {
        var values = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (var raw in File.ReadLines(file))
        {
            var line = raw.Trim();
            if (line.Length == 0 || line[0] is '#' or '-') continue;
            var at = line.IndexOf(':');
            if (at <= 0) continue;
            var key = line[..at].Trim();
            if (key.ToLowerInvariant() is not ("name" or "slug" or "runner" or "directory" or "exe")) continue;
            var value = line[(at + 1)..].Trim();
            if (value.Length >= 2 && value[0] == value[^1] && value[0] is '\'' or '"') value = value[1..^1];
            values.TryAdd(key, value);
        }
        var runner = values.GetValueOrDefault("runner", "");
        if (runner.Length > 0 && runner.ToLowerInvariant() is not ("wine" or "proton")) return;
        var slug = values.GetValueOrDefault("slug", "");
        if (slug.Length == 0) slug = Path.GetFileNameWithoutExtension(file);
        if (slug.Length == 0 || seen.Contains(slug)) return;
        var dir = values.GetValueOrDefault("directory", "");
        if (dir.Length == 0 && values.GetValueOrDefault("exe", "") is { Length: > 0 } exe)
            dir = Path.GetDirectoryName(exe.Replace('\\', '/')) ?? "";
        if (dir.Length == 0 || !Directory.Exists(dir)) return;
        var name = values.GetValueOrDefault("name", "");
        if (name.Trim().Length == 0) name = slug;
        seen.Add(slug);
        Add(name, "Lutris", dir, $"lutris:rungame/{slug}", slug);
    }

    void Bottles()
    {
        if (!OperatingSystem.IsLinux()) return;
        string[] roots =
        [
            Path.Combine(Platform.XdgDataHome(), "bottles", "bottles"),
            Path.Combine(Platform.UserHome(), ".var", "app", "com.usebottles.bottles", "data", "bottles", "bottles"),
        ];
        foreach (var root in roots.Distinct(StringComparer.Ordinal))
        {
            if (!Directory.Exists(root)) continue;
            try
            {
                foreach (var bottle in Directory.EnumerateDirectories(root))
                {
                    var yml = Path.Combine(bottle, "bottle.yml");
                    if (!File.Exists(yml)) continue;
                    Try($"Bottles {Path.GetFileName(bottle)}", () => ReadBottle(yml, bottle));
                }
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                Log.Write($"bottles: {e.Message}");
            }
        }
    }

    void ReadBottle(string yml, string bottle)
    {
        foreach (var (name, path) in BottlePrograms(File.ReadLines(yml)))
        {
            var exe = ResolveBottlePath(bottle, path);
            if (!exe.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)) continue;
            var dir = Path.GetDirectoryName(exe);
            if (string.IsNullOrEmpty(dir)) continue;
            Add(name.Length > 0 ? name : Path.GetFileNameWithoutExtension(exe), "Bottles", dir);
        }
    }

    static string ResolveBottlePath(string bottle, string path)
    {
        var value = path.Trim();
        if (value.Length == 0) return "";
        var normalized = value.Replace('\\', '/');
        if (normalized.Length >= 2 && char.IsLetter(normalized[0]) && normalized[1] == ':')
        {
            if (char.ToLowerInvariant(normalized[0]) != 'c') return "";
            return Path.Combine(bottle, "drive_c", normalized[2..].TrimStart('/'));
        }
        return Path.IsPathRooted(normalized) ? normalized : Path.Combine(bottle, "drive_c", normalized);
    }

    static List<(string Name, string Path)> BottlePrograms(IEnumerable<string> lines)
    {
        var programs = new List<(string, string)>();
        var (inBlock, baseIndent, entryIndent, name, path) = (false, 0, -1, "", "");
        foreach (var raw in lines)
        {
            var line = raw.TrimEnd();
            var trimmed = line.TrimStart();
            if (trimmed.Length == 0 || trimmed.StartsWith('#')) continue;
            var indent = line.Length - trimmed.Length;
            if (!inBlock)
            {
                if (!trimmed.StartsWith("External_Programs:", StringComparison.Ordinal)) continue;
                (inBlock, baseIndent, entryIndent) = (true, indent, -1);
                continue;
            }
            if (indent <= baseIndent)
            {
                Flush();
                inBlock = false;
                continue;
            }
            if (entryIndent < 0) entryIndent = indent;
            if (indent <= entryIndent)
            {
                Flush();
                entryIndent = indent;
                if (trimmed.StartsWith("- ", StringComparison.Ordinal)) ParseField(trimmed[2..]);
                continue;
            }
            ParseField(trimmed);
        }
        Flush();
        return programs;

        void ParseField(string text)
        {
            var at = text.IndexOf(':');
            if (at <= 0) return;
            var key = text[..at].Trim().ToLowerInvariant();
            var value = text[(at + 1)..].Trim();
            if (value.Length >= 2 && value[0] == value[^1] && value[0] is '\'' or '"') value = value[1..^1];
            if (key == "name") name = value;
            else if (key == "path") path = value;
        }

        void Flush()
        {
            if (name.Length > 0 || path.Length > 0) programs.Add((name, path));
            (name, path) = ("", "");
        }
    }

    void Epic()
    {
        if (!OperatingSystem.IsWindows()) return;
        // The launcher rewritten in 2026 writes no .item for what it installs, only its entry in Windows' list of apps. The games of the
        // former one keep their .item.
        EachKey(@"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall", (name, key) =>
        {
            var id = Value(key, "EpicAppId");  // namespace:item:AppName
            if (name.StartsWith("EpicGames-") && id.Length > 0 && !IsEpicTool(id.Split(':')[^1], [])) Add(Value(key, "DisplayName"), "Epic", Value(key, "InstallLocation"), EpicLink(id), id.Split(':')[^1]);
        }, RegistryHive.CurrentUser);
        var manifests = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "Epic", "EpicGamesLauncher", "Data", "Manifests");
        if (!Directory.Exists(manifests)) return;
        EachRecord(manifests, "*.item", file =>
        {
            using var item = JsonDocument.Parse(File.ReadAllText(file));
            string Value(string key) => item.RootElement.TryGetProperty(key, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString()! : "";
            var app = Value("AppName");
            var categories = item.RootElement.TryGetProperty("AppCategories", out var list) && list.ValueKind == JsonValueKind.Array
                ? list.EnumerateArray().Where(c => c.ValueKind == JsonValueKind.String).Select(c => c.GetString()!) : [];
            if (IsEpicTool(app, categories)) return;
            Add(Value("DisplayName"), "Epic", Value("InstallLocation"), app.Length > 0 ? EpicLink(app) : "", app);
        });

        static string EpicLink(string id) => $"com.epicgames.launcher://apps/{Uri.EscapeDataString(id)}?action=launch&silent=true";
    }

    /// <summary>Unreal Engine and its plugins, installed by the same launcher: not games, and very large to look through.</summary>
    public static bool IsEpicTool(string app, IEnumerable<string> categories) =>
        app.StartsWith("UE_", StringComparison.OrdinalIgnoreCase) || categories.Any(c => c.Split('/')[0].ToLowerInvariant() is "engines" or "plugins");

    void Gog()
    {
        if (!OperatingSystem.IsWindows()) return;
        EachKey(@"SOFTWARE\GOG.com\Games", (id, key) =>
        {
            if (Value(key, "dependsOn").Length == 0) Add(Value(key, "gameName"), "GOG", Value(key, "path"), id: id);  // dependsOn: a DLC
        });
    }

    // Not tested against every launcher version: a missing key only means the game has to come from a folder of the user's.
    void RegistryStores()
    {
        if (!OperatingSystem.IsWindows()) return;
        EachKey(@"SOFTWARE\EA Games", (name, key) => Add(name, "EA", Value(key, "Install Dir")));
        EachKey(@"SOFTWARE\Ubisoft\Launcher\Installs", (id, key) =>
        {
            var dir = Value(key, "InstallDir").Replace('/', '\\');
            if (dir.Length > 0) Add(Path.GetFileName(Text.FullDir(dir)), "Ubisoft", dir, $"uplay://launch/{id}/0");
        });
        EachKey(@"SOFTWARE\Rockstar Games", (name, key) =>
        {
            if (name is not ("Launcher" or "Rockstar Games Social Club")) Add(name, "Rockstar", Value(key, "InstallFolder"));
        });
    }

    // The Xbox app marks each drive it installs to with a .GamingRoot file: "RGBX", a count, then the folder in UTF-16.
    void Xbox()
    {
        if (!OperatingSystem.IsWindows()) return;
        foreach (var drive in DriveInfo.GetDrives().Where(d => d.DriveType == DriveType.Fixed && d.IsReady))
        {
            var marker = Path.Combine(drive.Name, ".GamingRoot");
            if (!File.Exists(marker) || GamingRoot(File.ReadAllBytes(marker)) is not { } folder) continue;
            var root = Path.Combine(drive.Name, folder);
            if (!Directory.Exists(root)) continue;
            foreach (var dir in Directory.EnumerateDirectories(root))
                if (Directory.Exists(Path.Combine(dir, "Content"))) Add(Path.GetFileName(dir), "Xbox", dir);
        }
    }

    public static string? GamingRoot(byte[] marker)
    {
        if (marker.Length <= 8 || Encoding.ASCII.GetString(marker, 0, 4) != "RGBX") return null;
        var folder = Encoding.Unicode.GetString(marker, 8, (marker.Length - 8) & ~1).Split('\0')[0];
        return folder.Length > 0 ? folder : null;
    }

    void UserFolders()
    {
        foreach (var folder in settings.ScanFolders.Where(Directory.Exists).Select(Text.FullDir))
        {
            // The folder is a game itself when it has an exe; else each folder in it is one.
            if (Directory.EnumerateFiles(folder, "*.exe").Any()) { Add(Path.GetFileName(folder), "Folder", folder); continue; }
            foreach (var dir in Directory.EnumerateDirectories(folder))
            {
                // A library one of the stores already listed (D:\Games\SteamLibrary).
                if (Directory.Exists(Path.Combine(dir, "steamapps"))) continue;
                Add(Path.GetFileName(dir), "Folder", dir);
            }
        }
    }

    void UserExes()
    {
        foreach (var added in settings.AddedExes.Where(File.Exists))
        {
            if (_games.Any(g => Text.IsInside(added, g.InstallDir))) continue;
            var dir = Path.GetDirectoryName(added)!;
            var chosen = settings.ChosenExes.GetValueOrDefault(dir, "");
            var isChosen = File.Exists(chosen);
            var exe = isChosen ? chosen : added;
            var game = new Game { Name = Path.GetFileNameWithoutExtension(exe), Store = "Added", InstallDir = dir, FolderChosenByUser = isChosen };
            game.AntiCheat = ExeFinder.AntiCheatAbove(exe);
            UseExe(game, exe, catalog.FindByExe(exe), catalog);
            _games.Add(game);
        }
    }

    static void EachKey(string path, Action<string, RegistryKey> visit, RegistryHive? hive = null)
    {
        if (!OperatingSystem.IsWindows()) return;
        using var hiveKey = RegistryKey.OpenBaseKey(hive ?? RegistryHive.LocalMachine, RegistryView.Registry32);
        using var root = hiveKey.OpenSubKey(path);
        foreach (var name in root?.GetSubKeyNames() ?? [])
        {
            using var key = root!.OpenSubKey(name);
            if (key is not null) visit(name, key);
        }
    }

    static string Value(RegistryKey key, string name)
    {
        if (!OperatingSystem.IsWindows()) return "";
        return key.GetValue(name) as string ?? "";
    }

    /// <summary>The values of a key in Steam's "key" "value" files; a key that opens a block has none.</summary>
    public static List<string> VdfValues(string text, string key)
    {
        var values = new List<string>();
        string? previous = null;
        for (var i = 0; i < text.Length; ++i)
        {
            if (text[i] is '{' or '}') previous = null;
            if (text[i] != '"') continue;
            var token = new StringBuilder();
            for (++i; i < text.Length && text[i] != '"'; ++i)
            {
                if (text[i] == '\\' && i + 1 < text.Length) ++i;
                token.Append(text[i]);
            }
            if (previous is null) { previous = token.ToString(); continue; }
            if (Text.Same(previous, key)) values.Add(token.ToString());
            previous = null;
        }
        return values;
    }

    /// <summary>Steam's own copies of a game's pictures, already on this PC: (cover, banner), "" when missing.</summary>
    public static (string Cover, string Hero) SteamPictures(string steamDir, string appId)
    {
        var cache = Path.Combine(steamDir, "appcache", "librarycache", appId);
        if (appId.Length == 0 || !Directory.Exists(cache)) return ("", "");
        string First(params string[] names) => names.SelectMany(n => Directory.EnumerateFiles(cache, n, SearchOption.AllDirectories)).FirstOrDefault() ?? "";
        return (First("library_600x900.jpg", "library_capsule.jpg"), First("library_hero.jpg", "library_header.jpg", "header.jpg"));
    }

    /// <summary>Lutris's own copies of a game's pictures: (cover from coverart, banner from banners), "" when missing.</summary>
    public static (string Cover, string Hero) LutrisPictures(string lutrisDataDir, string slug)
    {
        if (slug.Length == 0) return ("", "");
        string Find(string folder)
        {
            foreach (var extension in (string[])[".jpg", ".png"])
            {
                var file = Path.Combine(lutrisDataDir, folder, slug + extension);
                if (File.Exists(file)) return file;
            }
            return "";
        }
        return (Find("coverart"), Find("banners"));
    }
}
