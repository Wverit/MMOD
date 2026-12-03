// A Unity game's assets (in <Name>_Data: .assets files, and asset bundles such as Addressables in
// StreamingAssets), read with AssetsTools.NET (MIT): textures as PNG, models as OBJ, text assets,
// fonts and videos as their own files. Where the game keeps its assets' original paths (asset
// bundles, the Resources folder), they're used for the folders and names.

using System.Diagnostics;
using System.Security.Cryptography;
using System.Text;
using AssetsTools.NET;
using AssetsTools.NET.Extra;
using AssetsTools.NET.Texture;

namespace MMOD.Dump;

internal sealed class UnityAssets
{
    private readonly DumpJob job_;
    private readonly string data_;
    private readonly AssetsManager manager_ = new();
    private readonly Names names_ = new();
    private readonly Dictionary<string, int> failed_ = new();
    private readonly Dictionary<string, int> written_ = new();
    private readonly SemaphoreSlim workers_ = new(Math.Max(1, Environment.ProcessorCount - 1));
    private readonly List<Task> pending_ = new();
    private string? version_;
    private string? bundle_;  // the asset bundle being read (its name), if any
    // What's been written already (kind + a hash of its data), so copies are written once.
    private readonly HashSet<string> seen_ = new();
    private readonly Dictionary<string, int> copies_ = new();
    private bool classesLoaded_;
    // Original asset paths: (file name, path ID) -> e.g. "assets/textures/player.png".
    private readonly Dictionary<(string, long), string> paths_ = new();

    private UnityAssets(DumpJob job, string data)
    {
        job_ = job;
        data_ = data;
    }

    public static void Dump(DumpJob job, string data)
    {
        var wanted = new[] { "textures", "models", "text", "other", "audio" }.Where(job.Wants).ToList();
        if (wanted.Count == 0) return;
        new UnityAssets(job, data).Run();
    }

    private void Run()
    {
        var tpk = Path.Combine(AppContext.BaseDirectory, "classdata.tpk");
        if (!File.Exists(tpk)) throw new FileNotFoundException("classdata.tpk (Unity's type information) is missing next to MMOD-Dump.exe.");
        manager_.LoadClassPackage(tpk);
        manager_.UseTemplateFieldCache = true;
        version_ = VersionFromPlayer();

        var files = GameFiles().ToList();
        ReadResourcePaths();
        for (var i = 0; i < files.Count; ++i)
        {
            var (file, kind) = files[i];
            bundle_ = kind == UnityFile.Bundle ? Path.GetFileNameWithoutExtension(file) : null;
            job_.Log.Progress(i, files.Count, $"Assets: {Path.GetRelativePath(data_, file)}");
            try
            {
                if (kind == UnityFile.Bundle) DumpBundle(file);
                else DumpAssetsFile(manager_.LoadAssetsFile(file, false));
            }
            catch (Exception e)
            {
                job_.Log.Note($"{Path.GetRelativePath(data_, file)} couldn't be read: {e.Message}");
            }
            finally
            {
                manager_.UnloadAll(false);
                Drain(8);
            }
        }
        Drain(0);
        SaveManifest();
        job_.Log.Progress(files.Count, files.Count, "Assets");
        foreach (var (problem, count) in soundProblems_.OrderBy(p => p.Key))
        {
            job_.Log.Note($"{count} sounds weren't converted: {problem}.");
        }
        foreach (var (what, count) in copies_.OrderBy(p => p.Key))
        {
            job_.Log.Note($"{count} {what} were exact copies of others already written, so they were left out.");
        }
        foreach (var (what, count) in failed_.OrderBy(p => p.Key))
        {
            job_.Log.Note($"{count} {what} couldn't be converted (unusual formats or data MMOD can't read yet; the first: {firstError_[what]}).");
        }
    }

