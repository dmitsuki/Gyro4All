// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

using System.Security.Cryptography;
using System.Text.Json;

namespace Gyro4AllManager.Core;

public enum LayerStatus { Unavailable, NotInstalled, Outdated, Installed }

/// <summary>
/// The Linux Vulkan implicit overlay layer: its manifest under XDG_DATA_HOME/vulkan/implicit_layer.d and its libraries
/// under XDG_DATA_HOME/Gyro4All. Every method takes an optional data home so tests never touch the real one.
/// </summary>
public static class LinuxOverlay
{
    public const string LayerName = "VK_LAYER_GYRO4ALL_overlay";
    public const string ManifestName = "Gyro4All_overlay.json";
    public const string Manifest32Name = "Gyro4All_overlay_32.json";
    public const string Lib64Name = "libgyro4all_vk_layer.so";
    public const string Lib32Name = "libgyro4all_vk_layer_32.so";

    const UnixFileMode ExecutableMode = UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute
        | UnixFileMode.GroupRead | UnixFileMode.GroupExecute
        | UnixFileMode.OtherRead | UnixFileMode.OtherExecute;

    static readonly JsonSerializerOptions JsonOptions = new() { WriteIndented = true };

    static string Home(string? dataHome) => dataHome ?? Platform.XdgDataHome();

    public static string LibDir(string? dataHome = null) => Path.Combine(Home(dataHome), "Gyro4All");

    public static string ManifestDir(string? dataHome = null) =>
        Path.Combine(Home(dataHome), "vulkan", "implicit_layer.d");

    public static string ManifestPath(string? dataHome = null) =>
        Path.Combine(ManifestDir(dataHome), ManifestName);

    public static string Manifest32Path(string? dataHome = null) =>
        Path.Combine(ManifestDir(dataHome), Manifest32Name);

    public static string Lib64Path(string? dataHome = null) =>
        Path.Combine(LibDir(dataHome), Lib64Name);

    public static string Lib32Path(string? dataHome = null) =>
        Path.Combine(LibDir(dataHome), Lib32Name);

    static string Payload64Path(string payloadRoot) => Path.Combine(payloadRoot, "linux", Lib64Name);

    static string Payload32Path(string payloadRoot) => Path.Combine(payloadRoot, "linux", Lib32Name);

    public static LayerStatus Check(string payloadRoot, string? dataHome = null)
    {
        var payload64 = Payload64Path(payloadRoot);
        if (!File.Exists(payload64)) return LayerStatus.Unavailable;

        var manifest = ManifestPath(dataHome);
        var lib64 = Lib64Path(dataHome);
        if (!File.Exists(manifest) || !File.Exists(lib64)) return LayerStatus.NotInstalled;

        if (!SameHash(payload64, lib64)) return LayerStatus.Outdated;

        var payload32 = Payload32Path(payloadRoot);
        if (File.Exists(payload32))
        {
            var lib32 = Lib32Path(dataHome);
            if (!File.Exists(lib32) || !SameHash(payload32, lib32)) return LayerStatus.Outdated;
        }

        if (!ManifestMatches(manifest, Path.GetFullPath(lib64))) return LayerStatus.Outdated;
        return LayerStatus.Installed;
    }

    public static string BuildManifestJson(string libraryPath, string apiVersion = "1.3.0")
    {
        var manifest = new
        {
            file_format_version = "1.0.0",
            layer = new
            {
                name = LayerName,
                type = "GLOBAL",
                library_path = libraryPath,
                api_version = apiVersion,
                implementation_version = "1",
                description = "Gyro4All in-game settings overlay",
                disable_environment = new Dictionary<string, string> { ["DISABLE_GYRO4ALL_OVERLAY"] = "1" },
            },
        };
        return JsonSerializer.Serialize(manifest, JsonOptions);
    }

    public static void Install(string payloadRoot, string? dataHome = null)
    {
        var payload64 = Payload64Path(payloadRoot);
        if (!File.Exists(payload64))
            throw new FileNotFoundException("Gyro4All Vulkan overlay layer not found in payload.", payload64);

        var manifestDir = ManifestDir(dataHome);
        Directory.CreateDirectory(LibDir(dataHome));
        Directory.CreateDirectory(manifestDir);

        var lib64 = Lib64Path(dataHome);
        CopyExecutableAtomic(payload64, lib64);
        WriteManifest(ManifestPath(dataHome), Path.GetFullPath(lib64));

        var payload32 = Payload32Path(payloadRoot);
        if (File.Exists(payload32))
        {
            var lib32 = Lib32Path(dataHome);
            CopyExecutableAtomic(payload32, lib32);
            WriteManifest(Manifest32Path(dataHome), Path.GetFullPath(lib32));
        }
    }

    public static void Remove(string? dataHome = null)
    {
        DeleteIfExists(ManifestPath(dataHome));
        DeleteIfExists(Manifest32Path(dataHome));
        DeleteIfExists(Lib64Path(dataHome));
        DeleteIfExists(Lib32Path(dataHome));
    }

    static void CopyExecutableAtomic(string source, string destination)
    {
        var temp = destination + ".tmp";
        try
        {
            File.Copy(source, temp, true);
            if (OperatingSystem.IsLinux()) File.SetUnixFileMode(temp, ExecutableMode);
            File.Move(temp, destination, true);
        }
        catch
        {
            try { if (File.Exists(temp)) File.Delete(temp); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
            throw;
        }
    }

    static void WriteManifest(string path, string libraryPath)
    {
        var temp = path + ".tmp";
        try
        {
            File.WriteAllText(temp, BuildManifestJson(libraryPath));
            File.Move(temp, path, true);
        }
        catch
        {
            try { if (File.Exists(temp)) File.Delete(temp); }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException) { }
            throw;
        }
    }

    static bool SameHash(string left, string right)
    {
        try
        {
            using var a = new FileStream(left, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            using var b = new FileStream(right, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            return SHA256.HashData(a).AsSpan().SequenceEqual(SHA256.HashData(b));
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return false;
        }
    }

    static bool ManifestMatches(string manifestPath, string expectedLibraryPath)
    {
        try
        {
            using var document = JsonDocument.Parse(File.ReadAllText(manifestPath));
            if (document.RootElement.ValueKind != JsonValueKind.Object
                || !document.RootElement.TryGetProperty("layer", out var layer)
                || layer.ValueKind != JsonValueKind.Object) return false;
            if (!layer.TryGetProperty("name", out var name) || name.ValueKind != JsonValueKind.String
                || name.GetString() != LayerName) return false;
            if (!layer.TryGetProperty("library_path", out var library) || library.ValueKind != JsonValueKind.String) return false;
            var path = library.GetString();
            if (string.IsNullOrEmpty(path)) return false;
            if (string.Equals(path, expectedLibraryPath, StringComparison.Ordinal)) return true;
            return string.Equals(Path.GetFullPath(path), expectedLibraryPath, StringComparison.Ordinal);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException
                                      or ArgumentException or NotSupportedException)
        {
            return false;
        }
    }

    static void DeleteIfExists(string path)
    {
        try
        {
            if (File.Exists(path)) File.Delete(path);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            Log.Write($"overlay file {Path.GetFileName(path)} not removed: {e.Message}");
        }
    }
}
