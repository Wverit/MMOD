// Unreal Engine games: the files in their containers, <Game>/Content/Paks:
//   .pak            Unreal 4 and 5 (versions 1-11): listed, and the files stored as they are or
//                   compressed with zlib/gzip copied out; Oodle (Epic's own, closed) can't be undone.
//   .utoc + .ucas   Unreal 5's IoStore: listed (names and sizes); what's in them is in the engine's
//                   own cooked form, not files as such, so nothing is copied out of them.
// A container whose list of files is encrypted (with the game's own key) is named and left alone.
// Only the game's files on disk are read.

using System.IO.Compression;
using System.Text;

namespace MMOD.Dump;

internal sealed class UnrealGame : GameFiles
{
    private readonly string root_;   // the folder with the game's folder (and Engine) in it
    private readonly List<string> containers_;

    private UnrealGame(string root, List<string> containers)
    {
        root_ = root;
        containers_ = containers;
    }

    public override string Description => "Unreal Engine";

    // The game's containers: under <folder>/<Game>/Content/Paks, picked as the game's top folder,
    // its <Game> folder, or the .exe's (<Game>/Binaries/Win64).
    public static UnrealGame? Find(string folder)
    {
        var dir = new DirectoryInfo(folder);
        var tops = new List<DirectoryInfo> { dir };
        if (dir.Parent != null) tops.Add(dir.Parent);  // (<Game> picked)
        if (dir.Parent?.Name.Equals("Binaries", StringComparison.OrdinalIgnoreCase) == true && dir.Parent.Parent?.Parent != null)
        {
            tops.Add(dir.Parent.Parent.Parent);
        }
        foreach (var top in tops)
        {
            var containers = new List<string>();
            try
            {
                foreach (var game in top.EnumerateDirectories())
                {
                    var paks = Path.Combine(game.FullName, "Content", "Paks");
                    if (!Directory.Exists(paks)) continue;
                    containers.AddRange(Directory.EnumerateFiles(paks, "*.pak", SearchOption.AllDirectories));
                    containers.AddRange(Directory.EnumerateFiles(paks, "*.utoc", SearchOption.AllDirectories));
                }
            }
            catch (Exception e) when (e is UnauthorizedAccessException || e is IOException)
            {
                continue;
            }
            if (containers.Count > 0)
            {
                containers.Sort(StringComparer.OrdinalIgnoreCase);
                return new UnrealGame(top.FullName, containers);
            }
        }
        return null;
    }

    public override void Dump(DumpJob job)
    {
        var lists = Path.Combine(job.Output, "Unreal file lists");
        Directory.CreateDirectory(lists);
        int encrypted = 0, oodle = 0, copied = 0, ioStore = 0;
        for (var i = 0; i < containers_.Count; ++i)
        {
            var path = containers_[i];
            var name = Path.GetRelativePath(root_, path);
            job.Log.Progress(i, containers_.Count, name);
            List<PakFile> files;
            try
            {
                files = path.EndsWith(".utoc", StringComparison.OrdinalIgnoreCase) ? IoStore.List(path) : Pak.List(path);
            }
            catch (EncryptedIndexException)
            {
                ++encrypted;
                job.Log.Note($"{name}: its list of files is encrypted (with the game's own key), so what's in it can't be read.");
                continue;
            }
            catch (Exception e) when (e is InvalidDataException || e is IOException || e is EndOfStreamException ||
                                      e is ArgumentOutOfRangeException || e is OverflowException)
            {
                // (global.utoc holds the engine's shared data, which has no file names.)
                if (!Path.GetFileName(path).Equals("global.utoc", StringComparison.OrdinalIgnoreCase)) job.Log.Note($"{name} couldn't be read: {e.Message}");
                continue;
            }
            // The list: size, how it's kept, path.
            var list = Path.Combine(lists, Names.Clean(Path.GetFileName(path)) + ".txt");
            var text = new StringBuilder();
            text.Append("# ").Append(name).Append(": ").Append(files.Count).Append(" files (size, how it's kept, path)\n");
            foreach (var f in files.OrderBy(f => f.Path, StringComparer.OrdinalIgnoreCase))
            {
                text.Append(f.Size).Append('\t').Append(f.How).Append('\t').Append(f.Path).Append('\n');
            }
            File.WriteAllText(list, text.ToString(), new UTF8Encoding(false));
            job.Log.Wrote("text", list);
            if (path.EndsWith(".utoc", StringComparison.OrdinalIgnoreCase))
            {
                ++ioStore;
                continue;
            }
            // The files that can be copied out.
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            foreach (var f in files)
            {
                if (f.Entry == null) continue;
                if (f.Entry.Encrypted) continue;
                if (!f.Entry.CanCopy)
                {
                    ++oodle;
                    continue;
                }
                var kind = KindOf(f.Path);
                if (!job.Wants(kind)) continue;
                var relative = SafePath(f.Path);
                if (relative == null) continue;
                var target = Path.Combine(job.Output, "Files", relative);
                if (!Program.IsInside(target, Path.Combine(job.Output, "Files"))) continue;
                try
                {
                    var bytes = Pak.Read(stream, f.Entry);
                    Directory.CreateDirectory(Path.GetDirectoryName(target)!);
                    File.WriteAllBytes(target, bytes);
                    job.Log.Wrote(kind, target);
                    job.Manifest.Add(job.Output, target, kind, DumpManifest.Put.None, new[] { name + "|" + f.Path });
                    ++copied;
                }
                catch (Exception e) when (e is InvalidDataException || e is IOException || e is EndOfStreamException)
                {
                    job.Log.Note($"{f.Path} (in {name}) couldn't be copied out: {e.Message}");
                }
            }
        }
        job.Log.Progress(containers_.Count, containers_.Count, "Unreal containers");
        if (oodle > 0)
        {
            job.Log.Note($"{oodle} files are compressed with Oodle (Epic's own, not open), which MMOD can't undo: they're listed but not copied out.");
        }
        if (ioStore > 0)
        {
            job.Log.Note("Unreal 5 IoStore containers (.utoc/.ucas) are listed only: what's in them is in the engine's own cooked form.");
        }
        if (encrypted > 0 && encrypted == containers_.Count(c => !Path.GetFileName(c).Equals("global.utoc", StringComparison.OrdinalIgnoreCase))) job.Log.Note("Every container's list of files is encrypted: nothing could be listed.");
        else if (copied == 0 && oodle == 0 && ioStore < containers_.Count) job.Log.Note("No files of the kinds asked for were found to copy out.");
    }

