// A small fake Godot 4.5 game's pack for the tests of Tools > Dump game files: a compiled script
// (player.gd as .gdc, with its .remap), a 2x2 texture imported as raw RGBA (icon.png as .ctex, with
// its .import) and a text file. The formats are Godot's own (PackedData, GDScriptTokenizerBuffer,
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
