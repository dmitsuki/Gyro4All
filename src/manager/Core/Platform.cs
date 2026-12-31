// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

using System.ComponentModel;
using System.Diagnostics;

namespace Gyro4AllManager.Core;

/// <summary>The differences between running on Windows and on Linux (native or under Wine/Proton).</summary>
public static class Platform
{
    public static bool IsLinux => OperatingSystem.IsLinux();
    public static bool IsWindows => OperatingSystem.IsWindows();
    public static bool NeedsLinuxLaunchOptions => IsLinux || Wine.Running;

    public static string UserHome() => Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);

    public static string XdgDataHome()
    {
        var value = Environment.GetEnvironmentVariable("XDG_DATA_HOME");
        return !string.IsNullOrEmpty(value) && Path.IsPathFullyQualified(value)
            ? value : Path.Combine(UserHome(), ".local", "share");
    }

    public static string XdgConfigHome()
    {
        var value = Environment.GetEnvironmentVariable("XDG_CONFIG_HOME");
        return !string.IsNullOrEmpty(value) && Path.IsPathFullyQualified(value)
            ? value : Path.Combine(UserHome(), ".config");
    }

    public static string SystemPosixLocale()
    {
        string[] names = ["LC_ALL", "LC_MESSAGES", "LANG"];
        foreach (var name in names)
        {
            var value = Environment.GetEnvironmentVariable(name);
            if (!string.IsNullOrEmpty(value) && value != "C" && value != "POSIX") return value;
        }
        return "";
    }

    public static string FromPosixLocale(string? locale)
    {
        if (string.IsNullOrEmpty(locale)) return "en";
        var code = locale.Trim();
        int cut = code.IndexOfAny(['.', '@']);
        if (cut >= 0) code = code[..cut];
        if (code.Length == 0) return "en";
        code = code.Replace('-', '_');
        if (code.StartsWith("zh_CN", StringComparison.OrdinalIgnoreCase)
            || code.StartsWith("zh_SG", StringComparison.OrdinalIgnoreCase)
            || code.StartsWith("zh_Hans", StringComparison.OrdinalIgnoreCase)) return "zh-CN";
        if (code.StartsWith("fr", StringComparison.OrdinalIgnoreCase)) return "fr";
        if (code.StartsWith("de", StringComparison.OrdinalIgnoreCase)) return "de";
        if (code.StartsWith("es", StringComparison.OrdinalIgnoreCase)) return "es";
        if (code.StartsWith("it", StringComparison.OrdinalIgnoreCase)) return "it";
        if (code.StartsWith("pt", StringComparison.OrdinalIgnoreCase)) return "pt";
        if (code.StartsWith("ru", StringComparison.OrdinalIgnoreCase)) return "ru";
        return "en";
    }

    public static bool Open(string target, string? workingDir = null)
    {
        try
        {
            ProcessStartInfo psi;
            if (IsWindows)
            {
                psi = new ProcessStartInfo(target) { UseShellExecute = true, WorkingDirectory = workingDir ?? "" };
            }
            else
            {
                psi = new ProcessStartInfo("xdg-open") { UseShellExecute = false, WorkingDirectory = workingDir ?? "" };
                psi.ArgumentList.Add(target);
            }
            using var process = Process.Start(psi);
            return process is not null;
        }
        catch (Exception e) when (e is Win32Exception or FileNotFoundException or IOException)
        {
            Log.Write($"open {target}: {e.Message}");
            return false;
        }
    }

    public static bool ShowInFileManager(string filePath)
    {
        if (IsWindows) return ShowInExplorer(filePath);
        if (IsLinux && ShowWithFileManagerDBus(filePath)) return true;
        var dir = Path.GetDirectoryName(filePath);
        return Open(dir is { Length: > 0 } ? dir : filePath);
    }

    static bool ShowInExplorer(string filePath)
    {
        try
        {
            var psi = new ProcessStartInfo("explorer.exe")
            {
                UseShellExecute = true,
                Arguments = $"/select,\"{filePath}\"",
            };
            using var process = Process.Start(psi);
            return process is not null;
        }
        catch (Exception e) when (e is Win32Exception or FileNotFoundException or IOException)
        {
            Log.Write($"show {filePath}: {e.Message}");
            return false;
        }
    }

    static bool ShowWithFileManagerDBus(string filePath)
    {
        try
        {
            var uri = new Uri(Path.GetFullPath(filePath)).AbsoluteUri;
            var escaped = uri.Replace("\\", "\\\\").Replace("'", "\\'");
            var psi = new ProcessStartInfo("gdbus")
            {
                UseShellExecute = false,
                CreateNoWindow = true,
            };
            psi.ArgumentList.Add("call");
            psi.ArgumentList.Add("--session");
            psi.ArgumentList.Add("--dest");
            psi.ArgumentList.Add("org.freedesktop.FileManager1");
            psi.ArgumentList.Add("--object-path");
            psi.ArgumentList.Add("/org/freedesktop/FileManager1");
            psi.ArgumentList.Add("--method");
            psi.ArgumentList.Add("org.freedesktop.FileManager1.ShowItems");
            psi.ArgumentList.Add($"['{escaped}']");
            psi.ArgumentList.Add("");
            using var process = Process.Start(psi);
            if (process is null) return false;
            if (!process.WaitForExit(1500)) return true;
            return process.ExitCode == 0;
        }
        catch (Exception e) when (e is Win32Exception or FileNotFoundException or IOException or InvalidOperationException or UriFormatException)
        {
            return false;
        }
    }

    public static string? FindFileIgnoreCase(string dir, string fileName)
    {
        var exact = Path.Combine(dir, fileName);
        if (File.Exists(exact)) return exact;
        if (!IsLinux || !Directory.Exists(dir)) return null;
        try
        {
            foreach (var file in Directory.EnumerateFiles(dir))
                if (string.Equals(Path.GetFileName(file), fileName, StringComparison.OrdinalIgnoreCase)) return file;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            Log.Write($"find {fileName} in {dir}: {e.Message}");
        }
        return null;
    }

    public static string NormalizeSeparators(string path) =>
        path.Replace('\\', Path.DirectorySeparatorChar).Replace('/', Path.DirectorySeparatorChar);
}