    private static string KindOf(string path)
    {
        switch (Path.GetExtension(path).ToLowerInvariant())
        {
            case ".ini": case ".json": case ".txt": case ".csv": case ".xml": case ".lua": case ".md": case ".cfg": case ".po":
            case ".locres": case ".uplugin": case ".uproject":
                return "text";
            case ".png": case ".jpg": case ".jpeg": case ".bmp": case ".tga": case ".dds":
                return "textures";
            case ".wav": case ".ogg": case ".mp3": case ".bnk": case ".wem": case ".bank": case ".fsb":
                return "audio";
            case ".fbx": case ".obj":
                return "models";
            default:
                return "other";
        }
    }

    // A path from a container as a relative path in the dump ("../../../Game/Content/x" ->
    // "Game/Content/x"); null for one that would leave it.
    private static string? SafePath(string path)
    {
        var parts = path.Replace('\\', '/').Split('/', StringSplitOptions.RemoveEmptyEntries)
                        .Where(p => p != "..").Select(Names.Clean).ToList();
        if (parts.Count == 0 || parts.Any(p => p == "." || p.Length == 0)) return null;
        return Path.Combine(parts.ToArray());
    }
}

// One file in a container: its path, its size as it is, how it's kept; Entry for a .pak's.
internal sealed record PakFile(string Path, long Size, string How, PakEntry? Entry);

internal sealed class EncryptedIndexException : Exception
{
}

internal sealed class PakEntry
{
    public long Offset;            // where its copy of the entry starts (the data follows it)
    public long Size;              // as stored
    public long UncompressedSize;
    public int Method;             // 0: stored as it is
    public string MethodName = "";
    public bool Encrypted;
    public uint BlockSize;
    public List<(long Start, long End)> Blocks = new();  // where each compressed block is (from the entry's start)
    public bool CanCopy => !Encrypted && (Method == 0 || MethodName is "zlib" or "gzip");
}

internal static class Pak
{
    private const uint Magic = 0x5A6F12E1;

