// Godot 3 GDScript as text again, from the binary tokens games ship (.gdc: "GDSC", token version 13,
// Godot 3.1 to 3.6). The format follows Godot 3's own GDScriptTokenizerBuffer (MIT): identifiers,
// constants, the line each line's first token is on, then the tokens; a newline token carries the
// next line's indentation. Comments aren't kept in the file, and spacing is MMOD's.

using System.Buffers.Binary;
using System.Text;

namespace MMOD.Dump;

internal static class GodotScript3
{
    // GDScriptTokenizer::Token in Godot 3.1 to 3.6 (all token version 13). "id", "lit", "type" and
    // "fn" stand for an identifier, a constant, a built-in type and a built-in function.
    private static readonly string[] Tokens =
    {
        "", "id", "lit", "self", "type", "fn",
        "in", "==", "!=", "<", "<=", ">", ">=", "and", "or", "not",
        "+", "-", "*", "/", "%", "<<", ">>",
        "=", "+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=", "|=", "^=",
        "&", "|", "^", "~",
        "if", "elif", "else", "for", "while", "break", "continue", "pass", "return", "match",
        "func", "class", "class_name", "extends", "is", "onready", "tool", "static", "export", "setget", "const", "var",
        "as", "void", "enum", "preload", "assert", "yield", "signal", "breakpoint",
        "remote", "sync", "master", "slave", "puppet", "remotesync", "mastersync", "puppetsync",
        "[", "]", "{", "}", "(", ")", ",", ";", ".", "?", ":", "$", "->",
        "\n", "PI", "TAU", "_", "INF", "NAN", "<error>", "<eof>", "",
    };

    // Variant::Type's names (built-in types).
    private static readonly string[] Types =
    {
        "null", "bool", "int", "float", "String", "Vector2", "Rect2", "Vector3", "Transform2D", "Plane", "Quat", "AABB",
        "Basis", "Transform", "Color", "NodePath", "RID", "Object", "Dictionary", "Array", "PoolByteArray",
        "PoolIntArray", "PoolRealArray", "PoolStringArray", "PoolVector2Array", "PoolVector3Array", "PoolColorArray",
    };

    // GDScriptFunctions::Function's names: Godot 3.2 and newer (3.5 added deep_equal at the end).
    private static readonly string[] Functions32 =
    {
        "sin", "cos", "tan", "sinh", "cosh", "tanh", "asin", "acos", "atan", "atan2", "sqrt", "fmod", "fposmod", "posmod",
        "floor", "ceil", "round", "abs", "sign", "pow", "log", "exp", "is_nan", "is_inf", "is_equal_approx",
        "is_zero_approx", "ease", "decimals", "step_decimals", "stepify", "lerp", "lerp_angle", "inverse_lerp",
        "range_lerp", "smoothstep", "move_toward", "dectime", "randomize", "randi", "randf", "rand_range", "seed",
        "rand_seed", "deg2rad", "rad2deg", "linear2db", "db2linear", "polar2cartesian", "cartesian2polar", "wrapi",
        "wrapf", "max", "min", "clamp", "nearest_po2", "weakref", "funcref", "convert", "typeof", "type_exists", "char",
        "ord", "str", "print", "printt", "prints", "printerr", "printraw", "print_debug", "push_error", "push_warning",
        "var2str", "str2var", "var2bytes", "bytes2var", "range", "load", "inst2dict", "dict2inst", "validate_json",
        "parse_json", "to_json", "hash", "Color8", "ColorN", "print_stack", "get_stack", "instance_from_id", "len",
        "is_instance_valid", "deep_equal",
    };

    // Godot 3.1's (fewer, so the numbers differ).
    private static readonly string[] Functions31 =
    {
        "sin", "cos", "tan", "sinh", "cosh", "tanh", "asin", "acos", "atan", "atan2", "sqrt", "fmod", "fposmod", "floor",
        "ceil", "round", "abs", "sign", "pow", "log", "exp", "is_nan", "is_inf", "ease", "decimals", "stepify", "lerp",
        "inverse_lerp", "range_lerp", "smoothstep", "dectime", "randomize", "randi", "randf", "rand_range", "seed",
        "rand_seed", "deg2rad", "rad2deg", "linear2db", "db2linear", "polar2cartesian", "cartesian2polar", "wrapi",
        "wrapf", "max", "min", "clamp", "nearest_po2", "weakref", "funcref", "convert", "typeof", "type_exists", "char",
        "str", "print", "printt", "prints", "printerr", "printraw", "print_debug", "push_error", "push_warning",
        "var2str", "str2var", "var2bytes", "bytes2var", "range", "load", "inst2dict", "dict2inst", "validate_json",
        "parse_json", "to_json", "hash", "Color8", "ColorN", "print_stack", "get_stack", "instance_from_id", "len",
        "is_instance_valid",
    };

    public static int Version(byte[] file) => file.Length >= 8 ? BinaryPrimitives.ReadInt32LittleEndian(file.AsSpan(4)) : 0;

