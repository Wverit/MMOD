// Godot 4 GDScript as text again, from the binary tokens games ship (.gdc: "GDSC", Godot 4.3 and
// newer). The format follows Godot's own GDScriptTokenizerBuffer (MIT): identifiers, constants,
// each line's first token and its column, then the tokens. Comments aren't kept in the file, and
// spacing is MMOD's; everything else (names, values, lines and indentation) is the game's.

using System.Buffers.Binary;
using System.Globalization;
using System.Text;

namespace MMOD.Dump;

internal static class GodotScript
{
    // Godot's GDScriptTokenizer::Token::Type, as of tokenizer version 101 (Godot 4.5); version 100
    // (Godot 4.3 and 4.4) didn't have "..." yet.
    private static readonly string[] Tokens101 =
    {
        "", "@", "id", "lit",
        "<", "<=", ">", ">=", "==", "!=",
        "and", "or", "not", "&&", "||", "!",
        "&", "|", "~", "^", "<<", ">>",
        "+", "-", "*", "**", "/", "%",
        "=", "+=", "-=", "*=", "**=", "/=", "%=", "<<=", ">>=", "&=", "|=", "^=",
        "if", "elif", "else", "for", "while", "break", "continue", "pass", "return", "match", "when",
        "as", "assert", "await", "breakpoint", "class", "class_name", "const", "enum", "extends", "func", "in", "is",
        "namespace", "preload", "self", "signal", "static", "super", "trait", "var", "void", "yield",
        "[", "]", "{", "}", "(", ")", ",", ";", ".", "..", "...", ":", "$", "->", "_",
        "\n", "<indent>", "<dedent>",
        "PI", "TAU", "INF", "NAN",
        "<conflict>", "`", "?",
        "<error>", "<eof>",
    };

    private static readonly string[] Tokens100 = Tokens101.Where(t => t != "...").ToArray();

    private static readonly HashSet<string> Keywords = new()
    {
        "and", "or", "not", "if", "elif", "else", "for", "while", "break", "continue", "pass", "return", "match", "when",
        "as", "assert", "await", "breakpoint", "class", "class_name", "const", "enum", "extends", "func", "in", "is",
        "namespace", "preload", "self", "signal", "static", "super", "trait", "var", "void", "yield",
    };

    public static bool IsBinaryTokens(byte[] file) => file.Length >= 12 && file[0] == 'G' && file[1] == 'D' && file[2] == 'S' && file[3] == 'C';

