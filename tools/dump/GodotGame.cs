// A Godot game's pack, dumped: scripts as text (compiled ones decompiled), textures as PNG (or the
// WebP the game has), text files as they are, and with "everything else", every file in the pack
// as it is. Files are named by the game's own paths: the .import and .remap files say which
// original file (e.g. art/player.png, player.gd) each imported or compiled one came from.

using System.Buffers.Binary;
using System.Text;
using System.Text.RegularExpressions;
using AssetsTools.NET.Texture;

namespace MMOD.Dump;

internal sealed class GodotGame : GameFiles
{
    private readonly GodotPack pack_;
    private readonly Names names_ = new();
    private readonly Dictionary<string, int> failed_ = new();
    private readonly Dictionary<string, string> firstError_ = new();

    public GodotGame(GodotPack pack) => pack_ = pack;

    public override string Description => $"Godot {pack_.EngineVersion}";

    private static readonly string[] TextExtensions =
    {
        ".json", ".txt", ".cfg", ".csv", ".tres", ".tscn", ".gdshader", ".gdshaderinc", ".md", ".xml", ".ini", ".yaml", ".yml",
    };

    public override void Dump(DumpJob job)
    {
        if (pack_.DirectoryEncrypted)
        {
            job.Log.Note("This game's pack is encrypted, so its files can't be read.");
            return;
        }
        if (pack_.FormatVersion < 2)
        {
            job.Log.Note("This is a Godot 3 game: its text files, and with \"Fonts, videos and other files\" every file in " +
                         "its pack, are copied; its compiled scripts and textures can't be converted yet.");
        }
        // Where each imported or compiled file came from.
        var original = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var pathLine = new Regex("^path(\\.[a-z0-9_]+)?=\"res://([^\"]+)\"", RegexOptions.Multiline);
        foreach (var entry in pack_.Entries)
        {
            if (!entry.Path.EndsWith(".import") && !entry.Path.EndsWith(".remap")) continue;
            if (entry.Encrypted || entry.Size > 1 << 20) continue;
            var text = Encoding.UTF8.GetString(pack_.ReadFile(entry));
            foreach (Match m in pathLine.Matches(text)) original.TryAdd(m.Groups[2].Value, entry.Path[..entry.Path.LastIndexOf('.')]);
        }

        var encrypted = 0;
        var entries = pack_.Entries;
        for (var i = 0; i < entries.Count; ++i)
        {
            var entry = entries[i];
            if (i % 50 == 0) job.Log.Progress(i, entries.Count, $"Pack: {entry.Path}");
            if (entry.Encrypted)
            {
                ++encrypted;
                continue;
            }
            var ext = Path.GetExtension(entry.Path).ToLowerInvariant();
            var source = original.GetValueOrDefault(entry.Path, entry.Path);
            try
            {
                if (ext == ".gdc" && job.Wants("scripts") && pack_.FormatVersion >= 2)
                {
                    var text = GodotScript.Decompile(pack_.ReadFile(entry));
                    Write(job, "scripts", "Scripts", Path.ChangeExtension(source, ".gd"), Encoding.UTF8.GetBytes(text));
                }
                else if (ext == ".gd" && job.Wants("scripts"))
                {
                    Write(job, "scripts", "Scripts", entry.Path, pack_.ReadFile(entry));
                }
                else if (ext == ".ctex" && job.Wants("textures"))
                {
                    Texture(job, entry, source);
                }
                else if (TextExtensions.Contains(ext) && job.Wants("text"))
                {
                    Write(job, "text", "Text", entry.Path, pack_.ReadFile(entry));
                }
            }
            catch (Exception e)
            {
                var what = ext switch { ".gdc" => "scripts", ".ctex" => "textures", _ => "files" };
                failed_[what] = failed_.GetValueOrDefault(what) + 1;
                firstError_.TryAdd(what, $"{entry.Path}: {e.Message}");
            }
            // Everything, as it is in the pack.
            if (job.Wants("other") && ext is not (".import" or ".remap"))
            {
                try
                {
                    Write(job, "other", "Files", entry.Path, pack_.ReadFile(entry));
                }
                catch (IOException e)
                {
                    failed_["files"] = failed_.GetValueOrDefault("files") + 1;
                    firstError_.TryAdd("files", $"{entry.Path}: {e.Message}");
                }
            }
        }
        job.Log.Progress(entries.Count, entries.Count, "Pack");
        if (encrypted > 0) job.Log.Note($"{encrypted} files in the pack are encrypted and were left out.");
        if (job.Wants("audio") || job.Wants("models"))
        {
            job.Log.Note("Godot games' sounds and 3D models aren't converted yet; with \"Fonts, videos and other files\" " +
                         "ticked, their files are copied as they are (into Files).");
        }
        foreach (var (what, count) in failed_)
        {
            job.Log.Note($"{count} {what} couldn't be converted (the first: {firstError_[what]}).");
        }
    }

