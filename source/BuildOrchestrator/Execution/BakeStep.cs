using System.Diagnostics;
using System.Security.Cryptography;
using REngine.BuildOrchestrator.Models;

namespace REngine.BuildOrchestrator.Execution;

/// <summary>Result of the bake steps: the summary entry, whether the scripts bake changed any file, and whether the run must stop
/// (a failure that makes building the other targets pointless).</summary>
public sealed class BakeOutcome
{
    public required TargetResult Result { get; init; }
    public bool ScriptsChanged { get; init; }
    public bool Abort { get; init; }
}

/// <summary>The bake steps (Docs/BAKE.md), run between the first build of the bake target and the build of the other targets:
/// prepare the unpacked GameData work copy, bake the rscript Native AOT sources (--bake_scripts), bake the per-map file manifests
/// (--bake_map_files). The exe is the one the bake target just built; it does the baking itself.</summary>
public static class BakeStep
{
    public const string StepName = "bake";

    /// <summary>Folder the bake outputs live in: Build/&lt;Game&gt;/Bake (the CMake default of ENGINE_BAKE_DIR).</summary>
    public static string BakeDir(string repoRootFull, string gameName) => Path.Combine(repoRootFull, "Build", gameName, "Bake");

    /// <summary>The exe CMake produces for a Windows target: Build/&lt;Game&gt;/windows/bin/&lt;GAME_TARGET_NAME&gt;.exe.</summary>
    public static string GameExe(string repoRootFull, string gameName)
    {
        var targetName = System.Text.RegularExpressions.Regex.Replace(gameName, "[^A-Za-z0-9_]", "_");
        return Path.Combine(repoRootFull, "Build", gameName, "windows", "bin", targetName + ".exe");
    }

