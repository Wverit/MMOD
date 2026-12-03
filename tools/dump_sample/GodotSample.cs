// A small fake Godot 4.5 game's pack for the tests of Tools > Dump game files: a compiled script
// (player.gd as .gdc, with its .remap), a 2x2 texture imported as raw RGBA (icon.png as .ctex, with
// its .import), a text file, two sounds (QOA and Ogg) and a scene with a mesh, as binary resources. The formats are Godot's own (PackedData, GDScriptTokenizerBuffer,
// CompressedTexture2D); MMOD-Dump has to read them back.

using System.Text;

internal static class GodotSample
{
    // Fake.pck in pack format 3 (Godot 4.4 and newer), and next to it Fake.v2.pck (Godot 4.0-4.3)
    // and Fake.v4.pck (Godot 4.6 and newer: format 3's layout) with the same files.
    public static void Write(string file)
    {
        Write(file, 3);
        Write(Path.Combine(Path.GetDirectoryName(file)!, "Fake.v2.pck"), 2);
        Write(Path.Combine(Path.GetDirectoryName(file)!, "Fake.v4.pck"), 4);
        Godot3(Path.Combine(Path.GetDirectoryName(file)!, "Fake.v1.pck"));
    }

    // ---- A Godot 3.5 game (pack format 1) -------------------------------------------------------

    // Its pack: a compiled script (token version 13), a raw RGBA8 and a lossless (PNG) StreamTexture,
    // and a text file.
    private static void Godot3(string file)
    {
        var files = new List<(string Path, byte[] Bytes)>
        {
            ("res://player.gd.remap", Encoding.UTF8.GetBytes("[remap]\n\npath=\"res://player.gdc\"\n")),
            ("res://player.gdc", Script3()),
            ("res://icon.png.import", Encoding.UTF8.GetBytes(
                "[remap]\n\nimporter=\"texture\"\ntype=\"StreamTexture\"\npath=\"res://.import/icon.png-0123.stex\"\n")),
            ("res://.import/icon.png-0123.stex", StreamTexture(false)),
            ("res://logo.png.import", Encoding.UTF8.GetBytes(
                "[remap]\n\nimporter=\"texture\"\ntype=\"StreamTexture\"\npath=\"res://.import/logo.png-1.stex\"\n")),
            ("res://.import/logo.png-1.stex", StreamTexture(true)),
            ("res://data/items.json", Encoding.UTF8.GetBytes("{\"sword\": 3}")),
        };
        using var pack = new MemoryStream();
        using var w = new BinaryWriter(pack);
        w.Write("GDPC"u8.ToArray());
        w.Write(1);                          // pack format
        w.Write(3); w.Write(5); w.Write(2);  // Godot 3.5.2
        w.Write(new byte[16 * 4]);           // reserved
        // The directory (offsets from the pack's start), then the files.
        var directory = pack.Position;
        Directory3(w, files, new long[files.Count]);
        var offsets = new List<long>();
        foreach (var (_, bytes) in files)
        {
            offsets.Add(pack.Position);
            w.Write(bytes);
        }
        pack.Position = directory;
        Directory3(w, files, offsets.ToArray());
        Directory.CreateDirectory(Path.GetDirectoryName(file)!);
        File.WriteAllBytes(file, pack.ToArray());
        Console.WriteLine($"Wrote {file}");
    }

    private static void Directory3(BinaryWriter w, List<(string Path, byte[] Bytes)> files, long[] offsets)
    {
        w.Write(files.Count);
        for (var i = 0; i < files.Count; ++i)
        {
            var path = Encoding.UTF8.GetBytes(files[i].Path);
            w.Write(path.Length);
            w.Write(path);
            w.Write(offsets[i]);
            w.Write((long)files[i].Bytes.Length);
            w.Write(System.Security.Cryptography.MD5.HashData(files[i].Bytes));
        }
    }

