// Writing a Godot pack again with some of its files changed (for putting edited files back into a
// game). Only standalone .pck files of pack formats 2, 3 and 4 (Godot 4) with nothing encrypted
// are written; every file not changed keeps its path, MD5 and flags exactly as they were. The layout
// is Godot's own (core/io/file_access_pack.cpp): format 2 has the directory right after the header,
// formats 3 and 4 have the files first and the directory at the end, where the header says.

using System.Security.Cryptography;
using System.Text;

namespace MMOD.Dump;

internal sealed class GodotPackWriter
{
    private const uint Magic = 0x43504447;      // "GDPC"
    private const uint RelativeFileBase = 1 << 1;
    private const int Alignment = 32;           // as Godot's PCKPacker

    private sealed class RawEntry
    {
        public byte[] PathBytes = Array.Empty<byte>();  // as stored (padded with zeros)
        public string Path = "";                        // without res://
        public long Offset;                             // in the source pack, absolute
        public long Size;
        public byte[] Md5 = new byte[16];
        public uint Flags;
        public byte[]? NewData;                         // replaced
    }

    private readonly string source_;
    private int format_;
    private byte[] version_ = Array.Empty<byte>();   // engine major, minor, patch (12 bytes)
    private uint flags_;
    private byte[] reserved_ = new byte[16 * 4];
    private readonly List<RawEntry> entries_ = new();
    private bool resPrefix_ = true;

    // Reads `pack` (a standalone .pck). Throws, saying why, for packs that can't be written again.
    public GodotPackWriter(string pack)
    {
        source_ = pack;
        using var s = File.OpenRead(pack);
        using var r = new BinaryReader(s);
        if (s.Length < 4 || r.ReadUInt32() != Magic)
        {
            throw new NotSupportedException("The game's pack is inside its .exe; MMOD can only put files back into a separate .pck file.");
        }
        format_ = r.ReadInt32();
        if (format_ < 2 || format_ > 4)
        {
            throw new NotSupportedException(format_ == 1
                ? "This is a Godot 3 game; MMOD can only put files back into Godot 4 games' packs."
                : $"The game's pack is of a newer kind (format {format_}) than MMOD knows.");
        }
        version_ = r.ReadBytes(12);
        flags_ = r.ReadUInt32();
        if ((flags_ & ~RelativeFileBase) != 0)
        {
            throw new NotSupportedException((flags_ & 1) != 0
                ? "The game's pack is encrypted, so files can't be put back into it."
                : "The game's pack is of a kind MMOD can't write (it has settings MMOD doesn't know).");
        }
        var fileBase = r.ReadInt64();
        // (Relative to the pack or not, it's the same here: a standalone pack starts at 0.)
        if (format_ >= 3)
        {
            var directory = r.ReadInt64();
            reserved_ = r.ReadBytes(16 * 4);
            s.Position = directory;
        }
        else
        {
            reserved_ = r.ReadBytes(16 * 4);
        }
        var count = r.ReadInt32();
        if (count < 0 || count > 10_000_000) throw new InvalidDataException("The game's pack doesn't look right (its list of files is damaged).");
        for (var i = 0; i < count; ++i)
        {
            var e = new RawEntry();
            var length = r.ReadInt32();
            e.PathBytes = r.ReadBytes(length);
            var path = Encoding.UTF8.GetString(e.PathBytes).TrimEnd('\0');
            if (i == 0) resPrefix_ = path.StartsWith("res://");
            e.Path = path.StartsWith("res://") ? path[6..] : path;
            e.Offset = fileBase + r.ReadInt64();
            e.Size = r.ReadInt64();
            e.Md5 = r.ReadBytes(16);
            e.Flags = r.ReadUInt32();
            if (e.Flags != 0)
            {
                throw new NotSupportedException((e.Flags & 1) != 0
                    ? "Some of the game's files are encrypted, so files can't be put back into its pack."
                    : "The game's pack is of a kind MMOD can't write (it removes or patches files of another pack).");
            }
            if (e.Offset < 0 || e.Size < 0 || e.Offset + e.Size > s.Length) throw new InvalidDataException($"The game's pack doesn't look right ({e.Path} is outside it).");
            entries_.Add(e);
        }
    }

    public bool Has(string path) => entries_.Any(e => e.Path == path);

    public void Replace(string path, byte[] data)
    {
        var e = entries_.FirstOrDefault(x => x.Path == path) ?? throw new KeyNotFoundException($"{path} isn't in the game's pack.");
        e.NewData = data;
    }