    public static string Decompile(byte[] file)
    {
        if (!IsBinaryTokens(file)) throw new InvalidDataException("not a compiled GDScript");
        var version = BinaryPrimitives.ReadInt32LittleEndian(file.AsSpan(4));
        if (version is not (100 or 101)) throw new NotSupportedException($"GDScript token version {version} (Godot 3's compiled scripts aren't supported)");
        var names = version >= 101 ? Tokens101 : Tokens100;
        var size = BinaryPrimitives.ReadInt32LittleEndian(file.AsSpan(8));
        byte[] buf;
        if (size == 0)
        {
            buf = file[12..];
        }
        else
        {
            using var z = new ZstdSharp.Decompressor();
            buf = z.Unwrap(file.AsSpan(12)).ToArray();
            if (buf.Length != size) throw new InvalidDataException("the script didn't unpack to its size");
        }

        var at = 0;
        int I32() { var v = BinaryPrimitives.ReadInt32LittleEndian(buf.AsSpan(at)); at += 4; return v; }
        var identifierCount = I32();
        var constantCount = I32();
        var lineCount = I32();
        if (version == 100) I32();  // unused
        var tokenCount = I32();

        var identifiers = new string[identifierCount];
        for (var i = 0; i < identifierCount; ++i)
        {
            var length = I32();
            var sb = new StringBuilder(length);
            for (var j = 0; j < length; ++j)
            {
                var c = (int)((buf[at] ^ 0xB6) | (buf[at + 1] ^ 0xB6) << 8 | (buf[at + 2] ^ 0xB6) << 16 | (buf[at + 3] ^ 0xB6) << 24);
                sb.Append(char.ConvertFromUtf32(c));
                at += 4;
            }
            identifiers[i] = sb.ToString();
        }
        var constants = new string[constantCount];
        for (var i = 0; i < constantCount; ++i) constants[i] = Variant(buf, ref at);
        var columns = new Dictionary<int, int>();
        var lineStarts = new HashSet<int>();
        for (var i = 0; i < lineCount; ++i)
        {
            lineStarts.Add(I32());
            I32();  // the line (each token has its own too)
        }
        for (var i = 0; i < lineCount; ++i)
        {
            var token = I32();
            columns[token] = I32();
        }

        var text = new StringBuilder();
        text.Append("# Decompiled by MMOD from the game's compiled script: comments and some spacing are lost.\n");
        var line = 1;
        string? previous = null;
        var previousType = "";
        var twoBack = "";
        // Indentation the way Godot reads it back: the columns of the open blocks (a column counts
        // a tab as the game's editor's indent size and a space as one, so it can't simply be divided).
        // Inside brackets the blocks don't change; their lines (and a lambda's) get their own stack.
        var blocks = new List<int>();
        List<int>? inner = null;
        var brackets = 0;
        for (var i = 0; i < tokenCount; ++i)
        {
            uint raw;
            if ((buf[at] & 0x80) != 0)
            {
                raw = BinaryPrimitives.ReadUInt32LittleEndian(buf.AsSpan(at));
                at += 4;
            }
            else
            {
                raw = buf[at];
                at += 1;
            }
            var tokenLine = BinaryPrimitives.ReadInt32LittleEndian(buf.AsSpan(at));
            at += 4;
            var type = (int)(raw & 0x7F);
            var index = (int)(raw >> 8);
            var name = type < names.Length ? names[type] : "?";
            string word = name switch
            {
                "@" => index < identifiers.Length ? identifiers[index] : "@?",
                "id" => index < identifiers.Length ? identifiers[index] : "?",
                "lit" => index < constants.Length ? constants[index] : "?",
                "<error>" => index < constants.Length ? constants[index] : "",
                _ => name,
            };
            if (name is "\n" or "<indent>" or "<dedent>" or "<eof>" or "") continue;

            if (tokenLine > line && previous != null)
            {
                int depth;
                if (!columns.TryGetValue(i, out var column))
                {
                    // A line the script continued with "\" (Godot leaves those out of its table).
                    text.Append(" \\\n");
                    depth = (inner ?? blocks).Count + 1;
                }
                else
                {
                    text.Append('\n', Math.Min(tokenLine - line, 3));
                    if (brackets == 0)
                    {
                        depth = Indent(blocks, column - 1);
                        inner = null;
                    }
                    else
                    {
                        inner ??= new List<int>(blocks);
                        depth = Indent(inner, column - 1);
                    }
                }
                line = tokenLine;
                text.Append('\t', depth);
                previousType = "";
            }
            else if (previous != null && Space(twoBack, previousType, name))
            {
                text.Append(' ');
            }
            if (previous == null && tokenLine > line) line = tokenLine;
            text.Append(word);
            if (name is "(" or "[" or "{") ++brackets;
            else if (name is ")" or "]" or "}" && brackets > 0) --brackets;
            previous = word;
            twoBack = previousType;
            previousType = name;
        }
        text.Append('\n');
        return text.ToString();
    }

    // A line starting at `column` (0-based): a deeper one opens a block, a shallower one closes
    // blocks down to it (GDScriptTokenizerBuffer::scan). The line's depth in tabs.
    private static int Indent(List<int> stack, int column)
    {
        if (column > (stack.Count > 0 ? stack[^1] : 0))
        {
            stack.Add(column);
        }
        else
        {
            while (stack.Count > 0 && column < stack[^1]) stack.RemoveAt(stack.Count - 1);
        }
        return stack.Count;
    }

    private static readonly HashSet<string> Values =new() { "id", "lit", ")", "]", "}", "self", "PI", "TAU", "INF", "NAN" };

    // Whether a space goes between two tokens (Godot's style guide, roughly). `twoBack` tells a
    // sign ("= -1") from a minus ("a - 1").
    private static bool Space(string twoBack, string before, string type)
    {
        if (before is "(" or "[" or "." or "$" or "~" or "!" or "...") return false;
        if (before is "-" or "+" && !Values.Contains(twoBack)) return false;
        if (type is ")" or "]" or "," or "." or ":" or ";") return false;
        if (before == ":" && type == "=") return false;  // ":="
        // A call or an index right after a name, a closing bracket or a value; else a space ("if (", "= [").
        if (type is "(" or "[") return !(before is "id" or ")" or "]" or "lit" or "self" or "super" or "preload" or "assert" or "@" or "}");
        return true;
    }

