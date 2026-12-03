// Unity games: <Name>_Data next to <Name>.exe.

using ICSharpCode.Decompiler;
using ICSharpCode.Decompiler.CSharp.ProjectDecompiler;
using ICSharpCode.Decompiler.Metadata;

namespace MMOD.Dump;

internal sealed class UnityGame : GameFiles
{
    private readonly string folder_;
    private readonly string data_;
    private readonly bool il2cpp_;

    public UnityGame(string folder, string data)
    {
        folder_ = folder;
        data_ = data;
        il2cpp_ = File.Exists(Path.Combine(folder, "GameAssembly.dll")) || Directory.Exists(Path.Combine(data, "il2cpp_data"));
    }

    public override string Description => il2cpp_ ? "Unity (IL2CPP)" : "Unity (Mono)";

    public override void Dump(DumpJob job)
    {
        if (job.Wants("scripts")) DumpScripts(job);
        UnityAssets.Dump(job, data_);
    }

    // Assemblies that come with Unity or .NET rather than the game; left out unless all are wanted.
    private static readonly string[] NotTheGames =
    {
        "System", "mscorlib", "netstandard", "Mono.", "UnityEngine", "Unity.", "Microsoft.", "Newtonsoft.", "nunit.",
    };

    public static bool IsGameAssembly(string file)
    {
        var name = Path.GetFileNameWithoutExtension(file);
        return !NotTheGames.Any(prefix => name.Equals(prefix.TrimEnd('.'), StringComparison.OrdinalIgnoreCase) ||
                                          name.StartsWith(prefix, StringComparison.OrdinalIgnoreCase));
    }

    private void DumpScripts(DumpJob job)
    {
        if (il2cpp_)
        {
            job.Log.Note("This is an IL2CPP game: its C# was compiled to machine code, so there's no C# code in its files to " +
                         "dump. Connected to the running game (MMOD's Unity tab), MMOD writes outlines of its classes instead (fields, " +
                         "methods, where their code is); a method can be decompiled (as C) in the Decompile tab.");
            return;
        }
        var managed = Path.Combine(data_, "Managed");
        if (!Directory.Exists(managed))
        {
            job.Log.Note("The game's C# assemblies (the Managed folder) weren't found.");
            return;
        }
        var assemblies = Directory.EnumerateFiles(managed, "*.dll")
                             .Where(f => job.AllAssemblies || IsGameAssembly(f))
                             .OrderBy(f => Path.GetFileName(f).StartsWith("Assembly-CSharp", StringComparison.OrdinalIgnoreCase) ? 0 : 1)
                             .ThenBy(f => f, StringComparer.OrdinalIgnoreCase)
                             .ToList();
        DecompileAll(job, assemblies, managed);
        if (assemblies.Count == 0) job.Log.Note("No game assemblies were found in the Managed folder.");
    }

    // Each of `assemblies` (in `folder`) as a C# project under Scripts.
    public static void DecompileAll(DumpJob job, IReadOnlyList<string> assemblies, string folder)
    {
        var scripts = Path.Combine(job.Output, "Scripts");
        for (var i = 0; i < assemblies.Count; ++i)
        {
            var file = assemblies[i];
            var name = Path.GetFileNameWithoutExtension(file);
            job.Log.Progress(i, assemblies.Count, $"C# code: {name}");
            var target = Path.Combine(scripts, name);
            try
            {
                DecompileProject(file, folder, target);
                job.Log.WroteFolder("scripts", target);
            }
            catch (Exception e) when (e is BadImageFormatException || e is MetadataFileNotSupportedException)
            {
                job.Log.Note($"{name}.dll has no C# code in it (a native library or a stripped assembly); skipped.");
            }
            catch (Exception e)
            {
                job.Log.Note($"{name}.dll couldn't be decompiled: {e.Message}");
            }
        }
        job.Log.Progress(assemblies.Count, assemblies.Count, "C# code");
    }

    // One assembly as a C# project (a .csproj and a .cs file per class, folders per namespace).
    private static void DecompileProject(string file, string managed, string target)
    {
        var module = new PEFile(file);
        var resolver = new UniversalAssemblyResolver(file, false, module.DetectTargetFrameworkId());
        resolver.AddSearchDirectory(managed);
        var settings = new DecompilerSettings
        {
            ThrowOnAssemblyResolveErrors = false,
            UseNestedDirectoriesForNamespaces = true,
        };
        if (Directory.Exists(target)) Directory.Delete(target, true);  // an earlier dump of it
        Directory.CreateDirectory(target);
        var decompiler = new WholeProjectDecompiler(settings, resolver, null, null, null);
        decompiler.DecompileProject(module, target);
    }
}