    // Every file in the data folder that's Unity's: .assets/level files and asset bundles.
    private IEnumerable<(string, UnityFile)> GameFiles()
    {
        var skip = new[] { "Managed", "il2cpp_data", "Plugins", "MonoBleedingEdge", "Mono" };
        foreach (var file in Directory.EnumerateFiles(data_, "*", SearchOption.AllDirectories).OrderBy(f => f, StringComparer.OrdinalIgnoreCase))
        {
            var relative = Path.GetRelativePath(data_, file);
            if (skip.Any(s => relative.StartsWith(s + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase))) continue;
            var ext = Path.GetExtension(file).ToLowerInvariant();
            if (ext is ".ress" or ".resource" or ".dll" or ".json" or ".txt" or ".config" or ".xml" or ".png" or ".jpg" or ".info" or ".hash" or ".manifest") continue;
            UnityFile type;
            try { type = Detect(file); }
            catch (IOException) { continue; }
            if (type != UnityFile.Unknown) yield return (file, type);
        }
    }

    private enum UnityFile { Unknown, Assets, Bundle }

    // What a file is, from its first bytes: an asset bundle ("UnityFS"…) or a serialized file
    // (whose header gives its own length, big-endian).
    private static UnityFile Detect(string file)
    {
        using var s = File.OpenRead(file);
        var head = new byte[48];
        var n = s.Read(head, 0, head.Length);
        if (n < 20) return UnityFile.Unknown;
        var text = Encoding.ASCII.GetString(head, 0, 8);
        if (text.StartsWith("UnityFS") || text.StartsWith("UnityWeb") || text.StartsWith("UnityRaw")) return UnityFile.Bundle;
        uint U32(int at) => (uint)(head[at] << 24 | head[at + 1] << 16 | head[at + 2] << 8 | head[at + 3]);
        var version = U32(8);
        if (version is < 5 or > 60) return UnityFile.Unknown;
        if (version < 22) return U32(4) == s.Length ? UnityFile.Assets : UnityFile.Unknown;
        if (n < 32) return UnityFile.Unknown;
        var size = (long)U32(24) << 32 | U32(28);
        return size == s.Length ? UnityFile.Assets : UnityFile.Unknown;
    }

    // UnityPlayer.dll's version (for games whose files don't say which Unity made them).
    private string? VersionFromPlayer()
    {
        var player = Path.Combine(Path.GetDirectoryName(data_)!, "UnityPlayer.dll");
        if (!File.Exists(player)) return null;
        var v = FileVersionInfo.GetVersionInfo(player);
        return v.FileMajorPart > 0 ? $"{v.FileMajorPart}.{v.FileMinorPart}.{v.FileBuildPart}f1" : null;
    }

    private void LoadClasses(string? fileVersion)
    {
        if (classesLoaded_) return;
        var version = !string.IsNullOrEmpty(fileVersion) && !fileVersion.StartsWith("0.") ? fileVersion : version_;
        if (string.IsNullOrEmpty(version)) return;
        manager_.LoadClassDatabaseFromPackage(version);
        version_ = version;
        classesLoaded_ = true;
    }

    // The Resources folder's paths, from globalgamemanagers' ResourceManager.
    private void ReadResourcePaths()
    {
        var ggm = Path.Combine(data_, "globalgamemanagers");
        if (!File.Exists(ggm)) return;
        try
        {
            var inst = manager_.LoadAssetsFile(ggm, false);
            LoadClasses(inst.file.Metadata.UnityVersion);
            foreach (var info in inst.file.GetAssetsOfType(AssetClassID.ResourceManager))
            {
                var field = manager_.GetBaseField(inst, info);
                foreach (var pair in field["m_Container"]["Array"].Children)
                {
                    var fileId = pair["second"]["m_FileID"].AsInt;
                    var pathId = pair["second"]["m_PathID"].AsLong;
                    var name = fileId == 0 ? "globalgamemanagers" : Path.GetFileName(inst.file.Metadata.Externals[fileId - 1].PathName);
                    paths_[(name.ToLowerInvariant(), pathId)] = "Resources/" + pair["first"].AsString;
                }
            }
        }
        catch (Exception e)
        {
            job_.Log.Note($"The Resources folder's paths couldn't be read ({e.Message}); those assets keep their own names.");
        }
        finally
        {
            manager_.UnloadAll(false);
        }
    }

