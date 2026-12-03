// File names for dumped things: safe for Windows, and never the same twice in a folder.

using System.Text;

namespace MMOD.Dump;

internal sealed class Names
{
    private readonly HashSet<string> used_ = new(StringComparer.OrdinalIgnoreCase);
    private readonly object lock_ = new();

    // A free path under `folder` for `relative` (which may have folders in it, e.g. from a game's
    // own asset paths) with `extension` (".png"); the folders are made.
    public string Take(string folder, string relative, string extension)
    {
        var parts = relative.Replace('\\', '/').Split('/', StringSplitOptions.RemoveEmptyEntries).Select(Clean).Where(p => p.Length > 0).ToList();
        if (parts.Count == 0) parts.Add("unnamed");
        var last = parts[^1];
        if (last.EndsWith(extension, StringComparison.OrdinalIgnoreCase)) last = last[..^extension.Length];
        if (last.Length == 0) last = "unnamed";
        parts.RemoveAt(parts.Count - 1);
        var dir = Path.Combine(new[] { folder }.Concat(parts).ToArray());
        lock (lock_)
        {
            var path = Path.Combine(dir, last + extension);
            for (var n = 2; used_.Contains(path); ++n) path = Path.Combine(dir, $"{last}_{n}{extension}");
            used_.Add(path);
            Directory.CreateDirectory(dir);
            return path;
        }
    }

    private static readonly HashSet<string> Reserved = new(StringComparer.OrdinalIgnoreCase)
    {
        "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
        "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
    };

    public static string Clean(string name)
    {
        var bad = Path.GetInvalidFileNameChars();
        var sb = new StringBuilder(name.Length);
        foreach (var c in name) sb.Append(bad.Contains(c) || c < 32 ? '_' : c);
        var s = sb.ToString().Trim().TrimEnd('.');
        if (s.Length > 120) s = s[..120];
        if (s == "." || s == "..") s = "_";
        if (Reserved.Contains(s.Split('.')[0])) s = "_" + s;
        return s;
    }
}