    // player.gd as Godot 3.5 compiles it (GDScriptTokenizerBuffer::parse_code_string):
    //   extends Node2D
    //
    //   export(int) var health = 100
    //   onready var label = $Label
    //
    //   func take_damage(amount):
    //       health -= amount
    //       if health <= 0:
    //           print("dead")
    //       return clamp(health, 0, 100)
    private static byte[] Script3()
    {
        string[] identifiers = { "Node2D", "health", "label", "Label", "take_damage", "amount" };
        // Godot 3's Token numbers, as (type, index, line): identifiers (1), constants (2), built-in
        // types (4: int is 2), built-in functions (5: clamp is 53 and print 63 in Godot 3.2 and newer)
        // and newlines (89, with the next line's indentation).
        var tokens = new List<(int Type, int Index, int Line)>
        {
            (51, 0, 1), (1, 0, 1), (89, 0, 1),
            (56, 0, 3), (80, 0, 3), (4, 2, 3), (81, 0, 3), (59, 0, 3), (1, 1, 3), (23, 0, 3), (2, 0, 3), (89, 0, 3),
            (53, 0, 4), (59, 0, 4), (1, 2, 4), (23, 0, 4), (87, 0, 4), (1, 3, 4), (89, 0, 4),
            (48, 0, 6), (1, 4, 6), (80, 0, 6), (1, 5, 6), (81, 0, 6), (86, 0, 6), (89, 1, 6),
            (1, 1, 7), (25, 0, 7), (1, 5, 7), (89, 1, 7),
            (38, 0, 8), (1, 1, 8), (10, 0, 8), (2, 1, 8), (86, 0, 8), (89, 2, 8),
            (5, 63, 9), (80, 0, 9), (2, 2, 9), (81, 0, 9), (89, 1, 9),
            (46, 0, 10), (5, 53, 10), (80, 0, 10), (1, 1, 10), (82, 0, 10), (2, 1, 10), (82, 0, 10), (2, 0, 10), (81, 0, 10),
            (89, 0, 10), (96, 0, 11),
        };
        // The first token on each line, with its line.
        var lines = new List<(int Token, int Line)>();
        for (var i = 0; i < tokens.Count; ++i)
        {
            if (lines.Count == 0 || lines[^1].Line != tokens[i].Line) lines.Add((i, tokens[i].Line));
        }
        using var file = new MemoryStream();
        using var w = new BinaryWriter(file);
        w.Write("GDSC"u8.ToArray());
        w.Write(13);
        w.Write(identifiers.Length);
        w.Write(3);  // constants
        w.Write(lines.Count);
        w.Write(tokens.Count);
        foreach (var id in identifiers)
        {
            var bytes = Encoding.UTF8.GetBytes(id).Append((byte)0).ToArray();
            w.Write(bytes.Length);
            foreach (var b in bytes) w.Write((byte)(b ^ 0xB6));
        }
        w.Write(2); w.Write(100);  // int 100
        w.Write(2); w.Write(0);    // int 0
        w.Write(4); w.Write(4); w.Write("dead"u8.ToArray());  // String "dead"
        foreach (var (token, line) in lines)
        {
            w.Write(token);
            w.Write(line);
        }
        foreach (var (type, index, _) in tokens)
        {
            var value = (uint)(type | index << 8);
            if (value > 0x7F) w.Write(value | 0x80);
            else w.Write((byte)value);
        }
        return file.ToArray();
    }

    // A Godot 3 StreamTexture: 2x2 raw RGBA8 (red top row, blue bottom), or 2x1 lossless as PNG
    // ("PNG " and the PNG file, one mipmap): green, then white.
    private static byte[] StreamTexture(bool png)
    {
        using var file = new MemoryStream();
        using var w = new BinaryWriter(file);
        w.Write("GDST"u8.ToArray());
        w.Write((ushort)2); w.Write((ushort)0);
        w.Write((ushort)(png ? 1 : 2)); w.Write((ushort)0);
        w.Write(7u);  // texture flags (mipmaps, repeat, filter)
        if (png)
        {
            w.Write(1u << 20);  // FORMAT_BIT_PNG
            var image = "PNG "u8.ToArray().Concat(Png(2, 1, new byte[] { 0, 255, 0, 255, 255, 255, 255, 255 })).ToArray();
            w.Write(1u);        // mipmaps
            w.Write((uint)image.Length);
            w.Write(image);
        }
        else
        {
            w.Write(5u);  // Image::FORMAT_RGBA8
            w.Write(new byte[] { 255, 0, 0, 255, 255, 0, 0, 255, 0, 0, 255, 255, 0, 0, 255, 255 });
        }
        return file.ToArray();
    }