    // Adds a file (or replaces it, if the pack has one at that path).
    public void Add(string path, byte[] data)
    {
        if (Has(path))
        {
            Replace(path, data);
            return;
        }
        var full = Encoding.UTF8.GetBytes((resPrefix_ ? "res://" : "") + path);
        var padded = new byte[(full.Length + 3) / 4 * 4];
        full.CopyTo(padded, 0);
        entries_.Add(new RawEntry { PathBytes = padded, Path = path, NewData = data });
    }

    public void Remove(string path) => entries_.RemoveAll(e => e.Path == path);

    // A file as it is in the source pack.
    public byte[] Read(string path)
    {
        var e = entries_.FirstOrDefault(x => x.Path == path) ?? throw new KeyNotFoundException($"{path} isn't in the game's pack.");
        using var s = File.OpenRead(source_);
        s.Position = e.Offset;
        var bytes = new byte[e.Size];
        s.ReadExactly(bytes);
        return bytes;
    }

    // Reads `written` back (as MMOD-Dump reads packs) and throws if it isn't what was meant: the same
    // files, the same sizes, and the changed ones as they should be.
    public void Check(string written)
    {
        var pack = GodotPack.Open(written) ?? throw new InvalidDataException("The new pack can't be read back.");
        if (pack.Entries.Count != entries_.Count) throw new InvalidDataException("The new pack doesn't have the files it should.");
        for (var i = 0; i < entries_.Count; ++i)
        {
            var want = entries_[i];
            var got = pack.Entries[i];
            if (got.Path != want.Path || got.Size != (want.NewData?.LongLength ?? want.Size))
            {
                throw new InvalidDataException($"The new pack's {want.Path} isn't right.");
            }
            if (want.NewData != null && !pack.ReadFile(got).AsSpan().SequenceEqual(want.NewData))
            {
                throw new InvalidDataException($"The new pack's {want.Path} didn't come out as it should.");
            }
        }
    }

    // Writes the pack to `target`.
    public void Write(string target)
    {
        using var input = File.OpenRead(source_);
        using var output = new FileStream(target, FileMode.Create, FileAccess.Write);
        using var w = new BinaryWriter(output);
        var directorySize = 4 + entries_.Sum(e => 4L + e.PathBytes.Length + 8 + 8 + 16 + 4);

        w.Write(Magic);
        w.Write(format_);
        w.Write(version_);
        w.Write(flags_);  // as found (a standalone pack starts at 0, so offsets are the same either way)
        var headerSize = 4 + 4 + 12 + 4 + 8 + (format_ >= 3 ? 8 : 0) + 16 * 4;
        long fileBase = format_ >= 3 ? Align(headerSize) : Align(headerSize + directorySize);
        w.Write(fileBase);
        var directoryAt = output.Position;
        if (format_ >= 3) w.Write(0L);  // filled in below
        w.Write(reserved_);
        if (format_ == 2) WriteDirectory(w, fileBase, offsets: null);  // sizes only for now; written again below

        Pad(w, fileBase);
        var offsets = new long[entries_.Count];
        var buffer = new byte[1 << 20];
        for (var i = 0; i < entries_.Count; ++i)
        {
            var e = entries_[i];
            offsets[i] = output.Position - fileBase;
            if (e.NewData != null)
            {
                w.Write(e.NewData);
            }
            else
            {
                input.Position = e.Offset;
                for (var left = e.Size; left > 0;)
                {
                    var n = input.Read(buffer, 0, (int)Math.Min(buffer.Length, left));
                    if (n <= 0) throw new EndOfStreamException($"The game's pack ended inside {e.Path}.");
                    w.Write(buffer, 0, n);
                    left -= n;
                }
            }
            Pad(w, Align(output.Position));
        }
        if (format_ >= 3)
        {
            var directory = output.Position;
            WriteDirectory(w, fileBase, offsets);
            output.Position = directoryAt;
            w.Write(directory);
        }
        else
        {
            output.Position = headerSize;
            WriteDirectory(w, fileBase, offsets);
        }
    }

    private void WriteDirectory(BinaryWriter w, long fileBase, long[]? offsets)
    {
        w.Write(entries_.Count);
        for (var i = 0; i < entries_.Count; ++i)
        {
            var e = entries_[i];
            w.Write(e.PathBytes.Length);
            w.Write(e.PathBytes);
            w.Write(offsets?[i] ?? 0L);
            w.Write(e.NewData != null ? (long)e.NewData.Length : e.Size);
            w.Write(e.NewData != null ? MD5.HashData(e.NewData) : e.Md5);
            w.Write(e.Flags);
        }
    }

    private static long Align(long n) => (n + Alignment - 1) / Alignment * Alignment;

    private static void Pad(BinaryWriter w, long to)
    {
        while (w.BaseStream.Position < to) w.Write((byte)0);
    }
}