    // `engine`: the pack's engine version ("3.5.2"), which says which built-in functions there are.
    public static string Decompile(byte[] file, string engine)
    {
        if (!GodotScript.IsBinaryTokens(file) || file.Length < 24) throw new InvalidDataException("not a compiled GDScript");
        var version = Version(file);
        if (version != 13)
        {
            throw new NotSupportedException(version < 13
                ? $"GDScript token version {version} (Godot 3.0's compiled scripts aren't supported)"
                : $"GDScript token version {version}");
        }
        var functions = engine.StartsWith("3.1.") || engine == "3.1" ? Functions31 : Functions32;
        var buf = file;
        var at = 8;
        int I32() { var v = BinaryPrimitives.ReadInt32LittleEndian(buf.AsSpan(at)); at += 4; return v; }
        var identifierCount = I32();
        var constantCount = I32();
        var lineCount = I32();
        var tokenCount = I32();
        if (identifierCount < 0 || constantCount < 0 || lineCount < 0 || tokenCount < 0) throw new InvalidDataException("bad counts");

        var identifiers = new string[identifierCount];
        for (var i = 0; i < identifierCount; ++i)
        {
            var length = I32();
            var bytes = new byte[length];
            for (var j = 0; j < length; ++j) bytes[j] = (byte)(buf[at + j] ^ 0xB6);
            at += length;
            var end = Array.IndexOf(bytes, (byte)0);
            identifiers[i] = Encoding.UTF8.GetString(bytes, 0, end < 0 ? length : end);
        }
        var constants = new string[constantCount];
        for (var i = 0; i < constantCount; ++i) constants[i] = GodotScript.Variant3(buf, ref at);
        // The line of each token that starts one.
        var lines = new SortedDictionary<int, int>();
        for (var i = 0; i < lineCount; ++i)
        {
            var token = I32();
            lines[token] = I32() & 0xFFFFFF;
        }
        var tokens = new uint[tokenCount];
        for (var i = 0; i < tokenCount; ++i)
        {
            if ((buf[at] & 0x80) != 0)
            {
                tokens[i] = BinaryPrimitives.ReadUInt32LittleEndian(buf.AsSpan(at)) & ~0x80u;
                at += 4;
            }
            else
            {
                tokens[i] = buf[at];
                at += 1;
            }
        }

        var text = new StringBuilder();
        text.Append("# Decompiled by MMOD from the game's compiled script: comments and some spacing are lost.\n");
        var blocks = new List<int>();  // the indentation of the open blocks
        var depth = 0;
        var brackets = 0;
        var line = 0;
        int? newline = null;  // a newline was read, with the next line's indentation
        string? previous = null;
        var previousType = "";
        var twoBack = "";
        for (var i = 0; i < tokenCount; ++i)
        {
            var type = (int)(tokens[i] & 0xFF);
            var index = (int)(tokens[i] >> 8);
            var name = type < Tokens.Length ? Tokens[type] : "?";
            if (lines.TryGetValue(i, out var tokenLine) && previous == null) line = tokenLine;
            if (name == "\n")
            {
                newline = index;
                continue;
            }
            if (name is "<eof>" or "") continue;
            var word = name switch
            {
                "id" => index < identifiers.Length ? identifiers[index] : "?",
                "lit" => index < constants.Length ? constants[index] : "?",
                "type" => index < Types.Length ? Types[index] : "?",
                "fn" => index < functions.Length ? functions[index] : "?",
                _ => name,
            };
            if (previous != null && newline != null)
            {
                // Blank lines kept (up to two), from the line numbers.
                var blank = lines.TryGetValue(i, out var next) && next > line + 1 ? Math.Min(next - line - 1, 2) : 0;
                text.Append('\n', 1 + blank);
                if (brackets == 0)
                {
                    depth = Indent(blocks, newline.Value);
                    text.Append('\t', depth);
                }
                else
                {
                    text.Append('\t', depth + 1);  // inside brackets the blocks don't change
                }
                previousType = "";
            }
            else if (previous != null && Space(twoBack, previousType, name))
            {
                text.Append(' ');
            }
            if (lines.TryGetValue(i, out var at2)) line = at2;
            newline = null;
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

    // A deeper line opens a block, a shallower one closes blocks down to it. The line's depth.
    private static int Indent(List<int> stack, int indent)
    {
        if (indent > (stack.Count > 0 ? stack[^1] : 0))
        {
            stack.Add(indent);
        }
        else
        {
            while (stack.Count > 0 && indent < stack[^1]) stack.RemoveAt(stack.Count - 1);
        }
        return stack.Count;
    }

    private static readonly HashSet<string> Values = new() { "id", "lit", ")", "]", "}", "self", "PI", "TAU", "INF", "NAN", "type" };

    private static bool Space(string twoBack, string before, string type)
    {
        if (before is "(" or "[" or "." or "$" or "~") return false;
        if (before is "-" or "+" && !Values.Contains(twoBack)) return false;
        if (type is ")" or "]" or "," or "." or ":" or ";") return false;
        if (before == ":" && type == "=") return false;  // ":="
        if (type is "(" or "[")
        {
            return !(before is "id" or ")" or "]" or "lit" or "self" or "type" or "fn" or "preload" or "assert" or "yield" or
                     "export" or "}");
        }
        return true;
    }
}