    private static void Write(string file, int format)
    {
        var files = new List<(string Path, byte[] Bytes)>
        {
            ("res://player.gd.remap", Encoding.UTF8.GetBytes("[remap]\n\npath=\"res://player.gdc\"\n")),
            ("res://player.gdc", Script()),
            ("res://icon.png.import", Encoding.UTF8.GetBytes(
                "[remap]\n\nimporter=\"texture\"\ntype=\"CompressedTexture2D\"\npath=\"res://.godot/imported/icon.png-0123.ctex\"\n")),
            ("res://.godot/imported/icon.png-0123.ctex", Texture()),
            ("res://logo.png.import", Encoding.UTF8.GetBytes(
                "[remap]\n\nimporter=\"texture\"\ntype=\"CompressedTexture2D\"\npath=\"res://.godot/imported/logo.png-1.ctex\"\n")),
            ("res://.godot/imported/logo.png-1.ctex", PngTexture()),
            ("res://bump.png.import", Encoding.UTF8.GetBytes(
                "[remap]\n\nimporter=\"texture\"\npath.s3tc=\"res://.godot/imported/bump.png-1.s3tc.ctex\"\n")),
            ("res://.godot/imported/bump.png-1.s3tc.ctex", NormalMapTexture()),
            ("res://data/items.json", Encoding.UTF8.GetBytes("{\"sword\": 12}")),
            ("res://sounds/shot.wav.import", Encoding.UTF8.GetBytes(
                "[remap]\n\nimporter=\"wav\"\npath=\"res://.godot/imported/shot.wav-1.sample\"\n")),
            ("res://.godot/imported/shot.wav-1.sample", QoaSound()),
            ("res://sounds/music.ogg.import", Encoding.UTF8.GetBytes(
                "[remap]\n\nimporter=\"oggvorbisstr\"\npath=\"res://.godot/imported/music.ogg-1.oggvorbisstr\"\n")),
            ("res://.godot/imported/music.ogg-1.oggvorbisstr", OggSound()),
            ("res://models/box.glb.import", Encoding.UTF8.GetBytes(
                "[remap]\n\nimporter=\"scene\"\npath=\"res://.godot/imported/box.glb-1.scn\"\n")),
            ("res://.godot/imported/box.glb-1.scn", MeshScene()),
        };

        using var pack = new MemoryStream();
        using var w = new BinaryWriter(pack);
        w.Write(Encoding.ASCII.GetBytes("GDPC"));
        w.Write(format);                     // pack format
        w.Write(4); w.Write(5); w.Write(0);  // Godot 4.5.0
        w.Write(format == 2 ? 2u : 0u);      // flags (format 2: the files' offsets are from the pack's start)
        var fileBaseAt = pack.Position;
        w.Write(0L);                         // where the files start (filled in below)
        var directoryAt = pack.Position;
        if (format >= 3) w.Write(0L);        // where the directory starts (filled in below)
        w.Write(new byte[16 * 4]);           // reserved
        // Format 2: the directory comes first (its size is known: it's written again below).
        var directory = pack.Position;
        if (format == 2) WriteDirectory(w, files, new long[files.Count]);
        var fileBase = pack.Position;
        var offsets = new List<long>();
        foreach (var (_, bytes) in files)
        {
            offsets.Add(pack.Position - fileBase);
            w.Write(bytes);
            while (pack.Position % 16 != 0) w.Write((byte)0);
        }
        if (format >= 3) directory = pack.Position;
        var end = pack.Position;
        pack.Position = directory;
        WriteDirectory(w, files, offsets.ToArray());
        pack.Position = fileBaseAt;
        w.Write(fileBase);
        if (format >= 3)
        {
            pack.Position = directoryAt;
            w.Write(directory);
        }
        pack.SetLength(Math.Max(end, pack.Length));
        Directory.CreateDirectory(Path.GetDirectoryName(file)!);
        File.WriteAllBytes(file, pack.ToArray());
        Console.WriteLine($"Wrote {file}");
    }

