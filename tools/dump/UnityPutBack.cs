// Putting edited files back into a Unity game's .assets files (PutBack.cs does the checks and the
// backups): a text asset's text as it is, and a texture from a PNG, as uncompressed RGBA32 with its
// smaller versions (mipmaps) made, kept in the .assets file itself. Every copy of the same asset that
// the dump wrote once goes back too. Each .assets file is written whole, from MMOD's backup of the
// game's own (AssetsTools.NET, MIT), and read back to check.

using System.Diagnostics;
using AssetsTools.NET;
using AssetsTools.NET.Extra;

namespace MMOD.Dump;

internal static class UnityPutBack
{
    public sealed record Change(string File, string Put, byte[] Bytes);

    // Writes `original` (the game's own copy of one .assets file) with `changes` (path ID -> what)
    // to `target`.
    public static void Write(string game, string original, string target, Dictionary<long, Change> changes)
    {
        var manager = new AssetsManager();
        var tpk = Path.Combine(AppContext.BaseDirectory, "classdata.tpk");
        if (!File.Exists(tpk)) throw new FileNotFoundException("classdata.tpk (Unity's type information) is missing next to MMOD-Dump.exe.");
        manager.LoadClassPackage(tpk);
        try
        {
            var inst = manager.LoadAssetsFile(original, false);
            var version = inst.file.Metadata.UnityVersion;
            if (string.IsNullOrEmpty(version) || version.StartsWith("0.")) version = PlayerVersion(game);
            if (string.IsNullOrEmpty(version)) throw new InvalidDataException("which version of Unity made the game is unknown");
            manager.LoadClassDatabaseFromPackage(version);
            foreach (var (pathId, change) in changes)
            {
                var info = inst.file.GetAssetInfo(pathId) ?? throw new KeyNotFoundException($"{change.File} isn't in the game's file any more.");
                var field = manager.GetBaseField(inst, info);
                if (change.Put == DumpManifest.Put.UnityText)
                {
                    field["m_Script"].AsByteArray = change.Bytes;
                }
                else
                {
                    Texture(field, change);
                }
                info.SetNewData(field);
            }
            using (var stream = new FileStream(target, FileMode.Create, FileAccess.Write))
            using (var writer = new AssetsFileWriter(stream))
            {
                inst.file.Write(writer, 0);
            }
        }
        finally
        {
            manager.UnloadAll(true);
        }
        Check(game, target, changes);
    }

    // Reads `written` back and throws unless each changed asset is as it should be.
    private static void Check(string game, string written, Dictionary<long, Change> changes)
    {
        var manager = new AssetsManager();
        manager.LoadClassPackage(Path.Combine(AppContext.BaseDirectory, "classdata.tpk"));
        try
        {
            var inst = manager.LoadAssetsFile(written, false);
            var version = inst.file.Metadata.UnityVersion;
            if (string.IsNullOrEmpty(version) || version.StartsWith("0.")) version = PlayerVersion(game);
            manager.LoadClassDatabaseFromPackage(version);
            foreach (var (pathId, change) in changes)
            {
                var info = inst.file.GetAssetInfo(pathId) ?? throw new InvalidDataException($"The new file lost {change.File}'s asset.");
                var field = manager.GetBaseField(inst, info);
                var ok = change.Put == DumpManifest.Put.UnityText
                    ? field["m_Script"].AsByteArray.AsSpan().SequenceEqual(change.Bytes)
                    : field["m_TextureFormat"].AsInt == 4 && field["image data"].AsByteArray.Length == field["m_CompleteImageSize"].AsInt;
                if (!ok) throw new InvalidDataException($"{change.File} didn't come out right in the game's file.");
            }
        }
        finally
        {
            manager.UnloadAll(true);
        }
    }

