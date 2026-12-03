// Godot 4's sounds and meshes, from its binary resources, as files other programs open:
// AudioStreamOggVorbis back into an .ogg file (its packets put into Ogg pages again),
// AudioStreamWAV as a .wav (QOA-compressed ones decoded), AudioStreamMP3 as the .mp3 it holds, and
// ArrayMesh as an .obj.

using System.Buffers.Binary;
using System.Globalization;
using System.Text;

namespace MMOD.Dump;

internal static class GodotMedia
{
    // ---- Sounds ------------------------------------------------------------------------------------

    // (bytes, extension) for an AudioStream resource, or null if it isn't one.
    public static (byte[] Data, string Extension)? Sound(GodotResource file, GodotResource.Internal r)
    {
        switch (r.Type)
        {
            case "AudioStreamOggVorbis":
            {
                var sequence = file.Resolve(r.Props.GetValueOrDefault("packet_sequence"))
                               ?? throw new InvalidDataException("an Ogg sound without its packets");
                var pages = sequence.Props.GetValueOrDefault("packet_data") as List<object?> ?? new List<object?>();
                var granules = sequence.Props.GetValueOrDefault("granule_positions") as long[] ?? Array.Empty<long>();
                var packets = pages.Select(p => (p as List<object?> ?? new List<object?>()).OfType<byte[]>().ToList()).ToList();
                return (Ogg(packets, granules), ".ogg");
            }
            case "AudioStreamMP3":
                return (r.Props.GetValueOrDefault("data") as byte[] ?? throw new InvalidDataException("an MP3 sound without data"), ".mp3");
            case "AudioStreamWAV":
                return (Wav(r), ".wav");
            default:
                return null;
        }
    }

    private static readonly uint[] CrcTable = Enumerable.Range(0, 256).Select(i =>
    {
        var c = (uint)i << 24;
        for (var k = 0; k < 8; ++k) c = (c & 0x80000000) != 0 ? (c << 1) ^ 0x04C11DB7 : c << 1;
        return c;
    }).ToArray();

    private static uint Crc(ReadOnlySpan<byte> bytes)
    {
        uint c = 0;
        foreach (var b in bytes) c = (c << 8) ^ CrcTable[((c >> 24) ^ b) & 0xFF];
        return c;
    }

    // Godot keeps an Ogg file's packets page by page (each with the page's granule position).
    // Written back as Ogg pages: a page holds at most 255 segments, so a long page is split, the
    // pages before the last of it having no granule position (-1), as Ogg allows.
    public static byte[] Ogg(List<List<byte[]>> pages, long[] granules)
    {
        const uint serial = 0x444F4D4D;  // "MMOD"
        var output = new MemoryStream();
        uint sequence = 0;
        var segments = new List<byte>();
        var body = new MemoryStream();
        var continued = false;
        var pending = new List<(byte[] Page, bool Last)>();

        void Flush(long granule, bool nextContinues)
        {
            var header = new byte[27 + segments.Count];
            "OggS"u8.CopyTo(header);
            header[4] = 0;
            header[5] = (byte)((continued ? 1 : 0) | (sequence == 0 ? 2 : 0));
            BinaryPrimitives.WriteInt64LittleEndian(header.AsSpan(6), granule);
            BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(14), serial);
            BinaryPrimitives.WriteUInt32LittleEndian(header.AsSpan(18), sequence++);
            header[26] = (byte)segments.Count;
            segments.CopyTo(header, 27);
            var page = new byte[header.Length + body.Length];
            header.CopyTo(page, 0);
            body.ToArray().CopyTo(page, header.Length);
            pending.Add((page, false));
            segments.Clear();
            body.SetLength(0);
            continued = nextContinues;
        }