    // player.gd, compiled (token format 101, Godot 4.5, not compressed), indented with 2 spaces:
    //   extends Node
    //   var speed: int = 5
    //   func _ready():
    //     if speed > 1:
    //       print("hi")
    //     speed = 2
    // As Godot writes it: no newline or indent tokens, but each line's first token and its column
    // (from 1; the first token's isn't kept).
    private static byte[] Script()
    {
        // Godot's token types used here (GDScriptTokenizer::Token::Type).
        const int Identifier = 2, Literal = 3, Greater = 6, Equal = 28, If = 40, Extends = 59, Func = 60, Var = 70,
            ParenOpen = 77, ParenClose = 78, Colon = 84;
        string[] identifiers = { "Node", "speed", "int", "_ready", "print" };
        var tokens = new List<(int Type, int Index, int Line)>
        {
            (Extends, 0, 1), (Identifier, 0, 1),
            (Var, 0, 2), (Identifier, 1, 2), (Colon, 0, 2), (Identifier, 2, 2), (Equal, 0, 2), (Literal, 0, 2),
            (Func, 0, 3), (Identifier, 3, 3), (ParenOpen, 0, 3), (ParenClose, 0, 3), (Colon, 0, 3),
            (If, 0, 4), (Identifier, 1, 4), (Greater, 0, 4), (Literal, 2, 4), (Colon, 0, 4),
            (Identifier, 4, 5), (ParenOpen, 0, 5), (Literal, 1, 5), (ParenClose, 0, 5),
            (Identifier, 1, 6), (Equal, 0, 6), (Literal, 3, 6),
        };
        (int Token, int Line, int Column)[] lines = { (2, 2, 1), (8, 3, 1), (13, 4, 3), (18, 5, 5), (22, 6, 3) };

        using var body = new MemoryStream();
        using var w = new BinaryWriter(body);
        w.Write(identifiers.Length);
        w.Write(4);  // constants
        w.Write(lines.Length);
        w.Write(tokens.Count);
        foreach (var id in identifiers)
        {
            w.Write(id.Length);
            foreach (var c in id)
            {
                foreach (var b in BitConverter.GetBytes((int)c)) w.Write((byte)(b ^ 0xB6));
            }
        }
        w.Write(2); w.Write(5);                                   // int 5
        w.Write(4); w.Write(2); w.Write("hi"u8.ToArray()); w.Write((short)0);  // "hi"
        w.Write(2); w.Write(1);                                   // int 1
        w.Write(2); w.Write(2);                                   // int 2
        foreach (var l in lines) { w.Write(l.Token); w.Write(l.Line); }
        foreach (var l in lines) { w.Write(l.Token); w.Write(l.Column); }
        foreach (var t in tokens)
        {
            w.Write((uint)(t.Type | 0x80 | t.Index << 8));
            w.Write(t.Line);
        }

        using var file = new MemoryStream();
        using var f = new BinaryWriter(file);
        f.Write("GDSC"u8.ToArray());
        f.Write(101);
        f.Write(0);  // not compressed
        f.Write(body.ToArray());
        return file.ToArray();
    }

    // ---- Binary resources (resource_format_binary.cpp, format 6) --------------------------------

    private delegate void Value(BinaryWriter w);

