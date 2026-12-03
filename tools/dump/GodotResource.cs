// Godot 4's binary resources (.res, .scn, .oggvorbisstr, .sample, .mp3str, .mesh): "RSRC", or
// "RSCC" when compressed (FileAccessCompressed, zstd). Read into each internal resource's type and
// properties, as resource_format_binary.cpp writes them.

using System.Buffers.Binary;
using System.Text;

namespace MMOD.Dump;

internal sealed class GodotResource
{
    public sealed record Internal(string Path, string Type, Dictionary<string, object?> Props);
    // A property pointing at another resource in the same file (by its place in Resources), or at
    // one in another file.
    public sealed record Ref(int Index);
    public sealed record ExternalRef(int Index);

    public string Type { get; private set; } = "";
    public int Format { get; private set; }
    public List<Internal> Resources { get; } = new();
    public List<(string Type, string Path)> External { get; } = new();

    public Internal? Resolve(object? value)
    {
        if (value is not Ref r) return null;
        // Godot 4 points at a part by its place in the list; older files by its number ("local://<n>").
        if (namedIds_) return r.Index >= 0 && r.Index < Resources.Count ? Resources[r.Index] : null;
        return Resources.FirstOrDefault(x => x.Path == $"local://{r.Index}");
    }

    public static bool IsResource(byte[] data) =>
        data.Length >= 4 && (data.AsSpan(0, 4).SequenceEqual("RSRC"u8) || data.AsSpan(0, 4).SequenceEqual("RSCC"u8));

    public static GodotResource Read(byte[] data)
    {
        var r = new GodotResource();
        // A compressed one's contents go on from where "RSRC" would be.
        if (data.AsSpan(0, 4).SequenceEqual("RSCC"u8)) r.Parse(Uncompress(data), 0);
        else if (data.AsSpan(0, 4).SequenceEqual("RSRC"u8)) r.Parse(data, 4);
        else throw new InvalidDataException("not a Godot resource");
        return r;
    }

