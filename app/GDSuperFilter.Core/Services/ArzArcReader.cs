using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Text;

namespace GDSuperFilter.Core.Services;

/// <summary>
/// Grim Dawn ARZ 数据库与 ARC v3 / Localization ZIP 资源只读解析器。
/// </summary>
public static class ArzArcReader
{
    public sealed class ArzRecordMeta
    {
        public string RecordPath { get; init; } = "";
        public string TemplateName { get; init; } = "";
        public string ItemNameTag { get; init; } = "";
        public string ItemStyleTag { get; init; } = "";
        public string DescriptionTag { get; init; } = "";
        public string Classification { get; init; } = "";
        public string ItemSetName { get; init; } = "";
        public int ItemLevel { get; init; }
        public int LevelRequirement { get; init; }
        public string SourcePack { get; init; } = "";
    }

    /// <summary>
    /// 解析单个 .arz 文件中全部装备、词缀与套装记录（按路径前缀过滤以提高速度）。
    /// </summary>
    public static List<ArzRecordMeta> ReadItemAndAffixRecords(string arzPath, string sourcePack)
    {
        var results = new List<ArzRecordMeta>();
        if (!File.Exists(arzPath)) return results;

        byte[] data = File.ReadAllBytes(arzPath);
        if (data.Length < 24) return results;

        int recStart = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(4, 4));
        int recCount = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(12, 4));
        int strStart = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(16, 4));
        int strSize = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(20, 4));

        if (strStart <= 0 || strStart + strSize > data.Length) return results;

        // 1. 解析字符串表
        var strings = new List<string>(65536);
        int sp = strStart;
        int strEnd = strStart + strSize;
        if (sp + 4 <= strEnd)
        {
            int strCount = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(sp, 4));
            sp += 4;
            strings.Capacity = Math.Min(Math.Max(strCount, 1024), 500000);
            for (int i = 0; i < strCount && sp + 4 <= strEnd; i++)
            {
                int len = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(sp, 4));
                sp += 4;
                if (len < 0 || sp + len > strEnd) break;
                strings.Add(Encoding.UTF8.GetString(data, sp, len));
                sp += len;
            }
        }

        // 2. 遍历记录表，只解压 items/lootaffixes/itemsets 相关记录
        int rp = recStart;
        for (int i = 0; i < recCount && rp + 24 <= data.Length; i++)
        {
            int nameIdx = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(rp, 4));
            rp += 4;
            int typeLen = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(rp, 4));
            rp += 4;
            string recType = (typeLen > 0 && rp + typeLen <= data.Length)
                ? Encoding.ASCII.GetString(data, rp, typeLen)
                : "";
            rp += typeLen;

            if (rp + 20 > data.Length) break;
            int compOff = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(rp, 4));
            int compSize = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(rp + 4, 4));
            int uncompSize = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(rp + 8, 4));
            rp += 20; // offset(4) + compSize(4) + uncompSize(4) + timestamp(8)

            if ((uint)nameIdx >= (uint)strings.Count) continue;
            string recPath = NormalizePath(strings[nameIdx]);
            if (!IsCatalogCandidate(recPath)) continue;

            int absOff = compOff + 24;
            if (absOff < 0 || compSize <= 0 || uncompSize <= 0 || absOff + compSize > data.Length)
                continue;

            byte[] raw;
            try
            {
                raw = Lz4BlockDecoder.Decompress(data.AsSpan(absOff, compSize), uncompSize);
            }
            catch
            {
                continue;
            }

            var meta = ParseRecordFields(recPath, recType, sourcePack, raw, strings);
            if (meta != null) results.Add(meta);
        }

        return results;
    }

    private static bool IsCatalogCandidate(string p)
    {
        if (!p.EndsWith(".dbr", StringComparison.Ordinal)) return false;
        return p.StartsWith("records/items/", StringComparison.Ordinal) ||
               p.StartsWith("records/skills/playerclass", StringComparison.Ordinal) ||
               p.StartsWith("records/storyelements/rewards/", StringComparison.Ordinal);
    }

    private static ArzRecordMeta? ParseRecordFields(
        string recPath, string recType, string sourcePack, byte[] raw, List<string> strings)
    {
        string template = "";
        string nameTag = "";
        string styleTag = "";
        string descTag = "";
        string cls = "";
        string setName = "";
        int itemLevel = 0;
        int reqLevel = 0;

        int pos = 0;
        while (pos + 8 <= raw.Length)
        {
            ushort dtype = BinaryPrimitives.ReadUInt16LittleEndian(raw.AsSpan(pos, 2));
            ushort dcount = BinaryPrimitives.ReadUInt16LittleEndian(raw.AsSpan(pos + 2, 2));
            int keyIdx = (int)BinaryPrimitives.ReadUInt32LittleEndian(raw.AsSpan(pos + 4, 4));
            pos += 8;

            int byteLen = dcount * 4;
            if (pos + byteLen > raw.Length) break;

            if ((uint)keyIdx < (uint)strings.Count && dcount > 0)
            {
                string key = strings[keyIdx];
                if (dtype == 2) // string
                {
                    int valIdx = (int)BinaryPrimitives.ReadUInt32LittleEndian(raw.AsSpan(pos, 4));
                    string val = ((uint)valIdx < (uint)strings.Count) ? strings[valIdx] : "";
                    switch (key)
                    {
                        case "templateName": template = val; break;
                        case "itemNameTag":
                        case "lootRandomizerName":
                        case "setName":
                        case "skillDisplayName":
                            if (string.IsNullOrEmpty(nameTag)) nameTag = val;
                            break;
                        case "itemStyleTag":
                            styleTag = val;
                            break;
                        case "description":
                            if (string.IsNullOrEmpty(descTag)) descTag = val;
                            break;
                        case "itemClassification": cls = val; break;
                        case "itemSetName": setName = NormalizePath(val); break;
                    }
                }
                else if (dtype == 0) // int
                {
                    int v = BinaryPrimitives.ReadInt32LittleEndian(raw.AsSpan(pos, 4));
                    if (key == "itemLevel") itemLevel = v;
                    else if (key == "levelRequirement") reqLevel = v;
                }
            }

            pos += byteLen;
        }

        if (string.IsNullOrEmpty(nameTag) && string.IsNullOrEmpty(descTag))
            return null;

        return new ArzRecordMeta
        {
            RecordPath = recPath,
            TemplateName = string.IsNullOrEmpty(template) ? recType : template,
            ItemNameTag = !string.IsNullOrEmpty(nameTag) ? nameTag : descTag,
            ItemStyleTag = styleTag,
            DescriptionTag = descTag,
            Classification = cls,
            ItemSetName = setName,
            ItemLevel = itemLevel,
            LevelRequirement = reqLevel,
            SourcePack = sourcePack,
        };
    }

    /// <summary>
    /// 从 ARC v3 压缩包读取所有 tag=value 文本字典。
    /// </summary>
    public static void ReadTextTagsFromArc(string arcPath, Dictionary<string, string> target)
    {
        if (!File.Exists(arcPath)) return;
        byte[] data = File.ReadAllBytes(arcPath);
        if (data.Length < 28) return;

        uint version = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(4, 4));
        if (version != 3) return;

        int numFiles = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(8, 4));
        int recNum = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(12, 4));
        int recSize = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(16, 4));
        int strSize = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(20, 4));
        int recOff = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(24, 4));

        int partsOff = recOff;
        int strOff = partsOff + recSize;
        int tocOff = strOff + strSize;
        if (tocOff < 0 || tocOff + numFiles * 44 > data.Length) return;

        for (int i = 0; i < numFiles; i++)
        {
            int e = tocOff + i * 44;
            uint entryType = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(e, 4));
            int fileOff = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(e + 4, 4));
            int compSize = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(e + 8, 4));
            int uncompSize = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(e + 12, 4));
            int partsCount = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(e + 28, 4));
            int firstPart = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(e + 32, 4));
            int nameLen = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(e + 36, 4));
            int nameOff = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(e + 40, 4));

            if (strOff + nameOff + nameLen > data.Length) continue;
            string name = Encoding.UTF8.GetString(data, strOff + nameOff, nameLen);
            if (!name.EndsWith(".txt", StringComparison.OrdinalIgnoreCase)) continue;

            byte[]? content = null;
            if (entryType == 1 && fileOff >= 0 && fileOff + uncompSize <= data.Length)
            {
                content = data.AsSpan(fileOff, uncompSize).ToArray();
            }
            else if (partsCount > 0 && firstPart + partsCount <= recNum && uncompSize > 0)
            {
                using var ms = new MemoryStream(uncompSize);
                bool ok = true;
                for (int p = 0; p < partsCount; p++)
                {
                    int po = partsOff + (firstPart + p) * 12;
                    int pOff = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(po, 4));
                    int pComp = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(po + 4, 4));
                    int pUncomp = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(po + 8, 4));
                    if (pOff < 0 || pOff + pComp > data.Length) { ok = false; break; }
                    if (pComp == pUncomp)
                    {
                        ms.Write(data, pOff, pComp);
                    }
                    else
                    {
                        try
                        {
                            byte[] chunk = Lz4BlockDecoder.Decompress(data.AsSpan(pOff, pComp), pUncomp);
                            ms.Write(chunk, 0, chunk.Length);
                        }
                        catch { ok = false; break; }
                    }
                }
                if (ok) content = ms.ToArray();
            }
            else if (compSize > 0 && uncompSize > 0 && fileOff >= 0 && fileOff + compSize <= data.Length)
            {
                try { content = Lz4BlockDecoder.Decompress(data.AsSpan(fileOff, compSize), uncompSize); }
                catch { }
            }

            if (content != null)
                ParseTagText(Encoding.UTF8.GetString(content), target);
        }
    }

    /// <summary>
    /// 从 Grim Dawn localization/*.zip 社区汉化包读取 tag=value 字典。
    /// </summary>
    public static void ReadTextTagsFromZip(string zipPath, Dictionary<string, string> target)
    {
        if (!File.Exists(zipPath)) return;
        try
        {
            using var zip = ZipFile.OpenRead(zipPath);
            foreach (var entry in zip.Entries)
            {
                if (!entry.FullName.EndsWith(".txt", StringComparison.OrdinalIgnoreCase)) continue;
                using var sr = new StreamReader(entry.Open(), Encoding.UTF8, detectEncodingFromByteOrderMarks: true);
                ParseTagText(sr.ReadToEnd(), target);
            }
        }
        catch { }
    }

    public static void ParseTagText(string text, Dictionary<string, string> target)
    {
        using var sr = new StringReader(text);
        string? line;
        while ((line = sr.ReadLine()) != null)
        {
            if (line.Length < 3 || line[0] == '#') continue;
            int eq = line.IndexOf('=');
            if (eq <= 0) continue;
            string key = line.Substring(0, eq).Trim();
            string val = line.Substring(eq + 1).Trim();
            if (key.Length > 0 && val.Length > 0)
                target[key] = StripColorCodes(val);
        }
    }

    public static string StripColorCodes(string raw)
    {
        if (string.IsNullOrEmpty(raw)) return "";
        var sb = new StringBuilder(raw.Length);
        for (int i = 0; i < raw.Length; i++)
        {
            if (raw[i] == '{' && i + 3 < raw.Length && raw[i + 1] == '^' && raw[i + 3] == '}')
            {
                i += 3; // 跳过 {^I} {^M} 等 Grim Dawn 颜色标记
                continue;
            }
            if (raw[i] == '^' && i + 1 < raw.Length)
            {
                i++; // 跳过 ^a ^r ^g 等颜色标记
                continue;
            }
            sb.Append(raw[i]);
        }
        return sb.ToString().Trim();
    }

    public static string NormalizePath(string raw) =>
        raw.Replace('\\', '/').Trim().ToLowerInvariant();
}
