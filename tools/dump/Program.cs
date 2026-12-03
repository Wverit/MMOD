// MMOD-Dump: copies what's in a game's files out into a folder, readable. MMOD runs it with:
//
//   MMOD-Dump <game folder or .exe> <output folder> [--kinds scripts,textures,models,audio,text,other]
//             [--all-assemblies]
//
// It only reads the game's files (never the running game), and never writes into the game's folder.
// What it does goes to standard output, one line each (UTF-8), for MMOD to show:
//
//   engine <what the game is made with>
//   progress <done> <total> <what>
//   wrote <kind> <file, relative to the output folder>
//   note <something the user should know, e.g. what couldn't be dumped and why>
//   done <files written> <bytes written>
//
// On a problem that stops it, a one-line message goes to standard error and the exit code is 2.
// MMOD cancels it by ending the process.

using System.Text;

namespace MMOD.Dump;

internal static class Program
{
    public static readonly string[] AllKinds = { "scripts", "textures", "models", "audio", "text", "other" };

    private static int Main(string[] args)
    {
        Console.OutputEncoding = new UTF8Encoding(false);
        try
        {
            var positional = new List<string>();
            var kinds = new HashSet<string>(AllKinds);
            var allAssemblies = false;
            for (var i = 0; i < args.Length; ++i)
            {
                if (args[i] == "--kinds" && i + 1 < args.Length)
                {
                    kinds = new HashSet<string>(args[++i].Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries));
                    var unknown = kinds.Where(k => !AllKinds.Contains(k)).ToList();
                    if (unknown.Count > 0) return Fail($"Unknown kind {unknown[0]} (kinds: {string.Join(", ", AllKinds)}).");
                }
                else if (args[i] == "--all-assemblies") allAssemblies = true;
                else positional.Add(args[i]);
            }
            if (positional.Count != 2)
            {
                return Fail("Usage: MMOD-Dump <game folder or .exe> <output folder> [--kinds " + string.Join(",", AllKinds) +
                            "] [--all-assemblies]");
            }
            var game = Path.GetFullPath(positional[0]);
            if (File.Exists(game)) game = Path.GetDirectoryName(game)!;
            if (!Directory.Exists(game)) return Fail($"The game's folder {game} isn't there.");
            var output = Path.GetFullPath(positional[1]);
            if (IsInside(output, game)) return Fail("Pick an output folder outside the game's folder (the game's files are left as they are).");
            if (IsInside(game, output)) return Fail("The output folder can't contain the game's folder.");
            Directory.CreateDirectory(output);

            var log = new Log(output);
            var found = Games.Detect(game);
            if (found == null)
            {
                return Fail("MMOD doesn't recognise how this game was made (it knows Unity, Unreal Engine and Godot games). " +
                            "Pick the folder the game's .exe is in.");
            }
            log.Line($"engine {found.Description}");
            found.Dump(new DumpJob(game, output, kinds, allAssemblies, log));
            log.Line($"done {log.Files} {log.Bytes}");
            return 0;
        }
        catch (Exception e)
        {
            return Fail($"The dump stopped: {e.Message}");
        }
    }

    private static int Fail(string message)
    {
        Console.Error.WriteLine(message);
        return 2;
    }

    // Whether `path` is `folder` or somewhere in it.
    public static bool IsInside(string path, string folder)
    {
        var p = Path.TrimEndingDirectorySeparator(Path.GetFullPath(path)) + Path.DirectorySeparatorChar;
        var f = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder)) + Path.DirectorySeparatorChar;
        return p.StartsWith(f, StringComparison.OrdinalIgnoreCase);
    }
}

// What's said to MMOD, and what was written.
internal sealed class Log
{
    private readonly string output_;
    private readonly object lock_ = new();
    public long Files { get; private set; }
    public long Bytes { get; private set; }

    public Log(string output) => output_ = output;

    public void Line(string text)
    {
        lock (lock_)
        {
            Console.Out.WriteLine(text.Replace('\r', ' ').Replace('\n', ' '));
            Console.Out.Flush();
        }
    }

    public void Progress(int done, int total, string what) => Line($"progress {done} {total} {what}");
    public void Note(string text) => Line($"note {text}");

    // A file written: counted and said.
    public void Wrote(string kind, string file)
    {
        long size = 0;
        try { size = new FileInfo(file).Length; } catch (IOException) { }
        lock (lock_)
        {
            ++Files;
            Bytes += size;
        }
        Line($"wrote {kind} {Path.GetRelativePath(output_, file)}");
    }

    // Every file in a folder written by something else (e.g. a decompiled project).
    public void WroteFolder(string kind, string folder)
    {
        foreach (var file in Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories)) Wrote(kind, file);
    }
}

internal sealed record DumpJob(string Game, string Output, HashSet<string> Kinds, bool AllAssemblies, Log Log)
{
    public bool Wants(string kind) => Kinds.Contains(kind);
}

internal abstract class GameFiles
{
    public abstract string Description { get; }
    public abstract void Dump(DumpJob job);
}

internal static class Games
{
    public static GameFiles? Detect(string folder)
    {
        // Unity: <Name>_Data next to <Name>.exe, with the game's data files in it.
        foreach (var data in Directory.EnumerateDirectories(folder, "*_Data"))
        {
            if (!File.Exists(Path.Combine(data, "globalgamemanagers")) && !File.Exists(Path.Combine(data, "data.unity3d")) &&
                !Directory.Exists(Path.Combine(data, "Managed")) && !Directory.Exists(Path.Combine(data, "il2cpp_data")) &&
                !Directory.EnumerateFiles(data, "*.assets").Any())
            {
                continue;
            }
            return new UnityGame(folder, data);
        }
        // Godot: a .pck next to the .exe, or the pack inside the .exe (at its end).
        foreach (var file in Directory.EnumerateFiles(folder, "*.pck").Concat(Directory.EnumerateFiles(folder, "*.exe")))
        {
            GodotPack? pack;
            try
            {
                pack = GodotPack.Open(file);
            }
            catch (IOException)
            {
                continue;
            }
            if (pack != null) return new GodotGame(pack);
        }
        return null;
    }
}
