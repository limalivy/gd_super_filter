using System;
using System.Text;

namespace GDSuperFilter.Core.Compiler;

/// <summary>
/// DBR 路径规范化与跨端一致哈希工具。
/// 注：所有 .sfbin 字节码格式常量与 Opcode 已彻底收敛至 GDSuperFilter.dll 内部（native/src/vm/sfbin_format.h），
/// C# 桌面端不再持有任何字节码编码定义。
/// </summary>
public static class SfbinFormat
{
    public static string NormalizeRecordPath(string raw)
    {
        if (string.IsNullOrEmpty(raw)) return "";
        var chars = new char[raw.Length];
        for (int i = 0; i < raw.Length; i++)
        {
            char c = raw[i];
            if (c == '\\') chars[i] = '/';
            else if (c is >= 'A' and <= 'Z') chars[i] = (char)(c - 'A' + 'a');
            else chars[i] = c;
        }
        return new string(chars);
    }

    /// <summary>FNV-1a 64-bit（与 C++ fnv1a64 逐字节一致）</summary>
    public static ulong Fnv1a64(string text)
    {
        byte[] utf8 = Encoding.UTF8.GetBytes(text);
        ulong h = 14695981039346656037UL;
        foreach (byte b in utf8)
        {
            h ^= b;
            h *= 1099511628211UL;
        }
        return h;
    }
}