    private static void Text(BinaryWriter w, string s)
    {
        var b = Encoding.UTF8.GetBytes(s);
        w.Write(b.Length + 1);
        w.Write(b);
        w.Write((byte)0);
    }
    private static Value Int(int v) => w => { w.Write(3); w.Write(v); };
    private static Value Real(float v) => w => { w.Write(4); w.Write(v); };
    private static Value Str(string v) => w => { w.Write(5); Text(w, v); };
    private static Value Ref(int index) => w => { w.Write(24); w.Write(2); w.Write(index); };
    private static Value Floats(int type, params float[] v) => w => { w.Write(type); foreach (var f in v) w.Write(f); };
    private static Value Bytes(byte[] v) => w =>
    {
        w.Write(31);
        w.Write(v.Length);
        w.Write(v);
        w.Write(new byte[(4 - v.Length % 4) % 4]);
    };
    private static Value Longs(params long[] v) => w => { w.Write(48); w.Write(v.Length); foreach (var x in v) w.Write(x); };
    private static Value List(params Value[] items) => w => { w.Write(30); w.Write(items.Length); foreach (var i in items) i(w); };
    private static Value Dict(params (string Key, Value Value)[] items) => w =>
    {
        w.Write(26);
        w.Write(items.Length);
        foreach (var (k, v) in items)
        {
            Str(k)(w);
            v(w);
        }
    };

    // Its parts, the main one last, each a type and its properties.
    private static byte[] Resource(params (string Type, (string Name, Value Value)[] Props)[] parts)
    {
        var names = parts.SelectMany(p => p.Props.Select(x => x.Name)).Distinct().ToList();
        using var file = new MemoryStream();
        using var w = new BinaryWriter(file);
        w.Write("RSRC"u8.ToArray());
        w.Write(0); w.Write(0);              // little-endian, 32-bit reals
        w.Write(4); w.Write(5); w.Write(6);  // Godot 4.5, format 6
        Text(w, parts[^1].Type);
        w.Write(0L);                         // no import metadata
        w.Write(1);                          // flags: parts named
        w.Write(0L);                         // uid
        w.Write(new byte[11 * 4]);
        w.Write(names.Count);
        foreach (var n in names) Text(w, n);
        w.Write(0);                          // no outside resources
        w.Write(parts.Length);
        var offsetAt = new List<long>();
        for (var i = 0; i < parts.Length; ++i)
        {
            Text(w, $"local://{parts[i].Type}_{i}");
            offsetAt.Add(file.Position);
            w.Write(0L);
        }
        for (var i = 0; i < parts.Length; ++i)
        {
            var at = file.Position;
            file.Position = offsetAt[i];
            w.Write(at);
            file.Position = at;
            Text(w, parts[i].Type);
            w.Write(parts[i].Props.Length);
            foreach (var (name, value) in parts[i].Props)
            {
                w.Write(names.IndexOf(name));
                value(w);
            }
        }
        return file.ToArray();
    }

    // A QOA sound: one channel, 22050 Hz, 20 samples. Nothing to predict from, and every residual
    // the smallest step up (scale 0, quantised 0: +1), so each sample is 1.
    private static byte[] QoaSound()
    {
        var qoa = new List<byte>();
        void Be(ulong v, int bytes)
        {
            for (var i = bytes - 1; i >= 0; --i) qoa.Add((byte)(v >> (i * 8)));
        }
        qoa.AddRange("qoaf"u8.ToArray());
        Be(20, 4);
        Be(1UL << 56 | 22050UL << 32 | 20UL << 16 | (8 + 16 + 8), 8);  // channels, rate, samples, frame size
        Be(0, 8);  // history
        Be(0, 8);  // weights
        Be(0, 8);  // one slice
        return Resource(("AudioStreamWAV", new[] { ("data", Bytes(qoa.ToArray())), ("format", Int(3)) }));
    }

    // An Ogg sound as Godot keeps it: packets page by page. The third page's packet (70,000 bytes)
    // is over what one Ogg page holds, so it has to go over two.
    private static byte[] OggSound()
    {
        var big = new byte[70000];
        for (var i = 0; i < big.Length; ++i) big[i] = (byte)i;
        return Resource(
            ("OggPacketSequence", new[]
            {
                ("packet_data", List(List(Bytes(new byte[30])), List(Bytes(new byte[10]), Bytes(new byte[20])), List(Bytes(big)))),
                ("granule_positions", Longs(0, 0, 4410)),
                ("sampling_rate", Real(44100)),
            }),
            ("AudioStreamOggVorbis", new[] { ("packet_sequence", Ref(0)) }));
    }

