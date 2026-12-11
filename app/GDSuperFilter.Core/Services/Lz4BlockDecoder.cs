using System;

namespace GDSuperFilter.Core.Services;

/// <summary>
/// 纯 C# 原始 LZ4 Block 解压器（Grim Dawn .arz / .arc v3 使用裸 LZ4 Block，无外部原生依赖）。
/// </summary>
public static class Lz4BlockDecoder
{
    public static byte[] Decompress(ReadOnlySpan<byte> src, int uncompressedSize)
    {
        if (uncompressedSize <= 0)
            return Array.Empty<byte>();

        var dst = new byte[uncompressedSize];
        int written = Decompress(src, dst);
        if (written != uncompressedSize)
            throw new InvalidDataException($"LZ4 解压长度不匹配：期望 {uncompressedSize}，实际 {written}");
        return dst;
    }

    public static int Decompress(ReadOnlySpan<byte> src, Span<byte> dst)
    {
        int s = 0;
        int d = 0;
        int sLen = src.Length;
        int dLen = dst.Length;

        while (s < sLen)
        {
            byte token = src[s++];

            // 1. Literal 长度
            int litLen = token >> 4;
            if (litLen == 15)
            {
                byte add;
                do
                {
                    if (s >= sLen) throw new InvalidDataException("LZ4 literal 长度截断");
                    add = src[s++];
                    litLen += add;
                } while (add == 255);
            }

            if (litLen > 0)
            {
                if (s + litLen > sLen || d + litLen > dLen)
                    throw new InvalidDataException("LZ4 literal 越界");
                src.Slice(s, litLen).CopyTo(dst.Slice(d, litLen));
                s += litLen;
                d += litLen;
            }

            if (s >= sLen)
                break;

            // 2. Match 偏移（小端 u16）
            if (s + 2 > sLen)
                throw new InvalidDataException("LZ4 offset 截断");
            int offset = src[s] | (src[s + 1] << 8);
            s += 2;
            if (offset == 0 || offset > d)
                throw new InvalidDataException($"LZ4 非法回溯偏移 {offset} (d={d})");

            // 3. Match 长度
            int matchLen = (token & 0x0F) + 4;
            if ((token & 0x0F) == 15)
            {
                byte add;
                do
                {
                    if (s >= sLen) throw new InvalidDataException("LZ4 match 长度截断");
                    add = src[s++];
                    matchLen += add;
                } while (add == 255);
            }

            if (d + matchLen > dLen)
                throw new InvalidDataException("LZ4 match 目标越界");

            int matchPos = d - offset;
            if (offset >= matchLen)
            {
                dst.Slice(matchPos, matchLen).CopyTo(dst.Slice(d, matchLen));
                d += matchLen;
            }
            else
            {
                // 重叠回溯必须逐字节拷贝
                for (int i = 0; i < matchLen; i++)
                    dst[d++] = dst[matchPos++];
            }
        }

        return d;
    }
}