    private void DumpBundle(string file)
    {
        var bundle = manager_.LoadBundleFile(file, true);
        var dirs = bundle.file.BlockAndDirInfo.DirectoryInfos;
        // The bundle's own list of what's in it, with the paths the game loads them by.
        var instances = new List<AssetsFileInstance>();
        for (var i = 0; i < dirs.Count; ++i)
        {
            if (!bundle.file.IsAssetsFile(i)) continue;
            var inst = manager_.LoadAssetsFileFromBundle(bundle, i, false);
            instances.Add(inst);
            LoadClasses(string.IsNullOrEmpty(inst.file.Metadata.UnityVersion) || inst.file.Metadata.UnityVersion.StartsWith("0.")
                            ? bundle.file.Header.EngineVersion
                            : inst.file.Metadata.UnityVersion);
            foreach (var info in inst.file.GetAssetsOfType(AssetClassID.AssetBundle))
            {
                var field = manager_.GetBaseField(inst, info);
                foreach (var pair in field["m_Container"]["Array"].Children)
                {
                    var pathId = pair["second"]["asset"]["m_PathID"].AsLong;
                    paths_.TryAdd((inst.name.ToLowerInvariant(), pathId), pair["first"].AsString);
                }
            }
        }
        foreach (var inst in instances) DumpAssetsFile(inst);
    }

    private void DumpAssetsFile(AssetsFileInstance inst)
    {
        LoadClasses(inst.file.Metadata.UnityVersion);
        if (!classesLoaded_) throw new InvalidDataException("which version of Unity made it is unknown");
        foreach (var info in inst.file.AssetInfos)
        {
            switch ((AssetClassID)info.TypeId)
            {
                case AssetClassID.Texture2D when job_.Wants("textures"):
                    Try("textures", () => Texture(inst, info));
                    break;
                case AssetClassID.Mesh when job_.Wants("models"):
                    Try("models", () => Model(inst, info));
                    break;
                case AssetClassID.TextAsset when job_.Wants("text"):
                    Try("text assets", () => TextAsset(inst, info));
                    break;
                case AssetClassID.AudioClip when job_.Wants("audio"):
                    Try("sounds", () => Sound(inst, info));
                    break;
                case AssetClassID.Font when job_.Wants("other"):
                    Try("fonts", () => Font(inst, info));
                    break;
                case AssetClassID.VideoClip when job_.Wants("other"):
                    Try("videos", () => Video(inst, info));
                    break;
            }
        }
    }

    private void Try(string what, Action action)
    {
        try { action(); }
        catch (Exception e) { Failed(what, e); }
    }

    private readonly Dictionary<string, string> firstError_ = new();

    private void Failed(string what, Exception e)
    {
        lock (failed_)
        {
            failed_[what] = failed_.GetValueOrDefault(what) + 1;
            firstError_.TryAdd(what, e.GetType().Name + ": " + e.Message);
        }
    }

    // The original path of an asset (or its own name), for its file name.
    private string NameOf(AssetsFileInstance inst, AssetFileInfo info, AssetTypeValueField field, string type)
    {
        if (paths_.TryGetValue((inst.name.ToLowerInvariant(), info.PathId), out var path)) return path;
        var name = field["m_Name"].IsDummy ? "" : field["m_Name"].AsString;
        if (string.IsNullOrWhiteSpace(name)) name = $"{type}_{info.PathId}";
        // A bundle's assets without a path of their own go in a folder named after the bundle.
        return bundle_ != null ? bundle_ + "/" + name.Replace('/', '_') : name;
    }

    // Whether the same data of this kind was written already (then it's counted as a copy).
    private bool Copy(string what, params byte[][] parts) => Copy(what, out _, parts);

