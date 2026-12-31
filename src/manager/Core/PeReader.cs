// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 gfgerard and the Gyro4All contributors
// Additional permissions under GNU GPL version 3 section 7: see COPYING.md

using System.Text;
using System.Text.RegularExpressions;

namespace Gyro4AllManager.Core;

/// <summary>Reads icons and version information straight from a game's exe, without loading or running it.</summary>
public static class PeReader
{
    const uint ResourceSubdirectory = 0x80000000;
    const int MaxDirectoryEntries = 4096;
    const int MaxSections = 4096;
    const int MaxResourceBytes = 64 * 1024 * 1024;

    const uint RtIcon = 3, RtGroupIcon = 14, RtVersion = 16;

    sealed class PeFile
    {
        public required byte[] Data { get; init; }
        public required Section[] Sections { get; init; }
        public required uint ResourceRva { get; init; }
    }

    readonly record struct Section(uint VirtualAddress, uint VirtualSize, uint RawPointer, uint RawSize);

    readonly record struct ResEntry(uint Name, uint Value)
    {
        public bool IsNameString => (Name & ResourceSubdirectory) != 0;
        public bool IsDirectory => (Value & ResourceSubdirectory) != 0;
        public uint Id => Name & ~ResourceSubdirectory;
        public uint Offset => Value & ~ResourceSubdirectory;
    }

    readonly record struct IconEntry(byte Width, byte Height, byte ColorCount, byte Reserved, ushort Planes, ushort BitCount, uint BytesInRes, ushort Id)
    {
        public int PixelWidth => Width == 0 ? 256 : Width;
    }

    readonly record struct VersionBlock(string Key, int Start, int End, int ValueStart, int ChildrenStart);

    /// <summary>
    /// The exe's best icon as a PNG or a single-image .ico. Null when the file has no readable icon.
    /// </summary>
    public static byte[]? ExtractBestIconIco(string pePath)
    {
        try
        {
            var pe = ReadPe(pePath);
            if (pe is null) return null;
            var group = GetResourceData(pe, RtGroupIcon);
            if (group is null || group.Length < 6) return null;
            if (U16(group, 0) != 0 || U16(group, 2) != 1) return null;
            int declared = U16(group, 4);
            int count = Math.Min(declared, (group.Length - 6) / 14);
            if (count <= 0) return null;

            var choices = new List<IconEntry>(count);
            for (int i = 0; i < count; i++)
            {
                int p = 6 + i * 14;
                choices.Add(new IconEntry(
                    group[p], group[p + 1], group[p + 2], group[p + 3],
                    U16(group, p + 4), U16(group, p + 6),
                    U32(group, p + 8), U16(group, p + 12)));
            }
            choices.Sort(CompareIconEntries);

            foreach (var entry in choices)
            {
                var payload = GetResourceData(pe, RtIcon, entry.Id);
                if (payload is null || payload.Length == 0) continue;
                return IsPng(payload) ? payload : BuildSingleIcon(entry, payload);
            }
            return null;
        }
        catch (Exception e) when (IsReadFailure(e))
        {
            return null;
        }
    }

    /// <summary>The StringFileInfo key/value pairs of RT_VERSION, case-insensitive. Empty when absent or unreadable.</summary>
    public static Dictionary<string, string> ReadVersionInfo(string pePath)
    {
        var empty = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        try
        {
            var pe = ReadPe(pePath);
            if (pe is null) return empty;
            var resource = GetResourceData(pe, RtVersion);
            if (resource is null) return empty;
            return ParseVersionInfo(resource);
        }
        catch (Exception e) when (IsReadFailure(e))
        {
            return empty;
        }
    }

    /// <summary>The exe's file version from VS_FIXEDFILEINFO, or its FileVersion string. Null when absent or invalid.</summary>
    public static Version? ReadFileVersion(string pePath)
    {
        try
        {
            var pe = ReadPe(pePath);
            if (pe is null) return null;
            var resource = GetResourceData(pe, RtVersion);
            if (resource is null) return null;
            if (FixedFileVersion(resource) is { } version) return version;
            var info = ParseVersionInfo(resource);
            return info.TryGetValue("FileVersion", out var text) ? ParseVersionString(text) : null;
        }
        catch (Exception e) when (IsReadFailure(e))
        {
            return null;
        }
    }

    static bool IsReadFailure(Exception e) =>
        e is IOException or UnauthorizedAccessException or ArgumentException or IndexOutOfRangeException or OverflowException;