        for (var p = 0; p < pages.Count; ++p)
        {
            if (pages[p].Count == 0) continue;
            foreach (var packet in pages[p])
            {
                var at = 0;
                while (true)
                {
                    if (segments.Count == 255) Flush(-1, at > 0);  // the next page goes on with this packet if it's begun
                    var n = Math.Min(255, packet.Length - at);
                    segments.Add((byte)n);
                    body.Write(packet, at, n);
                    at += n;
                    if (n < 255) break;  // a segment under 255 bytes ends the packet
                }
            }
            Flush(p < granules.Length ? granules[p] : -1, false);
        }
        // The last page ends the stream; each page's checksum is made once its flags are final.
        for (var i = 0; i < pending.Count; ++i)
        {
            var page = pending[i].Page;
            if (i == pending.Count - 1) page[5] |= 4;
            BinaryPrimitives.WriteUInt32LittleEndian(page.AsSpan(22), 0);
            BinaryPrimitives.WriteUInt32LittleEndian(page.AsSpan(22), Crc(page));
            output.Write(page);
        }
        return output.ToArray();
    }

    private static long Long(object? v, long fallback) => v switch
    {
        long l => l,
        double d => (long)d,
        bool b => b ? 1 : 0,
        _ => fallback,
    };

    private static byte[] Wav(GodotResource.Internal r)
    {
        var data = r.Props.GetValueOrDefault("data") as byte[] ?? Array.Empty<byte>();
        var format = Long(r.Props.GetValueOrDefault("format"), 0);
        var rate = (int)Long(r.Props.GetValueOrDefault("mix_rate"), 44100);
        var channels = Long(r.Props.GetValueOrDefault("stereo"), 0) != 0 ? 2 : 1;
        switch (format)
        {
            case 0:  // 8-bit, signed in Godot; a WAV's 8-bit samples are unsigned
                return WavFile(data.Select(b => (byte)(b ^ 0x80)).ToArray(), channels, rate, 8);
            case 1:  // 16-bit
                return WavFile(data, channels, rate, 16);
            case 3:  // QOA
            {
                var (pcm, qoaChannels, qoaRate) = Qoa(data);
                var bytes = new byte[pcm.Length * 2];
                Buffer.BlockCopy(pcm, 0, bytes, 0, bytes.Length);
                return WavFile(bytes, qoaChannels, qoaRate, 16);
            }
            default:
                throw new NotSupportedException("IMA-ADPCM sounds aren't supported");
        }
    }

    public static byte[] WavFile(byte[] pcm, int channels, int rate, int bits)
    {
        var block = channels * bits / 8;
        var w = new MemoryStream();
        var b = new BinaryWriter(w);
        b.Write("RIFF"u8);
        b.Write(36 + pcm.Length);
        b.Write("WAVEfmt "u8);
        b.Write(16);
        b.Write((short)1);
        b.Write((short)channels);
        b.Write(rate);
        b.Write(rate * block);
        b.Write((short)block);
        b.Write((short)bits);
        b.Write("data"u8);
        b.Write(pcm.Length);
        b.Write(pcm);
        if (pcm.Length % 2 != 0) b.Write((byte)0);
        return w.ToArray();
    }

    // ---- QOA (the "Quite OK Audio" format, qoaformat.org) ----------------------------------------

    private static readonly int[,] Dequant = MakeDequant();

    private static int[,] MakeDequant()
    {
        var table = new int[16, 8];
        double[] steps = { 0.75, -0.75, 2.5, -2.5, 4.5, -4.5, 7, -7 };
        for (var s = 0; s < 16; ++s)
        {
            var scale = Math.Round(Math.Pow(s + 1, 2.75), MidpointRounding.AwayFromZero);
            for (var q = 0; q < 8; ++q) table[s, q] = (int)Math.Round(scale * steps[q], MidpointRounding.AwayFromZero);
        }
        return table;
    }

    // The samples (interleaved), channels and sample rate.
    public static (short[] Samples, int Channels, int Rate) Qoa(byte[] b)
    {
        if (b.Length < 8 || !b.AsSpan(0, 4).SequenceEqual("qoaf"u8)) throw new InvalidDataException("not a QOA sound");
        var output = new List<short>();
        var p = 8;
        int channels = 0, rate = 0;
        while (p + 8 <= b.Length)
        {
            var start = p;
            var header = BinaryPrimitives.ReadUInt64BigEndian(b.AsSpan(p));
            p += 8;
            var ch = (int)(header >> 56);
            var sr = (int)((header >> 32) & 0xFFFFFF);
            var samples = (int)((header >> 16) & 0xFFFF);
            var size = (int)(header & 0xFFFF);
            if (ch == 0 || size < 8 || start + size > b.Length) throw new InvalidDataException("a broken QOA frame");
            if (channels == 0)
            {
                channels = ch;
                rate = sr;
            }
            var history = new int[ch, 4];
            var weights = new int[ch, 4];
            for (var c = 0; c < ch; ++c)
            {
                var h = BinaryPrimitives.ReadUInt64BigEndian(b.AsSpan(p));
                var w = BinaryPrimitives.ReadUInt64BigEndian(b.AsSpan(p + 8));
                p += 16;
                for (var i = 0; i < 4; ++i)
                {
                    history[c, i] = (short)(h >> 48);
                    weights[c, i] = (short)(w >> 48);
                    h <<= 16;
                    w <<= 16;
                }
            }
            var frame = new short[samples * ch];
            for (var s0 = 0; s0 < samples; s0 += 20)
            {
                for (var c = 0; c < ch; ++c)
                {
                    if (p + 8 > start + size) throw new InvalidDataException("a QOA frame ends early");
                    var slice = BinaryPrimitives.ReadUInt64BigEndian(b.AsSpan(p));
                    p += 8;
                    var scale = (int)(slice >> 60);
                    slice <<= 4;
                    var end = Math.Min(s0 + 20, samples);
                    for (var s = s0; s < end; ++s)
                    {
                        var predicted = 0;
                        for (var i = 0; i < 4; ++i) predicted += history[c, i] * weights[c, i];
                        predicted >>= 13;
                        var q = (int)(slice >> 61);
                        slice <<= 3;
                        var residual = Dequant[scale, q];
                        var value = Math.Clamp(predicted + residual, short.MinValue, short.MaxValue);
                        var delta = residual >> 4;
                        for (var i = 0; i < 4; ++i) weights[c, i] += history[c, i] < 0 ? -delta : delta;
                        history[c, 0] = history[c, 1];
                        history[c, 1] = history[c, 2];
                        history[c, 2] = history[c, 3];
                        history[c, 3] = value;
                        frame[s * ch + c] = (short)value;
                    }
                }
            }
            output.AddRange(frame);
            p = start + size;
        }
        return (output.ToArray(), channels, rate);
    }

    // ---- Meshes --------------------------------------------------------------------------------------

    public sealed class Mesh
    {
        public List<float> Positions = new();
        public List<float> Normals = new();
        public List<float> Uvs = new();
        public List<(string Name, List<int> Triangles)> Groups = new();
    }

    private const long FormatNormal = 1 << 1, FormatTangent = 1 << 2, FormatColor = 1 << 3, FormatUv = 1 << 4,
                       FormatUv2 = 1 << 5, FormatIndex = 1 << 12, Flag2D = 1L << 25, FlagCompressed = 1L << 29;

    private static readonly int[] CustomSizes = { 4, 4, 4, 8, 4, 8, 12, 16 };

    private static float[] Floats(object? v) => v as float[] ?? Array.Empty<float>();

    // An ArrayMesh's triangle surfaces in one mesh, or null if it has none (2D or lines only).
    public static Mesh? ReadMesh(GodotResource.Internal r)
    {
        if (r.Props.GetValueOrDefault("_surfaces") is not List<object?> surfaces) return null;
        var mesh = new Mesh();
        var index = 0;
        foreach (var item in surfaces)
        {
            ++index;
            if (item is not Dictionary<string, object?> s) continue;
            var format = Long(s.GetValueOrDefault("format"), 0);
            if (Long(s.GetValueOrDefault("primitive"), 3) != 3 || (format & Flag2D) != 0) continue;
            var n = (int)Long(s.GetValueOrDefault("vertex_count"), 0);
            var vertices = s.GetValueOrDefault("vertex_data") as byte[] ?? Array.Empty<byte>();
            var attributes = s.GetValueOrDefault("attribute_data") as byte[] ?? Array.Empty<byte>();
            if (n <= 0) continue;
            var compressed = (format & FlagCompressed) != 0;
            var newLayout = (format >> 35 & 0xFF) != 0;  // Godot 4.2 and newer
            var hasNormal = (format & FormatNormal) != 0;
            var hasTangent = (format & FormatTangent) != 0;
            var aabb = Floats(s.GetValueOrDefault("aabb"));
            var first = mesh.Positions.Count / 3;

            // Where each vertex's position and normal are.
            int posSize = compressed ? 8 : 12, normalSize = compressed ? (hasNormal ? 4 : 0) : (hasNormal ? 4 : 0) + (hasTangent ? 4 : 0);
            int posAt(int i) => newLayout ? i * posSize : i * (posSize + normalSize);
            int normalAt(int i) => newLayout ? n * posSize + i * normalSize : i * (posSize + normalSize) + posSize;
            var expected = newLayout ? n * (posSize + normalSize) : n * (posSize + normalSize);
            if (vertices.Length < expected) throw new InvalidDataException("a mesh's vertices don't fit its layout");
            if (compressed && aabb.Length < 6) throw new InvalidDataException("a compressed mesh without its bounds");
            var normals = hasNormal;
            for (var i = 0; i < n; ++i)
            {
                var at = posAt(i);
                if (compressed)
                {
                    for (var k = 0; k < 3; ++k)
                    {
                        var v = BinaryPrimitives.ReadUInt16LittleEndian(vertices.AsSpan(at + k * 2)) / 65535f;
                        mesh.Positions.Add(v * aabb[3 + k] + aabb[k]);
                    }
                }
                else
                {
                    for (var k = 0; k < 3; ++k) mesh.Positions.Add(BinaryPrimitives.ReadSingleLittleEndian(vertices.AsSpan(at + k * 4)));
                }
                if (normals)
                {
                    var o = normalAt(i);
                    var (x, y, z) = Octahedral(BinaryPrimitives.ReadUInt16LittleEndian(vertices.AsSpan(o)),
                                                BinaryPrimitives.ReadUInt16LittleEndian(vertices.AsSpan(o + 2)));
                    if (compressed)
                    {
                        // Compressed, the normal and tangent are one rotation: that octahedral axis, and
                        // an angle in the position's fourth value. The normal is the rotation's third row.
                        var w = BinaryPrimitives.ReadUInt16LittleEndian(vertices.AsSpan(at + 6)) / 65535f;
                        var angle = MathF.Abs(w * 2 - 1) * MathF.PI;
                        float c = MathF.Cos(angle), sn = MathF.Sin(angle), t = 1 - c;
                        (x, y, z) = (t * z * x - sn * y, t * z * y + sn * x, c + t * z * z);
                    }
                    mesh.Normals.Add(x);
                    mesh.Normals.Add(y);
                    mesh.Normals.Add(z);
                }
            }

            // Texture coordinates, after the colour in each vertex's attributes.
            var uvSize = compressed ? 4 : 8;
            var stride = ((format & FormatColor) != 0 ? 4 : 0) + ((format & FormatUv) != 0 ? uvSize : 0) +
                         ((format & FormatUv2) != 0 ? uvSize : 0);
            for (var c = 0; c < 4; ++c)
            {
                if ((format & (64L << c)) != 0) stride += CustomSizes[(format >> (13 + 3 * c)) & 7];
            }
            var uvScale = Floats(s.GetValueOrDefault("uv_scale"));
            var scaled = uvScale.Length >= 2 && (uvScale[0] != 0 || uvScale[1] != 0);
            var hasUv = (format & FormatUv) != 0 && attributes.Length == n * stride;
            for (var i = 0; i < n; ++i)
            {
                if (!hasUv)
                {
                    mesh.Uvs.Add(0);
                    mesh.Uvs.Add(0);
                    continue;
                }
                var at = i * stride + ((format & FormatColor) != 0 ? 4 : 0);
                float u, v;
                if (compressed)
                {
                    u = BinaryPrimitives.ReadUInt16LittleEndian(attributes.AsSpan(at)) / 65535f;
                    v = BinaryPrimitives.ReadUInt16LittleEndian(attributes.AsSpan(at + 2)) / 65535f;
                    if (scaled)
                    {
                        u = (u - 0.5f) * uvScale[0];
                        v = (v - 0.5f) * uvScale[1];
                    }
                }
                else
                {
                    u = BinaryPrimitives.ReadSingleLittleEndian(attributes.AsSpan(at));
                    v = BinaryPrimitives.ReadSingleLittleEndian(attributes.AsSpan(at + 4));
                }
                mesh.Uvs.Add(u);
                mesh.Uvs.Add(v);
            }
            if (!normals)
            {
                for (var i = 0; i < n; ++i) mesh.Normals.AddRange(new[] { 0f, 0f, 0f });
            }

            // Triangles: Godot's indices (16-bit up to 65536 vertices), or the vertices in order.
            var triangles = new List<int>();
            var indexData = s.GetValueOrDefault("index_data") as byte[];
            var indexCount = (int)Long(s.GetValueOrDefault("index_count"), 0);
            if ((format & FormatIndex) != 0 && indexData != null && indexCount > 0)
            {
                var wide = n > 65536;
                if (indexData.Length < indexCount * (wide ? 4 : 2)) throw new InvalidDataException("a mesh's indices are cut short");
                for (var i = 0; i < indexCount; ++i)
                {
                    var v = wide ? (int)BinaryPrimitives.ReadUInt32LittleEndian(indexData.AsSpan(i * 4))
                                 : BinaryPrimitives.ReadUInt16LittleEndian(indexData.AsSpan(i * 2));
                    if (v >= n) throw new InvalidDataException("a mesh's index is past its vertices");
                    triangles.Add(first + v);
                }
            }
            else
            {
                for (var i = 0; i < n; ++i) triangles.Add(first + i);
            }
            var name = s.GetValueOrDefault("name") as string;
            mesh.Groups.Add((string.IsNullOrEmpty(name) ? $"surface{index}" : name, triangles));
        }
        return mesh.Groups.Count == 0 ? null : mesh;
    }

    private static (float, float, float) Octahedral(ushort a, ushort b)
    {
        var x = a / 65535f * 2 - 1;
        var y = b / 65535f * 2 - 1;
        var z = 1 - Math.Abs(x) - Math.Abs(y);
        if (z < 0)
        {
            var ox = x;
            x = (1 - Math.Abs(y)) * (x >= 0 ? 1 : -1);
            y = (1 - Math.Abs(ox)) * (y >= 0 ? 1 : -1);
        }
        var length = MathF.Sqrt(x * x + y * y + z * z);
        return length > 0 ? (x / length, y / length, z / length) : (0, 1, 0);
    }

    // Godot's triangles face the viewer when clockwise; OBJ's when anticlockwise, so each is turned
    // round. A texture's top row is v = 0 in Godot and v = 1 in OBJ.
    public static void WriteObj(Mesh mesh, string path, string name)
    {
        var ci = CultureInfo.InvariantCulture;
        using var w = new StreamWriter(path, false, new UTF8Encoding(false), 1 << 16);
        w.WriteLine("# Dumped by MMOD from a Godot mesh");
        w.WriteLine($"o {name}");
        var count = mesh.Positions.Count / 3;
        for (var i = 0; i < count; ++i)
        {
            w.WriteLine(string.Format(ci, "v {0} {1} {2}", mesh.Positions[i * 3], mesh.Positions[i * 3 + 1], mesh.Positions[i * 3 + 2]));
        }
        for (var i = 0; i < count; ++i) w.WriteLine(string.Format(ci, "vt {0} {1}", mesh.Uvs[i * 2], 1 - mesh.Uvs[i * 2 + 1]));
        for (var i = 0; i < count; ++i)
        {
            w.WriteLine(string.Format(ci, "vn {0} {1} {2}", mesh.Normals[i * 3], mesh.Normals[i * 3 + 1], mesh.Normals[i * 3 + 2]));
        }
        foreach (var (group, t) in mesh.Groups)
        {
            w.WriteLine($"g {group}");
            for (var i = 0; i + 2 < t.Count; i += 3)
            {
                int a = t[i] + 1, b = t[i + 1] + 1, c = t[i + 2] + 1;
                w.WriteLine($"f {a}/{a}/{a} {c}/{c}/{c} {b}/{b}/{b}");
            }
        }
    }
}