    private bool Copy(string what, out string key, params byte[][] parts)
    {
        using var hash = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        foreach (var part in parts)
        {
            hash.AppendData(BitConverter.GetBytes(part.Length));
            hash.AppendData(part);
        }
        key = what + ":" + Convert.ToHexString(hash.GetHashAndReset());
        lock (seen_)
        {
            if (seen_.Add(key)) return false;
            copies_[what] = copies_.GetValueOrDefault(what) + 1;
            return true;
        }
    }

    // Bytes kept outside the asset (in a .resS/.resource file next to it, or in the bundle).
    private static byte[] Streamed(AssetsFileInstance inst, string path, long offset, long size)
    {
        if (size <= 0) return Array.Empty<byte>();
        var name = Path.GetFileName(path.Replace("archive:/", ""));
        if (inst.parentBundle != null)
        {
            var bundle = inst.parentBundle.file;
            var index = bundle.GetFileIndex(name);
            if (index < 0) throw new FileNotFoundException(name);
            bundle.GetFileRange(index, out var start, out _);
            var reader = bundle.DataReader;
            lock (reader)
            {
                reader.Position = start + offset;
                return reader.ReadBytes((int)size);
            }
        }
        var file = Path.Combine(Path.GetDirectoryName(inst.path)!, path);
        if (!File.Exists(file)) file = Path.Combine(Path.GetDirectoryName(inst.path)!, name);
        using var stream = File.OpenRead(file);
        stream.Position = offset;
        var bytes = new byte[size];
        stream.ReadExactly(bytes);
        return bytes;
    }

    private static byte[] Bytes(AssetTypeValueField field)
    {
        if (field.Value != null && field.Value.ValueType == AssetValueType.ByteArray) return field.AsByteArray;
        var array = field["Array"];
        if (array.Value != null && array.Value.ValueType == AssetValueType.ByteArray) return array.AsByteArray;
        if (field.Value != null && field.Value.ValueType == AssetValueType.String) return field.Value.AsByteArray;
        return array.Children.Select(c => (byte)c.AsInt).ToArray();
    }

    private void Count(string kind, string file)
    {
        job_.Log.Wrote(kind, file);
        // Converted ones (sounds, models, fonts, videos) can't go back yet; listed so that's said.
        if (kind is not ("text" or "textures")) job_.Manifest.Add(job_.Output, file, kind, DumpManifest.Put.None, Array.Empty<string>());
    }

    // ---- What can go back into the game (mmod-dump.json) ---------------------------------------

    // Each written texture or text asset (by its Copy key): its file, and every asset it is (copies
    // included), as "<file in the game's folder>|<path ID>". Assets in asset bundles can't go back yet.
    private readonly Dictionary<string, (string Kind, string Put, string? File, List<string> Assets, bool InBundle)> back_ = new();

    private void Remember(string key, string kind, string put, AssetsFileInstance inst, AssetFileInfo info, string? file)
    {
        lock (back_)
        {
            if (!back_.TryGetValue(key, out var item)) item = (kind, put, null, new List<string>(), false);
            if (file != null) item.File = file;
            if (inst.parentBundle != null) item.InBundle = true;
            else item.Assets.Add($"{Path.GetRelativePath(job_.Game, inst.path).Replace('\\', '/')}|{info.PathId}");
            back_[key] = item;
        }
    }

    private void SaveManifest()
    {
        var sources = new HashSet<string>();
        foreach (var (_, item) in back_)
        {
            if (item.File == null || !File.Exists(item.File)) continue;  // (a texture that didn't convert)
            var put = item.Assets.Count > 0 ? item.Put : DumpManifest.Put.None;
            job_.Manifest.Add(job_.Output, item.File, item.Kind, put, item.Assets);
            foreach (var asset in item.Assets) sources.Add(asset[..asset.LastIndexOf('|')]);
        }
        foreach (var source in sources) job_.Manifest.Sources[source] = DumpManifest.Sha256Of(Path.Combine(job_.Game, source));
    }

    // ---- Textures ------------------------------------------------------------------------------