    // UnityPlayer.dll's version, for files that don't say which Unity made them.
    private static string? PlayerVersion(string game)
    {
        var player = Path.Combine(game, "UnityPlayer.dll");
        if (!File.Exists(player)) return null;
        var v = FileVersionInfo.GetVersionInfo(player);
        return v.FileMajorPart > 0 ? $"{v.FileMajorPart}.{v.FileMinorPart}.{v.FileBuildPart}f1" : null;
    }

    // ---- Textures ------------------------------------------------------------------------------

    private const int RGBA32 = 4;  // Unity's TextureFormat.RGBA32

    private static void Texture(AssetTypeValueField field, Change change)
    {
        var (width, height, rgba) = Png.Read(change.Bytes);
        // Each smaller version half the size (as Unity makes them), down to 1x1, bottom row first.
        var levels = new List<byte[]>();
        var hadMipmaps = !field["m_MipCount"].IsDummy ? field["m_MipCount"].AsInt > 1 : !field["m_MipMap"].IsDummy && field["m_MipMap"].AsBool;
        int w = width, h = height;
        var level = rgba;
        while (true)
        {
            levels.Add(Flip(level, w, h));
            if (!hadMipmaps || (w == 1 && h == 1)) break;
            (level, w, h) = Half(level, w, h);
        }
        var data = levels.SelectMany(l => l).ToArray();

        field["m_Width"].AsInt = width;
        field["m_Height"].AsInt = height;
        field["m_TextureFormat"].AsInt = RGBA32;
        field["m_CompleteImageSize"].AsInt = data.Length;
        if (!field["m_MipCount"].IsDummy) field["m_MipCount"].AsInt = levels.Count;
        if (!field["m_MipMap"].IsDummy) field["m_MipMap"].AsBool = levels.Count > 1;
        if (!field["m_MipsStripped"].IsDummy) field["m_MipsStripped"].AsInt = 0;
        if (!field["m_ImageCount"].IsDummy) field["m_ImageCount"].AsInt = 1;
        // Streaming smaller versions in and out works from the texture's own file; this one is kept inline.
        if (!field["m_StreamingMipmaps"].IsDummy) field["m_StreamingMipmaps"].AsBool = false;
        field["image data"].AsByteArray = data;
        var stream = field["m_StreamData"];
        if (!stream.IsDummy)
        {
            SetNumber(stream["offset"], 0);
            SetNumber(stream["size"], 0);
            stream["path"].AsString = "";
        }
    }

    private static void SetNumber(AssetTypeValueField field, long value)
    {
        switch (field.Value?.ValueType)
        {
            case AssetValueType.UInt32: field.AsUInt = (uint)value; break;
            case AssetValueType.Int32: field.AsInt = (int)value; break;
            case AssetValueType.UInt64: field.AsULong = (ulong)value; break;
            default: field.AsLong = value; break;
        }
    }

    private static byte[] Flip(byte[] rgba, int width, int height)
    {
        var flipped = new byte[rgba.Length];
        var stride = width * 4;
        for (var y = 0; y < height; ++y) Buffer.BlockCopy(rgba, y * stride, flipped, (height - 1 - y) * stride, stride);
        return flipped;
    }

    // Half the size, each pixel the average of the (up to) four it covers.
    private static (byte[], int, int) Half(byte[] rgba, int width, int height)
    {
        int w = Math.Max(1, width / 2), h = Math.Max(1, height / 2);
        var half = new byte[w * h * 4];
        for (var y = 0; y < h; ++y)
        {
            for (var x = 0; x < w; ++x)
            {
                for (var c = 0; c < 4; ++c)
                {
                    int sum = 0, n = 0;
                    for (var dy = 0; dy < 2; ++dy)
                    {
                        for (var dx = 0; dx < 2; ++dx)
                        {
                            int sx = Math.Min(width - 1, x * 2 + dx), sy = Math.Min(height - 1, y * 2 + dy);
                            sum += rgba[(sy * width + sx) * 4 + c];
                            ++n;
                        }
                    }
                    half[(y * w + x) * 4 + c] = (byte)((sum + n / 2) / n);
                }
            }
        }
        return (half, w, h);
    }
}
