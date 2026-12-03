// A small fake Godot 4.5 game's pack for the tests of Tools > Dump game files: a compiled script
// (player.gd as .gdc, with its .remap), a 2x2 texture imported as raw RGBA (icon.png as .ctex, with
// its .import), a text file, two sounds (QOA and Ogg) and a scene with a mesh, as binary resources. The formats are Godot's own (PackedData, GDScriptTokenizerBuffer,
// CompressedTexture2D); MMOD-Dump has to read them back.

using System.Text;

internal static class GodotSample
{
    public static void Write(string file)
    {
        var files = new List<(string Path, byte[] Bytes)>
        {
            ("res://player.gd.remap", Encoding.UTF8.GetBytes("[remap]\n\npath=\"res://player.gdc\"\n")),
            ("res://player.gdc", Script()),
            ("res://icon.png.import", Encoding.UTF8.GetBytes(
                "[remap]\n\nimporter=\"texture\"\ntype=\"CompressedTexture2D\"\npath=\"res://.godot/imported/icon.png-0123.ctex\"\n")),
            ("res://.godot/imported/icon.png-0123.ctex", Texture()),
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
        w.Write(3);                          // pack format (Godot 4.4 and newer)
        w.Write(4); w.Write(5); w.Write(0);  // Godot 4.5.0
        w.Write(0u);                         // flags
        var fileBaseAt = pack.Position;
        w.Write(0L);                         // where the files start (filled in below)
        var directoryAt = pack.Position;
        w.Write(0L);                         // where the directory starts (filled in below)
        w.Write(new byte[16 * 4]);           // reserved
        var fileBase = pack.Position;
        var offsets = new List<long>();
        foreach (var (_, bytes) in files)
        {
            offsets.Add(pack.Position - fileBase);
            w.Write(bytes);
            while (pack.Position % 16 != 0) w.Write((byte)0);
        }
        var directory = pack.Position;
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
            w.Write(new byte[16]);  // MD5 (not checked)
            w.Write(0u);            // flags
        }
        pack.Position = fileBaseAt;
        w.Write(fileBase);
        pack.Position = directoryAt;
        w.Write(directory);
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