    private void Texture(AssetsFileInstance inst, AssetFileInfo info)
    {
        var field = manager_.GetBaseField(inst, info);
        var texture = TextureFile.ReadTextureFile(field);
        if (texture.m_Width <= 0 || texture.m_Height <= 0) return;
        byte[] raw;
        var stream = field["m_StreamData"];
        if (!stream.IsDummy && stream["size"].AsLong > 0)
        {
            raw = Streamed(inst, stream["path"].AsString, stream["offset"].AsLong, stream["size"].AsLong);
        }
        else
        {
            raw = texture.pictureData ?? Array.Empty<byte>();
        }
        if (raw.Length == 0) return;
        var copy = Copy("textures", out var key, raw, BitConverter.GetBytes(texture.m_Width), BitConverter.GetBytes(texture.m_Height),
                        BitConverter.GetBytes(texture.m_TextureFormat));
        if (copy)
        {
            Remember(key, "textures", DumpManifest.Put.UnityTexture, inst, info, null);
            return;
        }
        var path = names_.Take(Path.Combine(job_.Output, "Textures"), NameOf(inst, info, field, "Texture"), ".png");
        Remember(key, "textures", DumpManifest.Put.UnityTexture, inst, info, path);
        // Decoding and writing on other threads, a few at a time.
        workers_.Wait();
        pending_.Add(Task.Run(() =>
        {
            try
            {
                var rgba = texture.DecodeTextureRaw(raw, false);
                if (rgba == null || rgba.Length < texture.m_Width * texture.m_Height * 4) throw new InvalidDataException();
                FlipRows(rgba, texture.m_Width, texture.m_Height);  // Unity keeps the bottom row first
                Png.Write(path, rgba, texture.m_Width, texture.m_Height);
                Count("textures", path);
            }
            catch (Exception e)
            {
                Failed("textures", e);
            }
            finally
            {
                workers_.Release();
            }
        }));
    }

    private void Drain(int keep)
    {
        pending_.RemoveAll(t => t.IsCompleted);
        while (pending_.Count > keep)
        {
            Task.WaitAny(pending_.ToArray());
            pending_.RemoveAll(t => t.IsCompleted);
        }
    }

    private static void FlipRows(byte[] rgba, int width, int height)
    {
        var stride = width * 4;
        var row = new byte[stride];
        for (var y = 0; y < height / 2; ++y)
        {
            var a = y * stride;
            var b = (height - 1 - y) * stride;
            Buffer.BlockCopy(rgba, a, row, 0, stride);
            Buffer.BlockCopy(rgba, b, rgba, a, stride);
            Buffer.BlockCopy(row, 0, rgba, b, stride);
        }
    }

    // ---- Models --------------------------------------------------------------------------------

    private void Model(AssetsFileInstance inst, AssetFileInfo info)
    {
        var field = manager_.GetBaseField(inst, info);
        var mesh = UnityMesh.Read(field, VersionYear(), (path, offset, size) => Streamed(inst, path, offset, size));
        if (mesh == null || mesh.Positions.Length == 0) return;
        var shape = new byte[mesh.Positions.Length * 4 + mesh.Uvs.Length * 4];
        Buffer.BlockCopy(mesh.Positions, 0, shape, 0, mesh.Positions.Length * 4);
        Buffer.BlockCopy(mesh.Uvs, 0, shape, mesh.Positions.Length * 4, mesh.Uvs.Length * 4);
        var triangles = mesh.SubMeshes.SelectMany(t => t).SelectMany(BitConverter.GetBytes).ToArray();
        if (Copy("models", shape, triangles)) return;
        var path = names_.Take(Path.Combine(job_.Output, "Models"), NameOf(inst, info, field, "Mesh"), ".obj");
        mesh.WriteObj(path, Path.GetFileNameWithoutExtension(path));
        Count("models", path);
    }

    private int VersionYear()
    {
        var v = version_ ?? "2019.1";
        return int.TryParse(v.Split('.')[0], out var year) ? year : 2019;
    }