    public static List<PakFile> List(string path)
    {
        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        using var r = new BinaryReader(stream, Encoding.UTF8, true);
        // The footer: found by its magic number near the end (its size depends on the version).
        var tail = (int)Math.Min(stream.Length, 512);
        stream.Position = stream.Length - tail;
        var end = r.ReadBytes(tail);
        var at = -1;
        for (var i = tail - 4; i >= 0 && at < 0; --i)
        {
            if (BitConverter.ToUInt32(end, i) != Magic || i + 28 > tail) continue;
            var v = BitConverter.ToInt32(end, i + 4);
            var off = BitConverter.ToInt64(end, i + 8);
            var size = BitConverter.ToInt64(end, i + 16);
            if (v >= 1 && v <= 12 && off >= 0 && size > 0 && off + size <= stream.Length) at = i;
        }
        if (at < 0) throw new InvalidDataException("it isn't an Unreal .pak (no footer found)");
        var version = BitConverter.ToInt32(end, at + 4);
        var indexOffset = BitConverter.ToInt64(end, at + 8);
        var indexSize = BitConverter.ToInt64(end, at + 16);
        if (version >= 4 && at >= 1 && end[at - 1] != 0) throw new EncryptedIndexException();
        // Compression methods by name (version 8 on), after the index's hash.
        var names = new List<string>();
        for (var p = at + 44; version >= 8 && p + 32 <= tail; p += 32)
        {
            var n = Encoding.ASCII.GetString(end, p, 32).TrimEnd('\0');
            if (n.Any(c => c < ' ' || c > '~')) break;
            names.Add(n.ToLowerInvariant());
        }
        stream.Position = indexOffset;
        var index = new BinaryReader(new MemoryStream(r.ReadBytes(checked((int)indexSize))));
        var mount = ReadString(index);
        var count = index.ReadInt32();
        var files = new List<PakFile>();
        if (version < 10)
        {
            for (var i = 0; i < count; ++i)
            {
                var name = ReadString(index);
                var entry = ReadEntry(index, version, names);
                files.Add(Describe(mount + name, entry));
            }
            return files;
        }
        index.ReadUInt64();  // the path hash's seed
        if (index.ReadInt32() != 0) index.ReadBytes(8 + 8 + 20);  // the path hash index (not needed)
        if (index.ReadInt32() == 0)
        {
            throw new InvalidDataException("it has no list of its files' names (only their hashes)");
        }
        var dirOffset = index.ReadInt64();
        var dirSize = index.ReadInt64();
        index.ReadBytes(20);
        var encoded = index.ReadBytes(index.ReadInt32());
        var loose = new List<PakEntry>();
        for (int i = 0, n = index.ReadInt32(); i < n; ++i) loose.Add(ReadEntry(index, version, names));
        stream.Position = dirOffset;
        var dirs = new BinaryReader(new MemoryStream(r.ReadBytes(checked((int)dirSize))));
        for (int d = 0, nd = dirs.ReadInt32(); d < nd; ++d)
        {
            var dir = ReadString(dirs);
            for (int f = 0, nf = dirs.ReadInt32(); f < nf; ++f)
            {
                var name = ReadString(dirs);
                var location = dirs.ReadInt32();
                PakEntry? entry = null;
                if (location >= 0 && location < encoded.Length) entry = DecodeEntry(encoded, location, names);
                else if (location < 0 && location != int.MinValue && -location - 1 < loose.Count) entry = loose[-location - 1];
                var full = mount + (dir == "/" ? "" : dir.TrimStart('/')) + name;
                files.Add(entry != null ? Describe(full, entry) : new PakFile(full, 0, "unknown", null));
            }
        }
        return files;
    }

    private static PakFile Describe(string path, PakEntry e)
    {
        var how = e.Method == 0 ? "stored" : e.MethodName.Length > 0 ? e.MethodName : $"method {e.Method}";
        if (e.Encrypted) how += ", encrypted";
        return new PakFile(path, e.UncompressedSize, how, e);
    }

    private static string MethodName(int method, int version, List<string> names)
    {
        if (method == 0) return "";
        if (version < 8) return method switch { 1 => "zlib", 2 => "gzip", 4 => "oodle", _ => "" };
        return method - 1 < names.Count ? names[method - 1] : "";
    }

    // An entry as the index and the data keep it (FPakEntry).
    private static PakEntry ReadEntry(BinaryReader r, int version, List<string> names)
    {
        var e = new PakEntry
        {
            Offset = r.ReadInt64(),
            Size = r.ReadInt64(),
            UncompressedSize = r.ReadInt64(),
        };
        e.Method = version < 8 ? r.ReadInt32() : (int)r.ReadUInt32();
        e.MethodName = MethodName(e.Method, version, names);
        if (version <= 1) r.ReadInt64();  // a timestamp
        r.ReadBytes(20);                  // the data's hash
        if (version >= 3)
        {
            if (e.Method != 0)
            {
                var blocks = r.ReadInt32();
                if (blocks < 0 || blocks > 1 << 24) throw new InvalidDataException("an entry's block count makes no sense");
                for (var b = 0; b < blocks; ++b) e.Blocks.Add((r.ReadInt64(), r.ReadInt64()));
                // (Before version 5 the blocks are where they are in the file.)
                if (version < 5) e.Blocks = e.Blocks.Select(b => (b.Item1 - e.Offset, b.Item2 - e.Offset)).ToList();
            }
            e.Encrypted = (r.ReadByte() & 1) != 0;
            e.BlockSize = r.ReadUInt32();
        }
        return e;
    }

