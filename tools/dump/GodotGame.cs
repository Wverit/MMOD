// A Godot game's pack, dumped: scripts as text (compiled ones decompiled; a C# game's assemblies,
// in the data_* folder next to it, as C# projects), textures as PNG (or the
// WebP the game has), sounds as OGG/WAV/MP3, 3D models as OBJ, text files as they are, and with
// "everything else", every file in the pack as it is. Files are named by the game's own paths: the .import and .remap files say which
// original file (e.g. art/player.png, player.gd) each imported or compiled one came from.

using System.Buffers.Binary;
using System.Security.Cryptography;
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
    private readonly HashSet<string> meshes_ = new();

    private static readonly string[] SoundExtensions = { ".oggvorbisstr", ".sample", ".mp3str" };
    private static readonly string[] ResourceExtensions = { ".oggvorbisstr", ".sample", ".mp3str", ".scn", ".res", ".mesh" };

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
            job.Log.Note("This is a Godot 3 game: its scripts, textures and text files are dumped, and with \"Fonts, videos " +
                         "and other files\" every file in its pack; its sounds and models can't be converted yet, and edited " +
                         "files can't be put back into a Godot 3 game yet.");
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

        job.Manifest.Pack = Path.GetRelativePath(job.Game, pack_.File);
        job.Manifest.PackSize = new FileInfo(pack_.File).Length;
        job.Manifest.PackSha256 = DumpManifest.Sha256Of(pack_.File);
        // Each source's imported files (a texture can have several, one per kind of graphics card).
        var inPack = pack_.Entries.Select(e => e.Path).ToHashSet();
        var imported = original.Where(p => inPack.Contains(p.Key))
                               .GroupBy(p => p.Value, StringComparer.OrdinalIgnoreCase)
                               .ToDictionary(g => g.Key, g => g.Select(p => p.Key).ToList(), StringComparer.OrdinalIgnoreCase);

        if (job.Wants("scripts")) CSharp(job);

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
                if (ext == ".gdc" && job.Wants("scripts"))
                {
                    var bytes = pack_.ReadFile(entry);
                    var text = pack_.FormatVersion < 2 ? GodotScript3.Decompile(bytes, pack_.EngineVersion) : GodotScript.Decompile(bytes);
                    var script = Path.ChangeExtension(source, ".gd");
                    Write(job, "scripts", "Scripts", script, Encoding.UTF8.GetBytes(text), DumpManifest.Put.Script, entry.Path, script);
                }
                else if (ext == ".gd" && job.Wants("scripts"))
                {
                    Write(job, "scripts", "Scripts", entry.Path, pack_.ReadFile(entry), DumpManifest.Put.Raw, entry.Path);
                }
                else if (ext == ".stex" && job.Wants("textures"))
                {
                    Texture3(job, entry, source);
                }
                else if (ext == ".ctex" && job.Wants("textures"))
                {
                    Texture(job, entry, source, imported.GetValueOrDefault(source) ?? new List<string> { entry.Path });
                }
                else if (ResourceExtensions.Contains(ext) && pack_.FormatVersion >= 2 &&
                         (job.Wants("audio") || job.Wants("models")))
                {
                    Media(job, entry, source, ext);
                }
                else if (TextExtensions.Contains(ext) && job.Wants("text"))
                {
                    Write(job, "text", "Text", entry.Path, pack_.ReadFile(entry), DumpManifest.Put.Raw, entry.Path);
                }
            }
            catch (Exception e)
            {
                var what = ext switch
                {
                    ".gdc" => "scripts",
                    ".ctex" or ".stex" => "textures",
                    ".oggvorbisstr" or ".sample" or ".mp3str" => "sounds",
                    ".scn" or ".res" or ".mesh" => "scenes and resources (models in them are missing)",
                    _ => "files",
                };
                failed_[what] = failed_.GetValueOrDefault(what) + 1;
                firstError_.TryAdd(what, $"{entry.Path}: {e.Message}");
            }
            // Everything, as it is in the pack.
            if (job.Wants("other") && ext is not (".import" or ".remap"))
            {
                try
                {
                    Write(job, "other", "Files", entry.Path, pack_.ReadFile(entry), DumpManifest.Put.Raw, entry.Path);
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
        foreach (var (what, count) in failed_)
        {
            job.Log.Note($"{count} {what} couldn't be converted (the first: {firstError_[what]}).");
        }
    }

    // `put` and `entry`: how it can go back into the game, and where (mmod-dump.json).
    private void Write(DumpJob job, string kind, string folder, string relative, byte[] bytes, string put, string entry,
                       string? source = null)
    {
        var path = names_.Take(Path.Combine(job.Output, folder), relative, Path.GetExtension(relative));
        File.WriteAllBytes(path, bytes);
        job.Log.Wrote(kind, path);
        // Nothing goes back into a Godot 3 game yet.
        job.Manifest.Add(job.Output, path, kind, pack_.FormatVersion < 2 ? DumpManifest.Put.None : put, new[] { entry }, source);
    }

    // ---- C# (Godot .NET games) ---------------------------------------------------------------------

    // Assemblies that come with Godot or .NET rather than the game.
    private static readonly string[] NotTheGames = { "GodotSharp", "GodotPlugins", "Godot." };

    // A Godot .NET game's code is in data_<name>_<platform>_<arch> next to it, as .NET assemblies.
    private void CSharp(DumpJob job)
    {
        var folder = Path.GetDirectoryName(Path.GetFullPath(pack_.File)) ?? ".";
        var data = Directory.EnumerateDirectories(folder, "data_*")
                            .Where(d => Directory.EnumerateFiles(d, "*.dll").Any())
                            .ToList();
        if (data.Count == 0) return;
        var assemblies = data.SelectMany(d => Directory.EnumerateFiles(d, "*.dll"))
                             .Where(f => job.AllAssemblies ||
                                         (UnityGame.IsGameAssembly(f) &&
                                          !NotTheGames.Any(p => Path.GetFileNameWithoutExtension(f).StartsWith(p, StringComparison.OrdinalIgnoreCase))))
                             .OrderBy(f => f, StringComparer.OrdinalIgnoreCase)
                             .ToList();
        // Native libraries (the .NET runtime's own) sit there too: only .NET assemblies are decompiled.
        assemblies = assemblies.Where(IsManaged).ToList();
        UnityGame.DecompileAll(job, assemblies, Path.GetDirectoryName(assemblies.FirstOrDefault() ?? data[0])!);
        if (assemblies.Count == 0) job.Log.Note("This Godot game has a .NET folder, but none of the game's own C# assemblies were found in it.");
    }

    private static bool IsManaged(string file)
    {
        try
        {
            using var stream = File.OpenRead(file);
            using var pe = new System.Reflection.PortableExecutable.PEReader(stream);
            return pe.HasMetadata;
        }
        catch (Exception)
        {
            return false;
        }
    }

    // ---- Sounds and models (Godot 4's binary resources) ------------------------------------------

    // A sound file's sound is named by the file it was imported from (sounds/shot.ogg); sounds and
    // meshes inside a scene by the scene and their own names. The same mesh in several scenes is
    // written once.
    private void Media(DumpJob job, GodotPack.Entry entry, string source, string ext)
    {
        var bytes = pack_.ReadFile(entry);
        if (!GodotResource.IsResource(bytes)) return;
        var file = GodotResource.Read(bytes);
        var name = Path.ChangeExtension(source, null);
        var soundFile = SoundExtensions.Contains(ext);
        // A mesh's shadow copy (its shape only) isn't a model of its own.
        var shadows = file.Resources.Select(r => file.Resolve(r.Props.GetValueOrDefault("shadow_mesh")))
                          .Where(r => r != null).ToHashSet();
        int sounds = 0, models = 0;
        foreach (var r in file.Resources)
        {
            var own = r.Props.GetValueOrDefault("resource_name") as string;
            if (r.Type.StartsWith("AudioStream") && job.Wants("audio"))
            {
                var sound = GodotMedia.Sound(file, r);
                if (sound == null) continue;
                ++sounds;
                var relative = soundFile && r == file.Resources[^1]
                    ? name
                    : $"{name}/{(string.IsNullOrEmpty(own) ? $"sound_{sounds}" : own)}";
                Write(job, "audio", "Audio", relative + sound.Value.Extension, sound.Value.Data, DumpManifest.Put.None, entry.Path);
            }
            else if (r.Type == "ArrayMesh" && job.Wants("models") && !shadows.Contains(r))
            {
                var mesh = GodotMedia.ReadMesh(r);
                if (mesh == null) continue;
                ++models;
                var shape = new byte[(mesh.Positions.Count + mesh.Uvs.Count) * 4];
                Buffer.BlockCopy(mesh.Positions.ToArray(), 0, shape, 0, mesh.Positions.Count * 4);
                Buffer.BlockCopy(mesh.Uvs.ToArray(), 0, shape, mesh.Positions.Count * 4, mesh.Uvs.Count * 4);
                var key = Convert.ToHexString(SHA256.HashData(shape.Concat(mesh.Groups.SelectMany(g => g.Triangles).SelectMany(BitConverter.GetBytes)).ToArray()));
                lock (meshes_)
                {
                    if (!meshes_.Add(key)) continue;
                }
                var path = names_.Take(Path.Combine(job.Output, "Models"),
                                       $"{name}/{(string.IsNullOrEmpty(own) ? $"mesh_{models}" : own)}", ".obj");
                GodotMedia.WriteObj(mesh, path, Path.GetFileNameWithoutExtension(path));
                job.Log.Wrote("models", path);
                job.Manifest.Add(job.Output, path, "models", DumpManifest.Put.None, new[] { entry.Path });
            }
        }
    }

    // ---- Textures (.ctex, Godot 4's CompressedTexture2D) ---------------------------------------

    // `variants`: every imported texture of the same source (all of them go back as the one edited).
    private void Texture(DumpJob job, GodotPack.Entry entry, string source, List<string> variants)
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
                // Godot puts "PNG " before a PNG file (Image::png_packer); a WebP is as it is.
                if (dataFormat == 1 && image.Length >= 4 && image.AsSpan(0, 4).SequenceEqual("PNG "u8)) image = image[4..];
                var path = names_.Take(Path.Combine(job.Output, "Textures"), name, dataFormat == 1 ? ".png" : ".webp");
                File.WriteAllBytes(path, image);
                job.Log.Wrote("textures", path);
                job.Manifest.Add(job.Output, path, "textures", DumpManifest.Put.Texture, variants);
                break;
            }
            case 0:  // the image's own data
            {
                var rgba = Decode(b.AsSpan(at).ToArray(), format, width, height);
                var path = names_.Take(Path.Combine(job.Output, "Textures"), name, ".png");
                Png.Write(path, rgba, width, height);
                job.Log.Wrote("textures", path);
                job.Manifest.Add(job.Output, path, "textures", DumpManifest.Put.Texture, variants);
                break;
            }
            default:
                throw new NotSupportedException("Basis Universal textures aren't supported");
        }
    }

    // ---- Textures (.stex, Godot 3's StreamTexture) ---------------------------------------------

    private void Texture3(DumpJob job, GodotPack.Entry entry, string source)
    {
        var b = pack_.ReadFile(entry);
        if (b.Length < 20 || Encoding.ASCII.GetString(b, 0, 4) != "GDST") throw new InvalidDataException("not a Godot 3 texture");
        var width = BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(4));
        var height = BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(8));
        var df = BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(16));
        var at = 20;
        var name = Path.ChangeExtension(source, null);
        // Converted ones can't go back into a Godot 3 game yet.
        if ((df & (3u << 20)) != 0)
        {
            // A PNG (FORMAT_BIT_PNG) or WebP file per mipmap; the first is the whole image.
            var png = (df & (1u << 20)) != 0;
            var size = BinaryPrimitives.ReadInt32LittleEndian(b.AsSpan(at + 4));
            var image = b.AsSpan(at + 8, size).ToArray();
            // Godot 3 puts "PNG " or "WEBP" before the file.
            if (image.Length >= 4 && (image.AsSpan(0, 4).SequenceEqual("PNG "u8) || image.AsSpan(0, 4).SequenceEqual("WEBP"u8))) image = image[4..];
            var path = names_.Take(Path.Combine(job.Output, "Textures"), name, png ? ".png" : ".webp");
            File.WriteAllBytes(path, image);
            job.Log.Wrote("textures", path);
            job.Manifest.Add(job.Output, path, "textures", DumpManifest.Put.None, new[] { entry.Path });
            return;
        }
        // The image's own data, in Godot 3's Image::Format (numbered as Godot 4's up to BC6H).
        var format = (int)(df & ((1u << 20) - 1));
        format = format switch
        {
            7 => throw new NotSupportedException("Godot 3 image format RGBA5551"),
            29 => 25,  // ETC
            34 => 30,  // ETC2_RGB8
            35 => 31,  // ETC2_RGBA8
            <= 24 => format,
            _ => throw new NotSupportedException($"Godot 3 image format {format}"),
        };
        var rgba = Decode(b.AsSpan(at).ToArray(), format, width, height);
        var written = names_.Take(Path.Combine(job.Output, "Textures"), name, ".png");
        Png.Write(written, rgba, width, height);
        job.Log.Wrote("textures", written);
        job.Manifest.Add(job.Output, written, "textures", DumpManifest.Put.None, new[] { entry.Path });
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
        if (format is 33 or 34)
        {
            // ETC2_RA_AS_RG and DXT5_RA_AS_RG: normal maps, compressed as ETC2 RGBA or DXT5 with green
            // moved into alpha (Image::convert_rg_to_ra_rgba8). Back as Godot does
            // (convert_ra_rgba8_to_rg), with blue made from the other two so it's a usual normal map.
            var rgba = Decode(data, format == 34 ? 19 : 31, width, height);
            for (var i = 0; i < pixels; ++i)
            {
                var x = rgba[i * 4] / 127.5 - 1;
                var y = rgba[i * 4 + 3] / 127.5 - 1;
                rgba[i * 4 + 1] = rgba[i * 4 + 3];
                rgba[i * 4 + 2] = (byte)Math.Round((Math.Sqrt(Math.Max(0, 1 - x * x - y * y)) + 1) * 127.5);
                rgba[i * 4 + 3] = 255;
            }
            return rgba;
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