    // ---- Text assets, fonts, videos ------------------------------------------------------------

    private void TextAsset(AssetsFileInstance inst, AssetFileInfo info)
    {
        var field = manager_.GetBaseField(inst, info);
        var bytes = Bytes(field["m_Script"]);
        if (Copy("text assets", out var key, bytes))
        {
            Remember(key, "text", DumpManifest.Put.UnityText, inst, info, null);
            return;
        }
        var name = NameOf(inst, info, field, "Text");
        var ext = Path.GetExtension(name);
        if (ext.Length is < 2 or > 8 || ext.Contains(' ')) ext = LooksLikeText(bytes) ? ".txt" : ".bytes";
        var path = names_.Take(Path.Combine(job_.Output, "Text"), name, ext);
        Remember(key, "text", DumpManifest.Put.UnityText, inst, info, path);
        File.WriteAllBytes(path, bytes);
        Count("text", path);
    }

    private static bool LooksLikeText(byte[] bytes)
    {
        var n = Math.Min(bytes.Length, 4096);
        for (var i = 0; i < n; ++i)
        {
            if (bytes[i] == 0) return false;
        }
        try
        {
            new UTF8Encoding(false, true).GetString(bytes, 0, n);
            return true;
        }
        catch (DecoderFallbackException)
        {
            return n == 4096;  // cut in the middle of a character
        }
    }

    private readonly Dictionary<string, int> soundProblems_ = new();

    private void Sound(AssetsFileInstance inst, AssetFileInfo info)
    {
        var field = manager_.GetBaseField(inst, info);
        var resource = field["m_Resource"];
        if (resource.IsDummy) throw new NotSupportedException("a Unity 4 sound");
        var bank = Streamed(inst, resource["m_Source"].AsString, resource["m_Offset"].AsLong, resource["m_Size"].AsLong);
        if (bank.Length == 0 || Copy("sounds", bank)) return;
        var sounds = FmodAudio.Read(bank, out var problem);
        if (problem != null)
        {
            lock (soundProblems_) soundProblems_[problem] = soundProblems_.GetValueOrDefault(problem) + 1;
        }
        var name = NameOf(inst, info, field, "Sound");
        for (var i = 0; i < sounds.Count; ++i)
        {
            var path = names_.Take(Path.Combine(job_.Output, "Audio"), sounds.Count == 1 ? name : $"{name}_{i}", sounds[i].Extension);
            File.WriteAllBytes(path, sounds[i].Data);
            Count("audio", path);
        }
    }

    private void Font(AssetsFileInstance inst, AssetFileInfo info)
    {
        var field = manager_.GetBaseField(inst, info);
        var bytes = Bytes(field["m_FontData"]);
        if (bytes.Length < 4 || Copy("fonts", bytes)) return;
        var ext = bytes[0] == 'O' && bytes[1] == 'T' && bytes[2] == 'T' && bytes[3] == 'O' ? ".otf" : ".ttf";
        var path = names_.Take(Path.Combine(job_.Output, "Fonts"), NameOf(inst, info, field, "Font"), ext);
        File.WriteAllBytes(path, bytes);
        Count("other", path);
    }

    private void Video(AssetsFileInstance inst, AssetFileInfo info)
    {
        var field = manager_.GetBaseField(inst, info);
        var resource = field["m_ExternalResources"];
        var bytes = Streamed(inst, resource["m_Source"].AsString, resource["m_Offset"].AsLong, resource["m_Size"].AsLong);
        if (bytes.Length == 0 || Copy("videos", bytes)) return;
        var ext = Path.GetExtension(field["m_OriginalPath"].IsDummy ? "" : field["m_OriginalPath"].AsString);
        if (string.IsNullOrEmpty(ext)) ext = ".mp4";
        var path = names_.Take(Path.Combine(job_.Output, "Videos"), NameOf(inst, info, field, "Video"), ext);
        File.WriteAllBytes(path, bytes);
        Count("other", path);
    }
}
