// A small PNG writer (8-bit RGBA, no filtering), so no image library is needed.

using System.Buffers.Binary;
using System.IO.Compression;

namespace MMOD.Dump;

internal static class Png
{
    // `rgba`: width * height * 4 bytes, the top row first.
    public static void Write(string path, byte[] rgba, int width, int height)
    {
        using var file = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 16);
        file.Write(new byte[] { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A });
        var header = new byte[13];
        BinaryPrimitives.WriteInt32BigEndian(header.AsSpan(0), width);
        BinaryPrimitives.WriteInt32BigEndian(header.AsSpan(4), height);
        header[8] = 8;  // bits per channel
        header[9] = 6;  // RGBA
        Chunk(file, "IHDR", header);
        using (var packed = new MemoryStream())
        {
            using (var z = new ZLibStream(packed, CompressionLevel.Fastest, true))
            {
                var stride = width * 4;
                for (var y = 0; y < height; ++y)
                {
                    z.WriteByte(0);  // no filter
                    z.Write(rgba, y * stride, stride);
                }
            }
            Chunk(file, "IDAT", packed.ToArray());
        }
        Chunk(file, "IEND", Array.Empty<byte>());
    }

    // A PNG file's pixels as 8-bit RGBA, the top row first (for putting edited textures back):
    // greyscale, RGB, palette (with its transparency), grey + alpha and RGBA; 1 to 16 bits per
    // channel (16-bit ones keep their high byte). Interlaced PNGs aren't read.
    public static (int Width, int Height, byte[] Rgba) Read(byte[] file)
    {
        if (file.Length < 33 || file[0] != 0x89 || file[1] != 'P' || file[2] != 'N' || file[3] != 'G')
        {
            throw new InvalidDataException("not a PNG file");
        }
        int width = 0, height = 0, depth = 0, type = 0;
        byte[]? palette = null, alpha = null;
        using var idat = new MemoryStream();
        for (var at = 8; at + 8 <= file.Length;)
        {
            var length = BinaryPrimitives.ReadInt32BigEndian(file.AsSpan(at));
            var name = System.Text.Encoding.ASCII.GetString(file, at + 4, 4);
            if (length < 0 || at + 12 + length > file.Length) throw new InvalidDataException("a damaged PNG file");
            var data = file.AsSpan(at + 8, length);
            switch (name)
            {
                case "IHDR":
                    width = BinaryPrimitives.ReadInt32BigEndian(data);
                    height = BinaryPrimitives.ReadInt32BigEndian(data[4..]);
                    depth = data[8];
                    type = data[9];
                    if (data[12] != 0) throw new NotSupportedException("an interlaced PNG (save it without interlacing)");
                    break;
                case "PLTE": palette = data.ToArray(); break;
                case "tRNS": alpha = data.ToArray(); break;
                case "IDAT": idat.Write(data); break;
            }
            if (name == "IEND") break;
            at += 12 + length;
        }
        var channels = type switch { 0 => 1, 2 => 3, 3 => 1, 4 => 2, 6 => 4, _ => throw new NotSupportedException($"PNG colour type {type}") };
        if (width <= 0 || height <= 0 || width > 1 << 15 || height > 1 << 15) throw new InvalidDataException("a PNG of an unusable size");
        if (depth is not (1 or 2 or 4 or 8 or 16) || (depth < 8 && channels != 1)) throw new InvalidDataException($"PNG bit depth {depth}");
        var bitsPerPixel = channels * depth;
        var stride = (width * bitsPerPixel + 7) / 8;
        var step = Math.Max(1, bitsPerPixel / 8);  // bytes back to the pixel on the left, for filters
        var raw = new byte[stride * height];
        using (var z = new ZLibStream(new MemoryStream(idat.ToArray()), CompressionMode.Decompress))
        {
            var prior = new byte[stride];
            var row = new byte[stride + 1];
            for (var y = 0; y < height; ++y)
            {
                z.ReadExactly(row);
                var line = raw.AsSpan(y * stride, stride);
                row.AsSpan(1).CopyTo(line);
                for (var x = 0; x < stride; ++x)
                {
                    int a = x >= step ? line[x - step] : 0, b = prior[x], c = x >= step ? prior[x - step] : 0;
                    line[x] = (byte)(line[x] + row[0] switch
                    {
                        0 => 0,
                        1 => a,
                        2 => b,
                        3 => (a + b) / 2,
                        4 => Paeth(a, b, c),
                        _ => throw new InvalidDataException("a damaged PNG file"),
                    });
                }
                line.CopyTo(prior);
            }
        }
        // Each pixel to RGBA.
        var rgba = new byte[width * height * 4];
        for (var y = 0; y < height; ++y)
        {
            for (var x = 0; x < width; ++x)
            {
                int Sample(int channel)
                {
                    if (depth == 8) return raw[y * stride + x * channels + channel];
                    if (depth == 16) return raw[y * stride + (x * channels + channel) * 2];
                    var bit = x * depth;
                    var value = (raw[y * stride + bit / 8] >> (8 - depth - bit % 8)) & ((1 << depth) - 1);
                    return type == 3 ? value : value * 255 / ((1 << depth) - 1);
                }
                var o = (y * width + x) * 4;
                switch (type)
                {
                    case 0:
                    case 4:
                        rgba[o] = rgba[o + 1] = rgba[o + 2] = (byte)Sample(0);
                        rgba[o + 3] = (byte)(type == 4 ? Sample(1) : 255);
                        break;
                    case 2:
                    case 6:
                        rgba[o] = (byte)Sample(0);
                        rgba[o + 1] = (byte)Sample(1);
                        rgba[o + 2] = (byte)Sample(2);
                        rgba[o + 3] = (byte)(type == 6 ? Sample(3) : 255);
                        break;
                    case 3:
                    {
                        var i = Sample(0);
                        if (palette == null || i * 3 + 2 >= palette.Length) throw new InvalidDataException("a damaged PNG palette");
                        rgba[o] = palette[i * 3];
                        rgba[o + 1] = palette[i * 3 + 1];
                        rgba[o + 2] = palette[i * 3 + 2];
                        rgba[o + 3] = alpha != null && i < alpha.Length ? alpha[i] : (byte)255;
                        break;
                    }
                }
            }
        }
        return (width, height, rgba);
    }

    private static int Paeth(int a, int b, int c)
    {
        int p = a + b - c, pa = Math.Abs(p - a), pb = Math.Abs(p - b), pc = Math.Abs(p - c);
        return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
    }

    private static void Chunk(Stream s, string type, byte[] data)
    {
        Span<byte> four = stackalloc byte[4];
        BinaryPrimitives.WriteInt32BigEndian(four, data.Length);
        s.Write(four);
        var typeBytes = System.Text.Encoding.ASCII.GetBytes(type);
        s.Write(typeBytes);
        s.Write(data);
        var crc = Crc32(typeBytes, 0xFFFFFFFFu);
        crc = Crc32(data, crc) ^ 0xFFFFFFFFu;
        BinaryPrimitives.WriteUInt32BigEndian(four, crc);
        s.Write(four);
    }

    private static readonly uint[] Table = MakeTable();

    private static uint[] MakeTable()
    {
        var t = new uint[256];
        for (uint n = 0; n < 256; ++n)
        {
            var c = n;
            for (var k = 0; k < 8; ++k) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }

    private static uint Crc32(byte[] data, uint crc)
    {
        foreach (var b in data) crc = Table[(crc ^ b) & 0xFF] ^ (crc >> 8);
        return crc;
    }
}