    static PeFile? ReadPe(string pePath)
    {
        byte[] data;
        try
        {
            using var stream = new FileStream(pePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            if (stream.Length < 64 || stream.Length > int.MaxValue) return null;
            data = new byte[(int)stream.Length];
            stream.ReadExactly(data);
        }
        catch (Exception e) when (IsReadFailure(e) || e is NotSupportedException)
        {
            return null;
        }
        return ParsePe(data);
    }

    static PeFile? ParsePe(byte[] data)
    {
        if (data.Length < 0x40 || data[0] != (byte)'M' || data[1] != (byte)'Z') return null;
        long peOffset = U32(data, 0x3C);
        if (peOffset > int.MaxValue) return null;
        int peHeader = (int)peOffset;
        if (!InRange(data, peHeader, 24)) return null;
        if (data[peHeader] != (byte)'P' || data[peHeader + 1] != (byte)'E' || data[peHeader + 2] != 0 || data[peHeader + 3] != 0) return null;

        int coff = peHeader + 4;
        int sectionCount = U16(data, coff + 2);
        int optionalSize = U16(data, coff + 16);
        int optional = coff + 20;
        if (sectionCount > MaxSections) return null;
        if (optionalSize < 2 || !InRange(data, optional, optionalSize)) return null;

        ushort magic = U16(data, optional);
        int dirsOffset, dirsCount;
        if (magic == 0x10B)
        {
            if (optionalSize < 96) return null;
            dirsCount = (int)U32(data, optional + 92);
            dirsOffset = optional + 96;
        }
        else if (magic == 0x20B)
        {
            if (optionalSize < 112) return null;
            dirsCount = (int)U32(data, optional + 108);
            dirsOffset = optional + 112;
        }
        else return null;

        if (dirsCount < 3 || dirsOffset > optional + optionalSize - 24 || !InRange(data, dirsOffset, 24)) return null;
        uint resourceRva = U32(data, dirsOffset + 16);
        uint resourceSize = U32(data, dirsOffset + 20);
        if (resourceRva == 0 || resourceSize == 0) return null;

        int sectionsOffset = optional + optionalSize;
        if (!InRange(data, sectionsOffset, (long)sectionCount * 40)) return null;
        var sections = new Section[sectionCount];
        for (int i = 0; i < sectionCount; i++)
        {
            int p = sectionsOffset + i * 40;
            sections[i] = new Section(U32(data, p + 12), U32(data, p + 8), U32(data, p + 20), U32(data, p + 16));
        }
        return new PeFile { Data = data, Sections = sections, ResourceRva = resourceRva };
    }

    static bool TryRvaToOffset(PeFile pe, uint rva, out int offset)
    {
        foreach (var section in pe.Sections)
        {
            if (rva < section.VirtualAddress) continue;
            long delta = (long)rva - section.VirtualAddress;
            long span = Math.Max((long)section.VirtualSize, (long)section.RawSize);
            if (delta >= span || delta >= section.RawSize) continue;
            long fileOffset = (long)section.RawPointer + delta;
            if (fileOffset < 0 || fileOffset >= pe.Data.Length) continue;
            offset = (int)fileOffset;
            return true;
        }
        offset = 0;
        return false;
    }

    static byte[]? GetResourceData(PeFile pe, uint typeId, uint? id = null)
    {
        if (!TryRvaToOffset(pe, pe.ResourceRva, out int root)) return null;
        var visited = new HashSet<int> { root };
        if (!TryReadDirectory(pe, root, out var entries)) return null;

        ResEntry? typeEntry = null;
        foreach (var entry in entries)
            if (!entry.IsNameString && entry.Id == typeId) { typeEntry = entry; break; }
        if (typeEntry is not { IsDirectory: true } type || !TrySubdirectory(pe, root, type.Offset, visited, out int typeDir)) return null;
        if (!TryReadDirectory(pe, typeDir, out entries)) return null;

        ResEntry? nameEntry = null;
        if (id is uint wanted)
        {
            foreach (var entry in entries)
                if (!entry.IsNameString && entry.Id == wanted) { nameEntry = entry; break; }
        }
        else if (entries.Count > 0) nameEntry = entries[0];
        if (nameEntry is not { IsDirectory: true } name || !TrySubdirectory(pe, root, name.Offset, visited, out int nameDir)) return null;
        if (!TryReadDirectory(pe, nameDir, out entries)) return null;

        foreach (var language in entries)
        {
            if (language.IsDirectory) continue;
            if (!TryRelativeOffset(pe, root, language.Offset, out int dataEntry)) continue;
            if (!InRange(pe.Data, dataEntry, 16)) continue;
            uint dataRva = U32(pe.Data, dataEntry);
            uint size = U32(pe.Data, dataEntry + 4);
            if (size == 0 || size > MaxResourceBytes) continue;
            if (!TryRvaToOffset(pe, dataRva, out int dataOffset) || !InRange(pe.Data, dataOffset, size)) continue;
            var bytes = new byte[size];
            Buffer.BlockCopy(pe.Data, dataOffset, bytes, 0, (int)size);
            return bytes;
        }
        return null;
    }

    static bool TrySubdirectory(PeFile pe, int rootOffset, uint relative, HashSet<int> visited, out int dirOffset)
    {
        dirOffset = 0;
        if (!TryRelativeOffset(pe, rootOffset, relative, out int offset)) return false;
        if (!InRange(pe.Data, offset, 16) || !visited.Add(offset)) return false;
        dirOffset = offset;
        return true;
    }

    static bool TryRelativeOffset(PeFile pe, int rootOffset, uint relative, out int offset)
    {
        long value = (long)rootOffset + relative;
        if (!InRange(pe.Data, value, 0)) { offset = 0; return false; }
        offset = (int)value;
        return true;
    }

    static bool TryReadDirectory(PeFile pe, int dirOffset, out List<ResEntry> entries)
    {
        entries = [];
        if (!InRange(pe.Data, dirOffset, 16)) return false;
        int named = U16(pe.Data, dirOffset + 12);
        int ids = U16(pe.Data, dirOffset + 14);
        int count = Math.Min(named + ids, MaxDirectoryEntries);
        if (count == 0) return true;
        if (!InRange(pe.Data, (long)dirOffset + 16, (long)count * 8)) return false;
        entries = new List<ResEntry>(count);
        for (int i = 0; i < count; i++)
        {
            int p = dirOffset + 16 + i * 8;
            entries.Add(new ResEntry(U32(pe.Data, p), U32(pe.Data, p + 4)));
        }
        return true;
    }

    static int CompareIconEntries(IconEntry a, IconEntry b)
    {
        bool aSmall = a.PixelWidth <= 96, bSmall = b.PixelWidth <= 96;
        if (aSmall != bSmall) return aSmall ? -1 : 1;
        int width = aSmall ? b.PixelWidth.CompareTo(a.PixelWidth) : a.PixelWidth.CompareTo(b.PixelWidth);
        if (width != 0) return width;
        int bits = b.BitCount.CompareTo(a.BitCount);
        if (bits != 0) return bits;
        int bytes = b.BytesInRes.CompareTo(a.BytesInRes);
        if (bytes != 0) return bytes;
        return a.Id.CompareTo(b.Id);
    }

    static bool IsPng(byte[] data) =>
        data.Length >= 8 && data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E && data[3] == 0x47
        && data[4] == 0x0D && data[5] == 0x0A && data[6] == 0x1A && data[7] == 0x0A;

    static byte[] BuildSingleIcon(IconEntry entry, byte[] payload)
    {
        var ico = new byte[22 + payload.Length];
        WriteU16(ico, 0, 0);
        WriteU16(ico, 2, 1);
        WriteU16(ico, 4, 1);
        ico[6] = entry.Width;
        ico[7] = entry.Height;
        ico[8] = entry.ColorCount;
        ico[9] = entry.Reserved;
        WriteU16(ico, 10, entry.Planes);
        WriteU16(ico, 12, entry.BitCount);
        WriteU32(ico, 14, (uint)payload.Length);
        WriteU32(ico, 18, 22);
        Buffer.BlockCopy(payload, 0, ico, 22, payload.Length);
        return ico;
    }

    static Dictionary<string, string> ParseVersionInfo(byte[] resource)
    {
        var info = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        if (!TryVersionBlock(resource, 0, resource.Length, out var root)) return info;
        if (!string.Equals(root.Key, "VS_VERSION_INFO", StringComparison.OrdinalIgnoreCase)) return info;
        foreach (var child in VersionChildren(resource, root))
        {
            if (!string.Equals(child.Key, "StringFileInfo", StringComparison.OrdinalIgnoreCase)) continue;
            foreach (var table in VersionChildren(resource, child))
                foreach (var entry in VersionChildren(resource, table))
                {
                    if (entry.Key.Length == 0) continue;
                    var value = ReadVersionText(resource, entry.ValueStart, entry.End);
                    if (value.Length > 0) info.TryAdd(entry.Key, value);
                }
        }
        return info;
    }

    static Version? FixedFileVersion(byte[] resource)
    {
        const uint Signature = 0xFEEF04BD;
        for (int offset = 0; offset + 52 <= resource.Length; offset += 4)
        {
            if (U32(resource, offset) != Signature) continue;
            uint ms = U32(resource, offset + 8);
            uint ls = U32(resource, offset + 12);
            return new Version((int)(ms >> 16), (int)(ms & 0xFFFF), (int)(ls >> 16), (int)(ls & 0xFFFF));
        }
        return null;
    }

    static Version? ParseVersionString(string text)
    {
        if (string.IsNullOrWhiteSpace(text)) return null;
        var match = Regex.Match(text, @"\d+(?:\s*[.,]\s*\d+){1,3}");
        if (!match.Success) return null;
        var normalized = Regex.Replace(match.Value, @"\s+", "").Replace(',', '.');
        return Version.TryParse(normalized, out var version) ? version : null;
    }

    static bool TryVersionBlock(byte[] data, int start, int limit, out VersionBlock block)
    {
        block = default;
        if (start < 0 || limit > data.Length || start > limit - 6) return false;
        int length = U16(data, start);
        int valueLength = U16(data, start + 2);
        int type = U16(data, start + 4);
        if (length < 6 || start > int.MaxValue - length) return false;
        int end = start + length;
        if (end > limit) return false;

        int keyStart = start + 6;
        int p = keyStart;
        while (p + 2 <= end && !(data[p] == 0 && data[p + 1] == 0)) p += 2;
        int keyBytes = p - keyStart;
        string key = keyBytes > 0 ? Encoding.Unicode.GetString(data, keyStart, keyBytes) : "";
        int afterKey = p + 2 <= end ? p + 2 : end;
        int valueStart = Align4(afterKey);
        if (valueStart > end) valueStart = end;

        int childrenStart;
        if (valueLength == 0)
        {
            childrenStart = valueStart;
        }
        else if (type == 1)
        {
            // A text value (String blocks); its length in wValueLength is not counted consistently, so stop at its null.
            int q = valueStart;
            while (q + 2 <= end && !(data[q] == 0 && data[q + 1] == 0)) q += 2;
            childrenStart = Align4(Math.Min(q + 2, end));
        }
        else
        {
            long valueEnd = (long)valueStart + valueLength;
            if (valueEnd > end) valueEnd = end;
            childrenStart = Align4((int)valueEnd);
        }
        if (childrenStart > end) childrenStart = end;
        block = new VersionBlock(key, start, end, valueStart, childrenStart);
        return true;
    }

    static IEnumerable<VersionBlock> VersionChildren(byte[] data, VersionBlock parent)
    {
        int pos = Align4(parent.ChildrenStart);
        int count = 0;
        while (pos <= parent.End - 6 && count++ < MaxDirectoryEntries)
        {
            if (!TryVersionBlock(data, pos, parent.End, out var child)) yield break;
            yield return child;
            long next = (long)child.Start + (child.End - child.Start);
            if (next <= pos || next > int.MaxValue) yield break;
            pos = Align4((int)next);
        }
    }

    static string ReadVersionText(byte[] data, int start, int end)
    {
        if (start < 0 || end > data.Length || start >= end) return "";
        int p = start;
        while (p + 2 <= end && !(data[p] == 0 && data[p + 1] == 0)) p += 2;
        return p > start ? Encoding.Unicode.GetString(data, start, p - start) : "";
    }

    static int Align4(int value) => value > int.MaxValue - 3 ? value : (value + 3) & ~3;

    static bool InRange(byte[] data, long offset, long length) =>
        offset >= 0 && length >= 0 && offset <= data.Length && length <= data.Length - offset;

    static ushort U16(byte[] data, int offset) => (ushort)(data[offset] | data[offset + 1] << 8);

    static uint U32(byte[] data, int offset) =>
        (uint)(data[offset] | data[offset + 1] << 8 | data[offset + 2] << 16 | data[offset + 3] << 24);

    static void WriteU16(byte[] data, int offset, int value)
    {
        data[offset] = (byte)value;
        data[offset + 1] = (byte)(value >> 8);
    }

    static void WriteU32(byte[] data, int offset, uint value)
    {
        data[offset] = (byte)value;
        data[offset + 1] = (byte)(value >> 8);
        data[offset + 2] = (byte)(value >> 16);
        data[offset + 3] = (byte)(value >> 24);
    }
}
