// Godot games: their files are in a pack (.pck next to the .exe, or inside the .exe at its end).
// Pack formats 1 (Godot 3), 2 (Godot 4.0-4.3) and 3 (Godot 4.4 and newer).

using System.Text;

namespace MMOD.Dump;

internal sealed class GodotPack
{
    public sealed record Entry(string Path, long Offset, long Size, bool Encrypted);

    public string File { get; }
    public int FormatVersion { get; private set; }
    public string EngineVersion { get; private set; } = "";
    public bool DirectoryEncrypted { get; private set; }
    public List<Entry> Entries { get; } = new();

    private GodotPack(string file) => File = file;

    // The pack in `file` (a .pck, or an .exe with one at its end), or null if there's none.
    public static GodotPack? Open(string file)
    {
        using var s = System.IO.File.OpenRead(file);
        using var r = new BinaryReader(s);
        long start;
        if (s.Length >= 4 && r.ReadUInt32() == Magic)
        {
            start = 0;
        }
        else
        {
            // Inside an .exe: ... pack, its size (8 bytes), "GDPC".
            if (s.Length < 16) return null;
            s.Position = s.Length - 4;
            if (r.ReadUInt32() != Magic) return null;
            s.Position = s.Length - 12;
            var size = r.ReadInt64();
            start = s.Length - 12 - size;
            if (start < 0) return null;
            s.Position = start;
            if (r.ReadUInt32() != Magic) return null;
        }
        var pack = new GodotPack(file);
        pack.Read(r, start);
        return pack;
    }

    private const uint Magic = 0x43504447;  // "GDPC"

    private void Read(BinaryReader r, long start)
    {
        FormatVersion = r.ReadInt32();
        EngineVersion = $"{r.ReadInt32()}.{r.ReadInt32()}.{r.ReadInt32()}";
        long fileBase = start;
        if (FormatVersion >= 2)
        {
            var flags = r.ReadUInt32();
            var base_ = r.ReadInt64();
            DirectoryEncrypted = (flags & 1) != 0;
            // Format 3 is always relative to the pack; format 2 when the flag says so.
            fileBase = FormatVersion >= 3 || (flags & 2) != 0 ? start + base_ : base_;
            if (FormatVersion >= 3)
            {
                var directory = r.ReadInt64();
                r.BaseStream.Position = start + directory;
            }
            else
            {
                r.BaseStream.Position += 16 * 4;  // reserved
            }
        }
        else
        {
            r.BaseStream.Position += 16 * 4;
        }
        if (DirectoryEncrypted) return;
        var count = r.ReadInt32();
        for (var i = 0; i < count; ++i)
        {
            var length = r.ReadInt32();
            var path = Encoding.UTF8.GetString(r.ReadBytes(length)).TrimEnd('\0');
            var offset = r.ReadInt64();
            var size = r.ReadInt64();
            r.ReadBytes(16);  // MD5
            var encrypted = false;
            if (FormatVersion >= 2)
            {
                var flags = r.ReadUInt32();
                encrypted = (flags & 1) != 0;
                if ((flags & 2) != 0) continue;  // a removed file
            }
            if (path.StartsWith("res://")) path = path[6..];
            Entries.Add(new Entry(path, (FormatVersion >= 2 ? fileBase : start) + offset, size, encrypted));
        }
    }

    public byte[] ReadFile(Entry entry)
    {
        using var s = System.IO.File.OpenRead(File);
        s.Position = entry.Offset;
        var bytes = new byte[entry.Size];
        s.ReadExactly(bytes);
        return bytes;
    }
}