    // A scene with a mesh: one triangle (Godot 4.2's layout: positions, then normals; UVs in the
    // attributes), and its shadow copy, which isn't a model of its own.
    private static byte[] MeshScene()
    {
        var vertices = new MemoryStream();
        var v = new BinaryWriter(vertices);
        foreach (var f in new float[] { 0, 0, 0, 1, 0, 0, 0, 2, 0 }) v.Write(f);
        for (var i = 0; i < 3; ++i) { v.Write((ushort)32768); v.Write((ushort)32768); }  // normals: +z (as near as 16 bits get)
        var uvs = new MemoryStream();
        var u = new BinaryWriter(uvs);
        foreach (var f in new float[] { 0, 0, 1, 0, 0, 1 }) u.Write(f);
        var indices = new MemoryStream();
        var x = new BinaryWriter(indices);
        foreach (var i in new ushort[] { 0, 2, 1 }) x.Write(i);  // clockwise from the front (+z), as Godot has it
        const long format = 1 | 2 | 16 | 4096 | 1L << 35;  // position, normal, UV, indices; Godot 4.2's layout
        var shape = new MemoryStream();
        foreach (var f in new float[] { 0, 0, 0, 1, 0, 0, 0, 2, 0 }) shape.Write(BitConverter.GetBytes(f));
        Value Surface(long fmt, byte[] vd, byte[]? ad) => Dict(new[]
        {
            ("format", (Value)(w => { w.Write(40); w.Write(fmt); })),
            ("primitive", Int(3)),
            ("vertex_data", Bytes(vd)),
            ("vertex_count", Int(3)),
            ("aabb", Floats(15, 0, 0, 0, 1, 2, 0)),
            ("index_data", Bytes(indices.ToArray())),
            ("index_count", Int(3)),
            ("name", Str("Wood")),
        }.Concat(ad != null ? new[] { ("attribute_data", Bytes(ad)) } : Array.Empty<(string, Value)>()).ToArray());
        return Resource(
            ("ArrayMesh", new[] { ("_surfaces", List(Surface(1 | 4096 | 1L << 35, shape.ToArray(), null))) }),
            ("ArrayMesh", new[]
            {
                ("resource_name", Str("Box")),
                ("_surfaces", List(Surface(format, vertices.ToArray(), uvs.ToArray()))),
                ("shadow_mesh", Ref(0)),
            }),
            ("PackedScene", new[] { ("_bundled", Dict()) }));
    }

    private static void WriteDirectory(BinaryWriter w, List<(string Path, byte[] Bytes)> files, long[] offsets)
    {
        w.Write(files.Count);
        for (var i = 0; i < files.Count; ++i)
        {
            var path = Encoding.UTF8.GetBytes(files[i].Path);
            var padded = (path.Length + 3) / 4 * 4;
            w.Write(padded);
            w.Write(path);
            w.Write(new byte[padded - path.Length]);
            w.Write(offsets[i]);
            w.Write((long)files[i].Bytes.Length);
            w.Write(System.Security.Cryptography.MD5.HashData(files[i].Bytes));
            w.Write(0u);            // flags
        }
    }

    // A 2x1 texture imported lossless as PNG, as ResourceImporterTexture::save_to_ctex_format writes
    // it: the PNG file after Godot's own "PNG " (Image::png_packer). Green, then white.
    private static byte[] PngTexture()
    {
        var png = Png(2, 1, new byte[] { 0, 255, 0, 255, 255, 255, 255, 255 });
        using var file = new MemoryStream();
        using var w = new BinaryWriter(file);
        w.Write("GST2"u8.ToArray());
        w.Write(1);                // version
        w.Write(2); w.Write(1);    // size
        w.Write(0); w.Write(-1);   // flags, mipmap limit
        w.Write(new byte[12]);     // reserved
        w.Write(1);                // DATA_FORMAT_PNG
        w.Write((ushort)2); w.Write((ushort)1);
        w.Write(0);                // mipmaps
        w.Write(5);                // Image::FORMAT_RGBA8
        w.Write(png.Length + 4);
        w.Write("PNG "u8.ToArray());
        w.Write(png);
        return file.ToArray();
    }