    private void Write(DumpJob job, string kind, string folder, string relative, byte[] bytes)
    {
        var path = names_.Take(Path.Combine(job.Output, folder), relative, Path.GetExtension(relative));
        File.WriteAllBytes(path, bytes);
        job.Log.Wrote(kind, path);
    }

    // ---- Textures (.ctex, Godot 4's CompressedTexture2D) ---------------------------------------

    private void Texture(DumpJob job, GodotPack.Entry entry, string source)
    {
        var b = pack_.ReadFile(entry);
        if (b.Length < 56 || Encoding.ASCII.GetString(b, 0, 4) != "GST2") throw new InvalidDataException("not a Godot 4 texture");
        var at = 36;  // after the header: magic, version, size, flags, mipmap limit, 3 reserved
        var dataFormat = BinaryPrimitives.ReadInt32LittleEndian(b.AsSpan(at));
        var width = BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(at + 4));
        var height = BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(at + 6));
        var format = BinaryPrimitives.ReadInt32LittleEndian(b.AsSpan(at + 12));
        at += 16;
        var name = Path.ChangeExtension(source, null);
        switch (dataFormat)
        {
            case 1:  // PNG
            case 2:  // WebP
            {
                var size = BinaryPrimitives.ReadInt32LittleEndian(b.AsSpan(at));
                var image = b.AsSpan(at + 4, size).ToArray();
                Write(job, "textures", "Textures", name + (dataFormat == 1 ? ".png" : ".webp"), image);
                break;
            }
            case 0:  // the image's own data
            {
                var rgba = Decode(b.AsSpan(at).ToArray(), format, width, height);
                var path = names_.Take(Path.Combine(job.Output, "Textures"), name, ".png");
                Png.Write(path, rgba, width, height);
                job.Log.Wrote("textures", path);
                break;
            }
            default:
                throw new NotSupportedException("Basis Universal textures aren't supported");
        }
    }

    // Godot's Image formats on PC, decoded to RGBA (top row first, as Godot keeps them).
    private static byte[] Decode(byte[] data, int format, int width, int height)
    {
        var pixels = width * height;
        switch (format)
        {
            case 0:  // L8
            case 1:  // LA8
            {
                var step = format == 0 ? 1 : 2;
                var rgba = new byte[pixels * 4];
                for (var i = 0; i < pixels; ++i)
                {
                    var l = data[i * step];
                    rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = l;
                    rgba[i * 4 + 3] = format == 0 ? (byte)255 : data[i * 2 + 1];
                }
                return rgba;
            }
        }
        var unity = format switch
        {
            2 => TextureFormat.R8,
            3 => TextureFormat.RG16,
            4 => TextureFormat.RGB24,
            5 => TextureFormat.RGBA32,
            6 => TextureFormat.RGBA4444,
            7 => TextureFormat.RGB565,
            11 => TextureFormat.RGBAFloat,
            15 => TextureFormat.RGBAHalf,
            17 => TextureFormat.DXT1,
            18 => TextureFormat.DXT3,
            19 => TextureFormat.DXT5,
            20 => TextureFormat.BC4,
            21 => TextureFormat.BC5,
            22 => TextureFormat.BC7,
            23 or 24 => TextureFormat.BC6H,
            25 => TextureFormat.ETC_RGB4,
            30 => TextureFormat.ETC2_RGB4,
            31 => TextureFormat.ETC2_RGBA8,
            _ => throw new NotSupportedException($"Godot image format {format}"),
        };
        var decoded = TextureFile.DecodeManagedData(data, unity, width, height, false, null);
        if (decoded == null || decoded.Length < pixels * 4) throw new InvalidDataException($"Godot image format {format} didn't decode");
        return decoded;
    }
}
