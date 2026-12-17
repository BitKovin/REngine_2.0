using System.Text.Json;
using REngine.BuildOrchestrator.Models;

namespace REngine.BuildOrchestrator.Execution;

/// <summary>Drives every enabled BuildTarget through a BuildRunner — sequentially by
/// default, or with bounded concurrency when config.Parallel is set — and produces a
/// console summary table plus a machine-readable summary.json for CI to parse.</summary>
public sealed class OrchestratorEngine
{
    private readonly BuildConfig _config;
    private readonly BuildRunner _runner;
    private readonly bool _dryRun;
    private readonly bool _forceGameData;
    private readonly string _repoRootFull;
    private readonly string _logRootFull;

    public OrchestratorEngine(BuildConfig config, bool dryRun, bool clean, bool forceGameData)
    {
        _config = config;
        _dryRun = dryRun;
        _forceGameData = forceGameData;
        _runner = new BuildRunner(config, dryRun, clean);
        _repoRootFull = Path.GetFullPath(config.RepoRoot);
        _logRootFull = Path.Combine(_repoRootFull, config.LogDirectory);
    }

    public async Task<List<TargetResult>> RunAsync(List<BuildTarget> targets, CancellationToken cancellationToken)
    {
        var start = DateTimeOffset.Now;
        List<TargetResult> results;

        // With Package.UsedOnly / Package.Bundles the GameData needs the bake's per-map lists, so it is finalized after the bake instead.
        if (_config.FinalizeGameDataOnce && !_config.Package.Any)
        {
            var gameDataResult = await GameDataFinalizer.RunAsync(
                _config, _repoRootFull, _logRootFull, _dryRun, _forceGameData, cancellationToken);

            if (!gameDataResult.Success)
            {
                // Every target depends on this having succeeded (either preloading the shared
                // GameData directly, or copying it in POST_BUILD) — no point spending 20+ minutes
                // building platforms that would all ship broken/missing game data.
                Console.WriteLine();
                Console.Error.WriteLine($"GameData finalize failed — aborting before any platform build started.");
                var abortedResults = new List<TargetResult> { gameDataResult };
                PrintSummary(abortedResults, DateTimeOffset.Now - start);
                WriteSummaryFile(abortedResults);
                return abortedResults;
            }

            Console.WriteLine();
        }

        var earlyResults = new List<TargetResult>();   // the bake target's first build, the bake step, its rebuild

        // Packaged GameData (Docs/PACKAGING.md): finalized once the bake lists exist; false = abort the run.
        async Task<bool> RunPackagedGameDataAsync(BuildTarget? bakeTarget)
        {
            if (!_config.Package.Any) return true;

            var packaged = await GameDataFinalizer.RunAsync(
                _config, _repoRootFull, _logRootFull, _dryRun, _forceGameData, cancellationToken);
            earlyResults.Add(packaged);
            if (packaged.Success && bakeTarget is not null)
            {
                // the bake target was built before the packaged GameData existed: give it its copy now
                var copy = await GameDataFinalizer.CopyToBakeTargetAsync(
                    _config, bakeTarget, _repoRootFull, _logRootFull, _dryRun, cancellationToken);
                earlyResults.Add(copy);
                packaged = copy;
            }
            if (packaged.Success) { Console.WriteLine(); return true; }

            Console.WriteLine();
            Console.Error.WriteLine("GameData packaging failed — aborting before the other targets.");
            PrintSummary(earlyResults, DateTimeOffset.Now - start);
            WriteSummaryFile(earlyResults);
            return false;
        }
        if (_config.Bake.Enabled)
        {
            var bakeTarget = targets.FirstOrDefault(t => t.Name.Equals(_config.Bake.Target, StringComparison.OrdinalIgnoreCase));
            if (bakeTarget is null)
            {
                Console.Error.WriteLine($"Warning: Bake is enabled but its target '{_config.Bake.Target}' is not among the targets to build (--only / disabled): the bake steps are skipped. Every target still gets -DENGINE_RSCRIPT_AOT=ON.");
                if (!await RunPackagedGameDataAsync(null)) return earlyResults;
            }
            else
            {
                // build -> bake -> build: the bake target goes first, before any other target (also in parallel mode)
                Console.WriteLine($"Bake enabled: building '{bakeTarget.Name}' first, then baking, then the other targets.");
                Console.WriteLine();
                var first = await _runner.RunAsync(bakeTarget, cancellationToken);
                earlyResults.Add(first);
                if (!first.Success)
                {
                    Console.WriteLine();
                    Console.Error.WriteLine($"'{bakeTarget.Name}' failed to build — nothing can be baked, aborting before the other targets.");
                    PrintSummary(earlyResults, DateTimeOffset.Now - start);
                    WriteSummaryFile(earlyResults);
                    return earlyResults;
                }

                var bake = await BakeStep.RunAsync(_config, bakeTarget, _repoRootFull, _logRootFull, _dryRun, cancellationToken);
                earlyResults.Add(bake.Result);
                if (bake.Abort)
                {
                    Console.WriteLine();
                    Console.Error.WriteLine("Bake failed — aborting before the other targets.");
                    PrintSummary(earlyResults, DateTimeOffset.Now - start);
                    WriteSummaryFile(earlyResults);
                    return earlyResults;
                }

                if (_dryRun)
                {
                    Console.WriteLine($"[{bakeTarget.Name}] DRY RUN — would build '{bakeTarget.Name}' again here if the scripts bake changed a file.");
                }
                else if (bake.ScriptsChanged)
                {
                    Console.WriteLine($"[{BakeStep.StepName}] Baked scripts changed: building '{bakeTarget.Name}' again so the exe contains them.");
                    var rebuild = await _runner.RunAsync(bakeTarget, cancellationToken, "-rebuild");
                    earlyResults.Add(new TargetResult
                    {
                        Name = bakeTarget.Name + "-rebuild", Success = rebuild.Success, Duration = rebuild.Duration,
                        LogFilePath = rebuild.LogFilePath, ErrorMessage = rebuild.ErrorMessage,
                    });
                    if (!rebuild.Success)
                    {
                        Console.WriteLine();
                        Console.Error.WriteLine($"'{bakeTarget.Name}' failed to rebuild with the baked scripts — aborting before the other targets.");
                        PrintSummary(earlyResults, DateTimeOffset.Now - start);
                        WriteSummaryFile(earlyResults);
                        return earlyResults;
                    }
                }
                if (!await RunPackagedGameDataAsync(bakeTarget)) return earlyResults;
                Console.WriteLine();
                targets = targets.Where(t => t != bakeTarget).ToList();
            }
        }

        Console.WriteLine($"Building {targets.Count} target(s): {string.Join(", ", targets.Select(t => t.Name))}");
        Console.WriteLine(_config.Parallel ? $"Mode: parallel (max {_config.MaxParallelism})" : "Mode: sequential");
        Console.WriteLine();

        if (_config.Parallel)
        {
            using var gate = new SemaphoreSlim(Math.Max(1, _config.MaxParallelism));
            var tasks = targets.Select(async target =>
            {
                await gate.WaitAsync(cancellationToken);
                try
                {
                    return await _runner.RunAsync(target, cancellationToken);
                }
                finally
                {
                    gate.Release();
                }
            });
            results = (await Task.WhenAll(tasks)).ToList();
        }
        else
        {
            results = new List<TargetResult>();
            foreach (var target in targets)
            {
                if (cancellationToken.IsCancellationRequested)
                {
                    results.Add(new TargetResult
                    {
                        Name = target.Name,
                        Success = false,
                        Duration = TimeSpan.Zero,
                        LogFilePath = "",
                        ErrorMessage = "Skipped (cancelled)",
                    });
                    continue;
                }

                results.Add(await _runner.RunAsync(target, cancellationToken));
            }
        }

        results.InsertRange(0, earlyResults);
        PrintSummary(results, DateTimeOffset.Now - start);
        WriteSummaryFile(results);

        var failedMaps = earlyResults.FirstOrDefault(r => r.Name == BakeStep.StepName && !r.Success);
        if (failedMaps?.ErrorMessage is not null)
            Console.Error.WriteLine($"Bake: {failedMaps.ErrorMessage}");

        return results;
    }

