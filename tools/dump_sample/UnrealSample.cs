// A fake Unreal game's containers, for the tests of dumping Unreal games (tools/dump/UnrealPaks.cs):
//   <folder>/Fake/Content/Paks/pakchunk0-Windows.pak   version 11, its entries packed (as Unreal
//       4.26 on writes them): Fake/Config/Game.ini stored as it is and Fake/Config/Big.txt
//       compressed with zlib, named in the full directory index
//   <folder>/Fake/Content/Paks/pakchunk0-Windows.utoc  IoStore version 8 with a directory index:
//       Fake/A.uasset (100 bytes) and Fake/Maps/B.umap (200 bytes); no .ucas data (only listed)

using System.IO.Compression;
using System.Text;

internal static class UnrealSample
{
    public const string GameIni = "[/Script/Fake]\nSpeed=600\n";
    public static readonly string BigText = string.Concat(Enumerable.Repeat("all work and no play ", 200));

    public static void Write(string folder)
    {
        var paks = Path.Combine(folder, "Fake", "Content", "Paks");
        Directory.CreateDirectory(paks);
        WritePak(Path.Combine(paks, "pakchunk0-Windows.pak"));
        WriteToc(Path.Combine(paks, "pakchunk0-Windows.utoc"));
    }

    private static void FString(BinaryWriter w, string s)
    {
        var bytes = Encoding.ASCII.GetBytes(s + "\0");
        w.Write(bytes.Length);
        w.Write(bytes);
    }

    private static void WritePak(string path)
    {
        using var file = File.Create(path);
        var w = new BinaryWriter(file);
        // The data: each file's entry, then its bytes.
        var ini = Encoding.ASCII.GetBytes(GameIni);
        var big = Encoding.ASCII.GetBytes(BigText);
        byte[] packed;
        using (var m = new MemoryStream())
        {
            using (var z = new ZLibStream(m, CompressionLevel.Optimal, true)) z.Write(big);
            packed = m.ToArray();
        }
        var iniAt = file.Position;
        w.Write(0L); w.Write((long)ini.Length); w.Write((long)ini.Length); w.Write(0u); w.Write(new byte[20]); w.Write((byte)0); w.Write(0u);
        w.Write(ini);
        var bigAt = file.Position;
        const long header = 8 + 8 + 8 + 4 + 20 + 4 + 16 + 1 + 4;  // with its one block
        w.Write(0L); w.Write((long)packed.Length); w.Write((long)big.Length); w.Write(1u); w.Write(new byte[20]);
        w.Write(1); w.Write(header); w.Write(header + packed.Length);
        w.Write((byte)0); w.Write(65536u);
        w.Write(packed);
        // The packed entries (FPakFile::EncodePakEntry): offsets, sizes and flags in bits.
        var encoded = new MemoryStream();
        var e = new BinaryWriter(encoded);
        var iniEntry = (int)encoded.Position;
        e.Write((1u << 31) | (1u << 30) | (1u << 29));  // stored, no blocks, 32-bit sizes
        e.Write((uint)iniAt); e.Write((uint)ini.Length);
        var bigEntry = (int)encoded.Position;
        e.Write((1u << 31) | (1u << 30) | (1u << 29) | (1u << 23) | (1u << 6) | (65536u >> 11));  // zlib (method 1), one block
        e.Write((uint)bigAt); e.Write((uint)big.Length); e.Write((uint)packed.Length);
        // The full directory index, then the index.
        var dirAt = file.Position;
        var dirs = new MemoryStream();
        var d = new BinaryWriter(dirs);
        d.Write(1);
        FString(d, "Fake/Config/");
        d.Write(2);
        FString(d, "Game.ini"); d.Write(iniEntry);
        FString(d, "Big.txt"); d.Write(bigEntry);
        w.Write(dirs.ToArray());
        var indexAt = file.Position;
        var index = new MemoryStream();
        var x = new BinaryWriter(index);
        FString(x, "../../../");
        x.Write(2);
        x.Write(0UL);  // path hash seed
        x.Write(0);    // no path hash index
        x.Write(1); x.Write(dirAt); x.Write(dirs.Length); x.Write(new byte[20]);
        x.Write((int)encoded.Length); x.Write(encoded.ToArray());
        x.Write(0);    // no entries kept unpacked
        w.Write(index.ToArray());
        // The footer (version 11).
        w.Write(new byte[16]); w.Write((byte)0); w.Write(0x5A6F12E1u); w.Write(11); w.Write(indexAt); w.Write(index.Length);
        w.Write(new byte[20]);
        foreach (var name in new[] { "Zlib", "", "", "", "" })
        {
            var n = new byte[32];
            Encoding.ASCII.GetBytes(name).CopyTo(n, 0);
            w.Write(n);
        }
    }

    private static void WriteToc(string path)
    {
        var index = new MemoryStream();
        var x = new BinaryWriter(index);
        FString(x, "../../../");
        const uint None = uint.MaxValue;
        x.Write(3);  // folders: the root, Fake, Fake/Maps
        x.Write(None); x.Write(1u); x.Write(None); x.Write(None);
        x.Write(0u); x.Write(2u); x.Write(None); x.Write(0u);
        x.Write(3u); x.Write(None); x.Write(None); x.Write(1u);
        x.Write(2);  // files
        x.Write(1u); x.Write(None); x.Write(0u);
        x.Write(2u); x.Write(None); x.Write(1u);
        x.Write(4);
        FString(x, "Fake"); FString(x, "A.uasset"); FString(x, "B.umap"); FString(x, "Maps");

        using var file = File.Create(path);
        var w = new BinaryWriter(file);
        w.Write(Encoding.ASCII.GetBytes("-==--==--==--==-"));
        w.Write((byte)8); w.Write((byte)0); w.Write((ushort)0);
        w.Write(144u);            // header size
        w.Write(2u);              // entries
        w.Write(0u); w.Write(12u); // compressed blocks, their size
        w.Write(0u); w.Write(32u); // compression method names, their length
        w.Write(65536u);          // block size
        w.Write((uint)index.Length);
        w.Write(1u);              // partitions
        w.Write(0UL);             // container ID
        w.Write(new byte[16]);    // encryption key GUID
        w.Write((byte)8);         // indexed
        w.Write((byte)0); w.Write((ushort)0);
        w.Write(0u);              // perfect hash seeds
        w.Write(ulong.MaxValue);  // partition size
        w.Write(0u);              // chunks without a perfect hash
        w.Write(0u);
        w.Write(new byte[40]);
        w.Write(new byte[24]);    // chunk IDs
        foreach (var (offset, length) in new[] { (0L, 100L), (100L, 200L) })
        {
            for (var b = 4; b >= 0; --b) w.Write((byte)(offset >> (8 * b)));
            for (var b = 4; b >= 0; --b) w.Write((byte)(length >> (8 * b)));
        }
        w.Write(index.ToArray());
    }
}