    private static uint Crc(byte[] bytes)
    {
        var crc = 0xFFFFFFFFu;
        foreach (var b in bytes)
        {
            crc ^= b;
            for (var k = 0; k < 8; ++k) crc = (crc & 1) != 0 ? 0xEDB88320u ^ (crc >> 1) : crc >> 1;
        }
        return ~crc;
    }

    // An RGBA PNG file.
    private static byte[] Png(int width, int height, byte[] rgba)
    {
        static void Chunk(BinaryWriter w, string type, byte[] data)
        {
            var t = Encoding.ASCII.GetBytes(type);
            w.Write(System.Buffers.Binary.BinaryPrimitives.ReverseEndianness(data.Length));
            w.Write(t);
            w.Write(data);
            w.Write(System.Buffers.Binary.BinaryPrimitives.ReverseEndianness(Crc(t.Concat(data).ToArray())));
        }
        var raw = new MemoryStream();
        for (var y = 0; y < height; ++y)
        {
            raw.WriteByte(0);
            raw.Write(rgba, y * width * 4, width * 4);
        }
        var z = new MemoryStream();
        using (var zs = new System.IO.Compression.ZLibStream(z, System.IO.Compression.CompressionLevel.Optimal, true)) zs.Write(raw.ToArray());
        var header = new byte[13];
        System.Buffers.Binary.BinaryPrimitives.WriteInt32BigEndian(header, width);
        System.Buffers.Binary.BinaryPrimitives.WriteInt32BigEndian(header.AsSpan(4), height);
        header[8] = 8;  // bits
        header[9] = 6;  // RGBA
        using var file = new MemoryStream();
        using var w = new BinaryWriter(file);
        w.Write(new byte[] { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A });
        Chunk(w, "IHDR", header);
        Chunk(w, "IDAT", z.ToArray());
        Chunk(w, "IEND", Array.Empty<byte>());
        return file.ToArray();
    }

    // A 4x4 normal map as Godot compresses them for PC: DXT5 with green moved into alpha
    // (Image::FORMAT_DXT5_RA_AS_RG). One block: red 255, "alpha" (the green) 200.
    private static byte[] NormalMapTexture()
    {
        using var file = new MemoryStream();
        using var w = new BinaryWriter(file);
        w.Write("GST2"u8.ToArray());
        w.Write(1);                // version
        w.Write(4); w.Write(4);    // size
        w.Write(0); w.Write(-1);   // flags, mipmap limit
        w.Write(new byte[12]);     // reserved
        w.Write(0);                // the image's own data
        w.Write((ushort)4); w.Write((ushort)4);
        w.Write(0);                // mipmaps
        w.Write(34);               // Image::FORMAT_DXT5_RA_AS_RG
        w.Write(new byte[] { 200, 200, 0, 0, 0, 0, 0, 0 });            // alpha: 200 everywhere
        w.Write((ushort)0xF800); w.Write((ushort)0xF800); w.Write(0);  // colour: red everywhere
        return file.ToArray();
    }

    // A 2x2 texture kept as raw RGBA8: the top row red, the bottom row blue.
    private static byte[] Texture()
    {
        using var file = new MemoryStream();
        using var w = new BinaryWriter(file);
        w.Write("GST2"u8.ToArray());
        w.Write(1);                // version
        w.Write(2); w.Write(2);    // size
        w.Write(0); w.Write(0);    // flags, mipmap limit
        w.Write(new byte[12]);     // reserved
        w.Write(0);                // the image's own data
        w.Write((ushort)2); w.Write((ushort)2);
        w.Write(0);                // mipmaps
        w.Write(5);                // Image::FORMAT_RGBA8
        w.Write(new byte[] { 255, 0, 0, 255, 255, 0, 0, 255, 0, 0, 255, 255, 0, 0, 255, 255 });
        return file.ToArray();
    }
}