    // FileAccessCompressed: "RSCC", mode, block size, total size, each block's compressed size, the blocks.
    private static byte[] Uncompress(byte[] data)
    {
        var mode = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(4));
        var block = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(8));
        var total = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(12));
        if (mode != 2) throw new NotSupportedException($"compressed with Godot's mode {mode} (only zstd is supported)");
        if (block == 0 || total > 1u << 30) throw new InvalidDataException("bad compressed resource");
        var blocks = (int)((total + block - 1) / block);
        var at = 16 + 4 * blocks;
        var output = new byte[total];
        var written = 0;
        using var z = new ZstdSharp.Decompressor();
        for (var i = 0; i < blocks; ++i)
        {
            var size = (int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(16 + 4 * i));
            var expected = (int)Math.Min(block, total - (uint)written);
            var n = z.Unwrap(data.AsSpan(at, size), output.AsSpan(written, expected));
            if (n != expected) throw new InvalidDataException("a compressed resource didn't unpack to its size");
            written += n;
            at += size;
        }
        return output;
    }

    private byte[] d_ = Array.Empty<byte>();
    private int p_;
    private bool real64_;
    private List<string> strings_ = new();
    private bool namedIds_;

    private uint U32() { var v = BinaryPrimitives.ReadUInt32LittleEndian(d_.AsSpan(p_)); p_ += 4; return v; }
    private ulong U64() { var v = BinaryPrimitives.ReadUInt64LittleEndian(d_.AsSpan(p_)); p_ += 8; return v; }
    private float F32() { var v = BinaryPrimitives.ReadSingleLittleEndian(d_.AsSpan(p_)); p_ += 4; return v; }
    private double F64() { var v = BinaryPrimitives.ReadDoubleLittleEndian(d_.AsSpan(p_)); p_ += 8; return v; }
    private float Real() => real64_ ? (float)F64() : F32();
    private byte[] Take(long n)
    {
        if (n < 0 || p_ + n > d_.Length) throw new InvalidDataException("a resource runs past its end");
        var v = d_.AsSpan(p_, (int)n).ToArray();
        p_ += (int)n;
        return v;
    }
    private string Text()
    {
        var n = U32();
        var bytes = Take(n);
        var len = Array.IndexOf(bytes, (byte)0);
        return Encoding.UTF8.GetString(bytes, 0, len < 0 ? bytes.Length : len);
    }
    private string Name()
    {
        var i = U32();
        if ((i & 0x80000000) != 0)
        {
            var bytes = Take(i & 0x7FFFFFFF);
            return Encoding.UTF8.GetString(bytes).TrimEnd('\0');
        }
        return i < strings_.Count ? strings_[(int)i] : throw new InvalidDataException("a resource names a missing string");
    }

    private void Parse(byte[] data, int start)
    {
        d_ = data;
        p_ = start;
        if (U32() != 0) throw new NotSupportedException("a big-endian resource");
        real64_ = U32() != 0;
        var major = U32();
        U32();  // minor
        Format = (int)U32();
        if (major < 4 || Format < 4) throw new NotSupportedException("a Godot 3 resource");
        Type = Text();
        U64();  // where the import metadata is
        var flags = U32();
        namedIds_ = (flags & 1) != 0;
        var uids = (flags & 2) != 0;
        U64();  // the resource's uid (or nothing)
        if ((flags & 4) != 0) Text();  // its script's class
        p_ += 11 * 4;  // reserved
        var count = U32();
        for (var i = 0; i < count; ++i) strings_.Add(Text());
        count = U32();
        for (var i = 0; i < count; ++i)
        {
            var type = Text();
            var path = Text();
            if (uids) U64();
            External.Add((type, path));
        }
        count = U32();
        var offsets = new List<(string Path, long Offset)>();
        for (var i = 0; i < count; ++i)
        {
            var path = Text();
            offsets.Add((path, (long)U64()));
        }
        foreach (var (path, offset) in offsets)
        {
            if (offset < 0 || offset >= d_.Length) throw new InvalidDataException("a resource's part is past its end");
            p_ = (int)offset;
            var type = Text();
            var props = new Dictionary<string, object?>();
            var n = U32();
            for (var i = 0; i < n; ++i)
            {
                var name = Name();
                props[name] = Value(0);
            }
            Resources.Add(new Internal(path, type, props));
        }
    }

    private float[] Reals(int n)
    {
        var v = new float[n];
        for (var i = 0; i < n; ++i) v[i] = Real();
        return v;
    }

    private object? Value(int depth)
    {
        if (depth > 64) throw new InvalidDataException("a resource nests too deeply");
        var t = U32();
        switch (t)
        {
            case 1: return null;
            case 2: return U32() != 0;
            case 3: return (long)(int)U32();
            case 40: return (long)U64();
            case 4: return (double)Real();
            case 41: return F64();
            case 5:
            case 44: return Text();
            case 10: return Reals(2);   // Vector2
            case 11: return Reals(4);   // Rect2
            case 12: return Reals(3);   // Vector3
            case 13: return Reals(4);   // Plane
            case 14: return Reals(4);   // Quaternion
            case 15: return Reals(6);   // AABB
            case 16: return Reals(9);   // Basis
            case 17: return Reals(12);  // Transform3D
            case 18: return Reals(6);   // Transform2D
            case 50: return Reals(4);   // Vector4
            case 52: return Reals(16);  // Projection
            case 20: return new[] { F32(), F32(), F32(), F32() };  // Color
            case 45: return new[] { (int)U32(), (int)U32() };
            case 46: return new[] { (int)U32(), (int)U32(), (int)U32(), (int)U32() };
            case 47: return new[] { (int)U32(), (int)U32(), (int)U32() };
            case 51: return new[] { (int)U32(), (int)U32(), (int)U32(), (int)U32() };
            case 22:  // NodePath
            {
                var names = BinaryPrimitives.ReadUInt16LittleEndian(d_.AsSpan(p_));
                var subnames = BinaryPrimitives.ReadUInt16LittleEndian(d_.AsSpan(p_ + 2)) & 0x7FFF;
                p_ += 4;
                var parts = new List<string>();
                for (var i = 0; i < names + subnames; ++i) parts.Add(Name());
                return string.Join('/', parts);
            }
            case 23: U32(); return null;  // RID
            case 24:  // a resource
                switch (U32())
                {
                    case 0: return null;
                    case 1: Text(); Text(); return null;  // an old-style outside path
                    case 2:
                    {
                        return new Ref((int)U32());
                    }
                    case 3: return new ExternalRef((int)U32());
                    default: throw new InvalidDataException("an unknown kind of resource reference");
                }
            case 26:  // Dictionary
            {
                var n = U32() & 0x7FFFFFFF;
                var dict = new Dictionary<string, object?>();
                for (var i = 0; i < n; ++i)
                {
                    var key = Value(depth + 1);
                    dict[key?.ToString() ?? ""] = Value(depth + 1);
                }
                return dict;
            }
            case 30:  // Array
            {
                var n = U32() & 0x7FFFFFFF;
                var list = new List<object?>();
                for (var i = 0; i < n; ++i) list.Add(Value(depth + 1));
                return list;
            }
            case 31:  // PackedByteArray
            {
                var n = U32();
                var bytes = Take(n);
                p_ += (int)((4 - n % 4) % 4);
                return bytes;
            }
            case 32: { var n = U32(); var v = new int[n]; for (var i = 0; i < n; ++i) v[i] = (int)U32(); return v; }
            case 48: { var n = U32(); var v = new long[n]; for (var i = 0; i < n; ++i) v[i] = (long)U64(); return v; }
            case 33: { var n = U32(); var v = new float[n]; for (var i = 0; i < n; ++i) v[i] = F32(); return v; }
            case 49: { var n = U32(); var v = new double[n]; for (var i = 0; i < n; ++i) v[i] = F64(); return v; }
            case 34: { var n = U32(); var v = new string[n]; for (var i = 0; i < n; ++i) v[i] = Text(); return v; }
            case 35: return Reals(checked((int)U32() * 3));  // PackedVector3Array
            case 37: return Reals(checked((int)U32() * 2));  // PackedVector2Array
            case 53: return Reals(checked((int)U32() * 4));  // PackedVector4Array
            case 36: { var n = checked((int)U32() * 4); var v = new float[n]; for (var i = 0; i < n; ++i) v[i] = F32(); return v; }
            case 42:
            case 43: return null;  // Callable, Signal: nothing stored
            default: throw new NotSupportedException($"Godot resource value type {t}");
        }
    }
}