    private static void PrintSummary(List<TargetResult> results, TimeSpan totalDuration)
    {
        Console.WriteLine();
        Console.WriteLine("=== Build summary ===");
        var nameWidth = Math.Max(6, results.Max(r => r.Name.Length));

        foreach (var r in results)
        {
            var status = r.Success ? "OK" : "FAILED";
            var line = $"  {r.Name.PadRight(nameWidth)}  {status,-6}  {r.Duration:mm\\:ss}";
            if (r.ErrorMessage is not null)
                line += $"  — {r.ErrorMessage}";
            Console.WriteLine(line);
        }

        Console.WriteLine($"Total time: {totalDuration:mm\\:ss}");
        Console.WriteLine(results.All(r => r.Success) ? "All targets succeeded." : "One or more targets failed.");
    }

    private void WriteSummaryFile(List<TargetResult> results)
    {
        try
        {
            Directory.CreateDirectory(_logRootFull);
            var path = Path.Combine(_logRootFull, "summary.json");

            var payload = results.Select(r => new
            {
                r.Name,
                r.Success,
                DurationSeconds = r.Duration.TotalSeconds,
                r.LogFilePath,
                r.ErrorMessage,
            });

            File.WriteAllText(path, JsonSerializer.Serialize(payload, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine($"Warning: failed to write summary.json: {ex.Message}");
        }
    }
}