    // One of the script's constants (Godot's encode_variant): written as GDScript.
    public static string Variant(byte[] b, ref int at)
    {
        var header = BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(at));
        at += 4;
        var wide = (header & (1 << 16)) != 0;
        switch (header & 0xFF)
        {
            case 0:
                return "null";
            case 1:
                at += 4;
                return BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(at - 4)) != 0 ? "true" : "false";
            case 2:
                if (wide)
                {
                    at += 8;
                    return BinaryPrimitives.ReadInt64LittleEndian(b.AsSpan(at - 8)).ToString(CultureInfo.InvariantCulture);
                }
                at += 4;
                return BinaryPrimitives.ReadInt32LittleEndian(b.AsSpan(at - 4)).ToString(CultureInfo.InvariantCulture);
            case 3:
            {
                double v;
                if (wide)
                {
                    v = BinaryPrimitives.ReadDoubleLittleEndian(b.AsSpan(at));
                    at += 8;
                }
                else
                {
                    v = BinaryPrimitives.ReadSingleLittleEndian(b.AsSpan(at));
                    at += 4;
                }
                var s = v.ToString("R", CultureInfo.InvariantCulture);
                return s.Contains('.') || s.Contains('E') || s.Contains('N') || s.Contains('I') ? s.Replace("E", "e") : s + ".0";
            }
            case 4:
                return Quote(String(b, ref at));
            case 21:
                return "&" + Quote(String(b, ref at));
            case 22:
            {
                var first = BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(at));
                if ((first & 0x80000000) == 0) return "^" + Quote(String(b, ref at));
                var names = (int)(first & 0x7FFFFFFF);
                var subnames = BinaryPrimitives.ReadInt32LittleEndian(b.AsSpan(at + 4));
                var flags = BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(at + 8));
                at += 12;
                if ((flags & 2) != 0) ++subnames;
                var parts = new List<string>();
                for (var i = 0; i < names; ++i) parts.Add(String(b, ref at));
                var path = ((flags & 1) != 0 ? "/" : "") + string.Join("/", parts);
                for (var i = 0; i < subnames; ++i) path += ":" + String(b, ref at);
                return "^" + Quote(path);
            }
            default:
                throw new NotSupportedException($"a constant of Variant type {header & 0xFF}");
        }
    }

    // The same in Godot 3 (its Variant types are numbered differently; NodePath is 15).
    public static string Variant3(byte[] b, ref int at)
    {
        var header = BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(at));
        switch (header & 0xFF)
        {
            case <= 4:
                return Variant(b, ref at);
            case 15:
            {
                // Godot 4's NodePath (22) is written the same way.
                var copy = (byte[])b.Clone();
                BinaryPrimitives.WriteUInt32LittleEndian(copy.AsSpan(at), (header & ~0xFFu) | 22);
                return "@" + Variant(copy, ref at)[1..];
            }
            case 5 or 7 or 14:
            {
                at += 4;
                var (name, count) = (header & 0xFF) switch { 5 => ("Vector2", 2), 7 => ("Vector3", 3), _ => ("Color", 4) };
                var parts = new List<string>();
                for (var i = 0; i < count; ++i)
                {
                    var v = BinaryPrimitives.ReadSingleLittleEndian(b.AsSpan(at));
                    at += 4;
                    parts.Add(v.ToString("R", CultureInfo.InvariantCulture));
                }
                return $"{name}({string.Join(", ", parts)})";
            }
            default:
                throw new NotSupportedException($"a constant of Variant type {header & 0xFF}");
        }
    }

    private static string String(byte[] b, ref int at)
    {
        var length = BinaryPrimitives.ReadInt32LittleEndian(b.AsSpan(at));
        at += 4;
        var s = Encoding.UTF8.GetString(b, at, length);
        at += length + (length % 4 == 0 ? 0 : 4 - length % 4);
        return s;
    }

    private static string Quote(string s)
    {
        var sb = new StringBuilder("\"");
        foreach (var c in s)
        {
            sb.Append(c switch
            {
                '\\' => "\\\\",
                '"' => "\\\"",
                '\n' => "\\n",
                '\t' => "\\t",
                '\r' => "\\r",
                _ when c < 32 => $"\\u{(int)c:X4}",
                _ => c.ToString(),
            });
        }
        return sb.Append('"').ToString();
    }
}