    public static async Task<BakeOutcome> RunAsync(
        BuildConfig config, BuildTarget bakeTarget, string repoRootFull, string logRootFull, bool dryRun,
        CancellationToken cancellationToken)
    {
        var gameName = bakeTarget.GameName ?? config.GameName;
        var logFilePath = Path.Combine(logRootFull, $"{StepName}.log");
        var bakeDir = BakeDir(repoRootFull, gameName);
        var workDir = Path.Combine(bakeDir, "work");
        var workGameData = Path.Combine(workDir, "GameData");
        var scriptsDir = Path.Combine(bakeDir, "scripts");
        var mapsDir = Path.Combine(bakeDir, "maps");
        var exe = GameExe(repoRootFull, gameName);
        var sourceGameData = Path.Combine(repoRootFull, "source", "Games", gameName, "GameData");
        var finalizeScript = Path.Combine(repoRootFull, "BuildScripts", "finalize_gamedata.py");
        var timeout = TimeSpan.FromSeconds(config.Bake.MapTimeoutSeconds);

        var stopwatch = Stopwatch.StartNew();
        Directory.CreateDirectory(logRootFull);

        // ---- dry run: print the steps, run nothing ----------------------------------------------------------------------------------------
        if (dryRun)
        {
            Console.WriteLine($"[{StepName}] DRY RUN — bake steps after building '{bakeTarget.Name}' (game {gameName}):");
            Console.WriteLine($"[{StepName}]   4. prepare the work copy: python {finalizeScript} {sourceGameData} {workGameData} --unpack-only");
            Console.WriteLine($"[{StepName}]   5. {exe} -headless --bake_scripts={scriptsDir}   (cwd {workDir})");
            Console.WriteLine($"[{StepName}]   6. for every *.bsp in {Path.Combine(workGameData, "maps")} (known only after step 4):");
            Console.WriteLine($"[{StepName}]        {exe} -headless --map=<file>.bsp --bake_map_files={mapsDir}   (cwd {workDir}, killed after {config.Bake.MapTimeoutSeconds} s)");
            Console.WriteLine($"[{StepName}]   7. if a file in {scriptsDir} changed in step 5: build '{bakeTarget.Name}' again");
            Console.WriteLine($"[{StepName}]   8. build the remaining targets");
            return new BakeOutcome { Result = new TargetResult { Name = StepName, Success = true, Duration = TimeSpan.Zero, LogFilePath = logFilePath } };
        }

        // Fresh log for this step; every process below appends to it.
        File.WriteAllText(logFilePath, "");

        BakeOutcome Failed(string message, bool abort) => new()
        {
            Result = new TargetResult { Name = StepName, Success = false, Duration = stopwatch.Elapsed, LogFilePath = logFilePath, ErrorMessage = message },
            Abort = abort,
        };

        if (!File.Exists(exe)) return Failed($"The game exe was not built: {exe}", true);
        if (!Directory.Exists(sourceGameData)) return Failed($"GameData not found: {sourceGameData} (Bake supports the games under source/Games/<GameName>)", true);

        var python = new[] { "python", "python3", "py" }.FirstOrDefault(c => ExecutableCheck.IsAvailable(c));
        if (python is null) return Failed("python not found on the host PATH (needed for finalize_gamedata.py --unpack-only).", true);

        // ---- step 4: the unpacked work copy -----------------------------------------------------------------------------------------------
        Console.WriteLine($"[{StepName}] Preparing the unpacked GameData work copy...");
        var prep = await ProcessRunner.RunAsync(python,
            new List<string> { finalizeScript, sourceGameData, workGameData, "--unpack-only" },
            repoRootFull, logFilePath, StepName, cancellationToken, appendLog: true);
        if (!prep.Success) return Failed($"finalize_gamedata.py --unpack-only failed (exit {prep.ExitCode}) — see {logFilePath}", true);

        // ---- step 5: scripts -------------------------------------------------------------------------------------------------------------
        var before = HashFolder(scriptsDir);
        Directory.CreateDirectory(scriptsDir);
        Console.WriteLine($"[{StepName}] Baking scripts (Native AOT)...");
        var scripts = await ProcessRunner.RunAsync(exe,
            new List<string> { "-headless", $"--bake_scripts={scriptsDir}" },
            workDir, logFilePath, StepName, cancellationToken, appendLog: true);
        if (!scripts.Success) return Failed($"--bake_scripts failed (exit {scripts.ExitCode}) — see {logFilePath}", true);
        var scriptsChanged = !HashFolder(scriptsDir).SequenceEqual(before);
        Console.WriteLine($"[{StepName}] Scripts baked; output {(scriptsChanged ? "changed" : "unchanged")}.");

        // ---- step 6: map manifests -------------------------------------------------------------------------------------------------------
        var failedMaps = new List<string>();
        var mapsFolder = Path.Combine(workGameData, "maps");
        var maps = Directory.Exists(mapsFolder)
            ? Directory.GetFiles(mapsFolder, "*.bsp", SearchOption.TopDirectoryOnly).Select(Path.GetFileName).Where(n => n is not null).Select(n => n!).OrderBy(n => n, StringComparer.OrdinalIgnoreCase).ToList()
            : new List<string>();
        Directory.CreateDirectory(mapsDir);
        foreach (var map in maps)
        {
            var manifest = Path.Combine(mapsDir, Path.GetFileNameWithoutExtension(map) + ".files.txt");
            if (File.Exists(manifest)) File.Delete(manifest);   // a leftover must not hide a failed run
            Console.WriteLine($"[{StepName}] Baking map manifest: {map}");

            using var timeoutCts = new CancellationTokenSource(timeout);
            using var linked = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken, timeoutCts.Token);
            var run = await ProcessRunner.RunAsync(exe,
                new List<string> { "-headless", $"--map={map}", $"--bake_map_files={mapsDir}" },
                workDir, logFilePath, StepName, linked.Token, appendLog: true);

            string? problem = null;
            if (timeoutCts.IsCancellationRequested && !cancellationToken.IsCancellationRequested) problem = $"timed out after {config.Bake.MapTimeoutSeconds} s";
            else if (cancellationToken.IsCancellationRequested) problem = "cancelled";
            else if (run.ExitCode != 0) problem = $"exit code {run.ExitCode}";
            else if (!File.Exists(manifest)) problem = "no manifest written";
            if (problem is not null)
            {
                Console.Error.WriteLine($"[{StepName}] map {map} FAILED: {problem}");
                failedMaps.Add($"{map} ({problem})");
            }
        }

        var message = failedMaps.Count == 0 ? null : $"{failedMaps.Count} map manifest(s) failed: {string.Join(", ", failedMaps)} — see {logFilePath}";
        return new BakeOutcome
        {
            Result = new TargetResult { Name = StepName, Success = failedMaps.Count == 0, Duration = stopwatch.Elapsed, LogFilePath = logFilePath, ErrorMessage = message },
            ScriptsChanged = scriptsChanged,
            Abort = cancellationToken.IsCancellationRequested,
        };
    }

    /// <summary>Relative path -> content hash of every file below the folder (empty when it does not exist), ordered.</summary>
    private static List<string> HashFolder(string folder)
    {
        var result = new List<string>();
        if (!Directory.Exists(folder)) return result;
        foreach (var file in Directory.GetFiles(folder, "*", SearchOption.AllDirectories).OrderBy(f => f, StringComparer.Ordinal))
        {
            using var stream = File.OpenRead(file);
            result.Add(Path.GetRelativePath(folder, file) + ":" + Convert.ToHexString(SHA256.HashData(stream)));
        }
        return result;
    }
}