    // Versions 10 and 11 keep most entries packed into bits (FPakFile::DecodePakEntry).
    private static PakEntry DecodeEntry(byte[] data, int at, List<string> names)
    {
        var r = new BinaryReader(new MemoryStream(data, at, data.Length - at));
        var value = r.ReadUInt32();
        var e = new PakEntry();
        e.BlockSize = (value & 0x3F) == 0x3F ? r.ReadUInt32() : (value & 0x3F) << 11;
        e.Method = (int)((value >> 23) & 0x3F);
        e.MethodName = MethodName(e.Method, 11, names);
        e.Offset = (value & (1u << 31)) != 0 ? r.ReadUInt32() : r.ReadInt64();
        e.UncompressedSize = (value & (1u << 30)) != 0 ? r.ReadUInt32() : r.ReadInt64();
        e.Size = e.Method != 0 ? ((value & (1u << 29)) != 0 ? r.ReadUInt32() : r.ReadInt64()) : e.UncompressedSize;
        e.Encrypted = (value & (1u << 22)) != 0;
        var blocks = (int)((value >> 6) & 0xFFFF);
        var header = HeaderSize(e.Method, blocks);
        if (blocks == 1 && !e.Encrypted)
        {
            e.Blocks.Add((header, header + e.Size));
        }
        else
        {
            var start = header;
            for (var b = 0; b < blocks; ++b)
            {
                var size = r.ReadUInt32();
                e.Blocks.Add((start, start + size));
                start += e.Encrypted ? (size + 15) & ~15L : size;
            }
        }
        return e;
    }

    // The size of the entry's copy in front of its data (versions 3 on, without the timestamp).
    private static long HeaderSize(int method, int blocks) => 8 + 8 + 8 + 4 + 20 + (method != 0 ? 4 + 16L * blocks : 0) + 1 + 4;

    // A file's bytes, as they were before they went in (stored, zlib or gzip).
    public static byte[] Read(Stream stream, PakEntry e)
    {
        if (e.UncompressedSize < 0 || e.UncompressedSize > int.MaxValue) throw new InvalidDataException("it's too big to copy out");
        var r = new BinaryReader(stream, Encoding.UTF8, true);
        if (e.Method == 0)
        {
            stream.Position = e.Offset + HeaderSize(0, 0);
            var bytes = r.ReadBytes((int)e.UncompressedSize);
            if (bytes.Length != e.UncompressedSize) throw new EndOfStreamException("the container ends before the file does");
            return bytes;
        }
        var output = new MemoryStream((int)e.UncompressedSize);
        foreach (var (start, stop) in e.Blocks)
        {
            if (stop < start || stop - start > 64 << 20) throw new InvalidDataException("a compressed block makes no sense");
            stream.Position = e.Offset + start;
            var block = r.ReadBytes((int)(stop - start));
            using Stream inflate = e.MethodName == "gzip"
                ? new GZipStream(new MemoryStream(block), CompressionMode.Decompress)
                : new ZLibStream(new MemoryStream(block), CompressionMode.Decompress);
            inflate.CopyTo(output);
        }
        if (output.Length != e.UncompressedSize) throw new InvalidDataException("it didn't come out at its own size");
        return output.ToArray();
    }

    // FString: a length, then that many characters with a 0 at the end (negative: UTF-16).
    public static string ReadString(BinaryReader r)
    {
        var length = r.ReadInt32();
        if (length == 0) return "";
        if (length > 0)
        {
            if (length > 1 << 16) throw new InvalidDataException("a name is too long");
            return Encoding.UTF8.GetString(r.ReadBytes(length)).TrimEnd('\0');
        }
        if (length < -(1 << 16)) throw new InvalidDataException("a name is too long");
        return Encoding.Unicode.GetString(r.ReadBytes(-length * 2)).TrimEnd('\0');
    }
}

// Unreal 5's IoStore table of contents (.utoc): its directory index names the chunks in the .ucas.
internal static class IoStore
{
    private static readonly byte[] Magic = Encoding.ASCII.GetBytes("-==--==--==--==-");

    public static List<PakFile> List(string path)
    {
        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        using var r = new BinaryReader(stream);
        if (!r.ReadBytes(16).SequenceEqual(Magic)) throw new InvalidDataException("it isn't an IoStore table of contents");
        var version = r.ReadByte();
        r.ReadBytes(3);
        var headerSize = r.ReadUInt32();
        var entries = r.ReadUInt32();
        var blockCount = r.ReadUInt32();
        var blockEntrySize = r.ReadUInt32();
        var methodCount = r.ReadUInt32();
        var methodLength = r.ReadUInt32();
        r.ReadUInt32();  // block size
        var dirIndexSize = r.ReadUInt32();
        r.ReadUInt32();  // partitions
        r.ReadUInt64();  // container ID
        r.ReadBytes(16); // encryption key's GUID
        var flags = r.ReadByte();
        r.ReadBytes(3);
        var seeds = r.ReadUInt32();
        r.ReadUInt64();  // partition size
        var withoutPerfectHash = r.ReadUInt32();
        const byte Compressed = 1, Encrypted = 2, Signed = 4, Indexed = 8;
        if ((flags & Indexed) == 0 || version < 2 || dirIndexSize == 0)
        {
            throw new InvalidDataException("it keeps no names for its contents (no directory index)");
        }
        if ((flags & Encrypted) != 0) throw new EncryptedIndexException();
        // The parts of the table, in order: chunk IDs, offsets and lengths, (perfect hash), blocks,
        // compression method names, (signatures), the directory index.
        stream.Position = headerSize + 12L * entries;
        var offsetLengths = r.ReadBytes(checked((int)(10 * entries)));
        long skip = 0;
        if (version >= 4) skip += 4L * seeds;
        if (version >= 5) skip += 4L * withoutPerfectHash;
        skip += (long)blockCount * blockEntrySize + (long)methodCount * methodLength;
        stream.Position += skip;
        if ((flags & Signed) != 0)
        {
            var hashSize = r.ReadInt32();
            stream.Position += 2L * hashSize + 20L * blockCount;
        }
        var index = new BinaryReader(new MemoryStream(r.ReadBytes(checked((int)dirIndexSize))));
        var mount = Pak.ReadString(index);
        var dirs = new (uint Name, uint Child, uint Sibling, uint File)[index.ReadInt32()];
        for (var i = 0; i < dirs.Length; ++i) dirs[i] = (index.ReadUInt32(), index.ReadUInt32(), index.ReadUInt32(), index.ReadUInt32());
        var fileEntries = new (uint Name, uint Next, uint Chunk)[index.ReadInt32()];
        for (var i = 0; i < fileEntries.Length; ++i) fileEntries[i] = (index.ReadUInt32(), index.ReadUInt32(), index.ReadUInt32());
        var strings = new string[index.ReadInt32()];
        for (var i = 0; i < strings.Length; ++i) strings[i] = Pak.ReadString(index);
        string Name(uint n) => n < strings.Length ? strings[n] : "?";
        long SizeOf(uint chunk)
        {
            if (chunk >= entries) return 0;
            long length = 0;
            for (var b = 0; b < 5; ++b) length = (length << 8) | offsetLengths[chunk * 10 + 5 + b];
            return length;
        }
        var how = (flags & Compressed) != 0 ? "IoStore (compressed)" : "IoStore";
        var files = new List<PakFile>();
        // Each folder's files, then its folders (walked without recursion: the index may be deep).
        var pending = new Stack<(uint Dir, string Path)>();
        if (dirs.Length > 0) pending.Push((0, mount));
        var seen = new HashSet<uint>();
        while (pending.Count > 0)
        {
            var (dir, prefix) = pending.Pop();
            if (dir >= dirs.Length || !seen.Add(dir)) continue;
            for (var f = dirs[dir].File; f != uint.MaxValue && f < fileEntries.Length && files.Count <= fileEntries.Length; f = fileEntries[f].Next)
            {
                files.Add(new PakFile(prefix + Name(fileEntries[f].Name), SizeOf(fileEntries[f].Chunk), how, null));
            }
            for (var c = dirs[dir].Child; c != uint.MaxValue && c < dirs.Length; c = dirs[c].Sibling)
            {
                if (seen.Contains(c)) break;
                pending.Push((c, prefix + Name(dirs[c].Name) + "/"));
            }
        }
        return files;
    }
}
