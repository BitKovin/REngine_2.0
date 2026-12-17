using System.Text.Json.Serialization;

namespace REngine.BuildOrchestrator.Models;

/// <summary>Root of build-targets.json — one file describes every platform build.</summary>
public sealed class BuildConfig
{
    /// <summary>Path to the REngine_2.0 repository root (the directory containing CMakeLists.txt),
    /// relative to the config file or absolute.</summary>
    public string RepoRoot { get; set; } = ".";

    /// <summary>Default value for -DGAME_NAME=... Overridable per-target.</summary>
    public string GameName { get; set; } = "Game";

    /// <summary>Directory (relative to RepoRoot) where per-target logs, generated scripts,
    /// and the summary.json report are written.</summary>
    public string LogDirectory { get; set; } = "BuildLogs";

    /// <summary>Run independent targets concurrently instead of one after another.</summary>
    public bool Parallel { get; set; } = false;

    /// <summary>Max number of targets built at the same time when Parallel is true.</summary>
    public int MaxParallelism { get; set; } = 2;

    /// <summary>Finalize GameData exactly once — via BuildScripts/RunGameDataFinalize.cmake —
    /// before any platform build starts, writing to the shared Build/&lt;GameName&gt;/GameData,
    /// and automatically pass -DSKIP_GAMEDATA_FINALIZE=1 to every target so none of them
    /// redundantly re-run the (potentially slow) finalize pipeline themselves. Requires `cmake`
    /// and a `python3`/`python` interpreter on the host PATH. Set false to fall back to the
    /// engine's own default: each target finalizes its own GameData independently.
    /// A specific target can still opt back out by adding "-DSKIP_GAMEDATA_FINALIZE=0" to its
    /// own ExtraCMakeArgs — later -D wins, so a per-target override always takes precedence.</summary>
    public bool FinalizeGameDataOnce { get; set; } = true;

    /// <summary>Bake pipeline (Docs/BAKE.md): rscript Native AOT scripts + per-map file manifests.
    /// Disabled by default; a config without a "Bake" section behaves exactly as before.</summary>
    public BakeOptions Bake { get; set; } = new();

    /// <summary>GameData packaging (Docs/PACKAGING.md): only the files the bake saw being read, and the Emscripten
    /// zip bundles. Needs Bake and FinalizeGameDataOnce; off by default.</summary>
    public PackageOptions Package { get; set; } = new();

    public List<BuildTarget> Targets { get; set; } = new();
}

public sealed class BakeOptions
{
    /// <summary>Run the bake steps (build the bake target, bake scripts, bake map manifests, rebuild when the
    /// scripts changed, then build the other targets) and pass -DENGINE_RSCRIPT_AOT=ON to every target.</summary>
    public bool Enabled { get; set; } = false;

    /// <summary>Name of the target whose exe does the baking. Must be a Windows target.</summary>
    public string Target { get; set; } = "windows";

    /// <summary>A map bake run is killed after this many seconds and counts as failed.</summary>
    public int MapTimeoutSeconds { get; set; } = 20;
}

public sealed class PackageOptions
{
    /// <summary>Ship only the GameData files some map reads (everything under shaders/ stays).</summary>
    public bool UsedOnly { get; set; } = false;

    /// <summary>Emscripten: preload only the menu set and ship the rest as zip bundles grouped by usage.</summary>
    public bool Bundles { get; set; } = false;

    /// <summary>Map (file name without .bsp) whose files are the first download of the bundles. Empty: the files every map reads.</summary>
    public string MenuMap { get; set; } = "";

    /// <summary>Maps (file names without .bsp) the web build downloads first in the background, in this order; the rest follow alphabetically.</summary>
    public List<string> LevelOrder { get; set; } = new();

    /// <summary>Bundles smaller than this are merged with the neighbour that wastes the fewest bytes.</summary>
    public double BundleMinMb { get; set; } = 1;

    [JsonIgnore]
    public bool Any => UsedOnly || Bundles;

    /// <summary>The -D options of BuildScripts/GameDataPackage.cmake for this section (empty when nothing is enabled).</summary>
    public List<string> CMakeArgs()
    {
        var args = new List<string>();
        if (UsedOnly) args.Add("-DGAMEDATA_USED_ONLY=1");
        if (Bundles)
        {
            args.Add("-DGAMEDATA_BUNDLES=1");
            if (MenuMap.Length > 0) args.Add($"-DGAMEDATA_MENU_MAP={MenuMap}");
            if (LevelOrder.Count > 0) args.Add($"-DGAMEDATA_LEVEL_ORDER={string.Join(',', LevelOrder)}");
            args.Add($"-DGAMEDATA_BUNDLE_MIN_MB={BundleMinMb.ToString(System.Globalization.CultureInfo.InvariantCulture)}");
        }
        return args;
    }
}

public sealed class BuildTarget
{
    /// <summary>Unique, arbitrary identifier used in logs, --only, and the summary report.</summary>
    public string Name { get; set; } = "";

    [JsonConverter(typeof(JsonStringEnumConverter))]
    public TargetKind Kind { get; set; }

    public bool Enabled { get; set; } = true;

    /// <summary>CMake build directory, relative to RepoRoot. Must be unique per target.</summary>
    public string BuildDir { get; set; } = "";

    /// <summary>CMake toolchain file, relative to RepoRoot.
    /// Leave null for Emscripten — emcmake sets the compiler itself.</summary>
    public string? ToolchainFile { get; set; }

    public string Generator { get; set; } = "Ninja";

    /// <summary>Overrides BuildConfig.GameName for this target only.</summary>
    public string? GameName { get; set; }

    /// <summary>Extra "-D..." arguments appended to the cmake configure call
    /// (e.g. "-DXBOX_GDK=1", "-DGDK_SCARLETT=OFF", "-DENABLE_PTHREADS=ON").</summary>
    public List<string> ExtraCMakeArgs { get; set; } = new();

    /// <summary>Extra raw lines inserted into the generated script before the cmake calls —
    /// an escape hatch for anything environment-specific this tool doesn't model directly.</summary>
    public List<string> ExtraEnvCommands { get; set; } = new();

    /// <summary>Passed to `cmake --build --config` and `-DCMAKE_BUILD_TYPE=`.
    /// Harmless no-op for single-config generators like Ninja beyond the build-type cache var.</summary>
    public string Configuration { get; set; } = "Release";

    public WindowsOptions? Windows { get; set; }
    public DockerOptions? Docker { get; set; }
    public EmscriptenOptions? Emscripten { get; set; }
    public GdkOptions? Gdk { get; set; }
}

public sealed class WindowsOptions
{
    /// <summary>Full path to vcvarsall.bat from your Visual Studio install. Used for plain
    /// Windows builds only — Xbox GDK / Windows GDK targets use GdkOptions instead, since
    /// their own vars script sets up both the GDK environment and the matching VS/MSVC
    /// compiler environment in one call (no separate vcvarsall.bat needed).</summary>
    public string VcVarsAllPath { get; set; } = "";

    /// <summary>Architecture argument passed to vcvarsall.bat (e.g. x64, amd64).</summary>
    public string Arch { get; set; } = "x64";
}

public sealed class GdkOptions
{
    /// <summary>Path to the GDK "vars" script: GamingDesktopVars.cmd for Windows GDK, or
    /// GamingXboxVars.cmd for Xbox GDK — normally under
    /// "...\Microsoft GDK\Command Prompts\" (or under an extracted GDK's own
    /// "Command Prompts" folder if you're using an unpacked/portable GDK instead of the
    /// installed one). This one script sets up BOTH the GDK environment and the matching
    /// VS/MSVC compiler environment — it replaces vcvarsall.bat entirely for these targets.</summary>
    public string VarsScriptPath { get; set; } = "";

    /// <summary>First argument to the vars script, selecting platform + VS version — e.g.
    /// "GamingDesktopVS2022" for Windows GDK, or "GamingXboxVS2022" / "GamingXboxGen9VS2022"
    /// for Xbox GDK (exact accepted values depend on your installed GDK edition — run the
    /// vars script with no argument, or check the GDK's own Start-menu shortcuts, to confirm
    /// which ones yours accepts).</summary>
    public string Flavor { get; set; } = "";
}

public sealed class DockerOptions
{
    /// <summary>OCI image the Linux build runs inside. Defaults to the Steam Linux Runtime 3.0
    /// "sniper" SDK — Debian 11 "bullseye", ships cmake/make/clang/gcc preinstalled, and building
    /// against it gives you the same glibc/library baseline Valve recommends for shipping
    /// broadly-compatible native Linux builds on Steam.</summary>
    public string Image { get; set; } = "registry.gitlab.steamos.cloud/steamrt/sniper/sdk:latest";

    /// <summary>Path inside the container that RepoRoot is bind-mounted to.</summary>
    public string ContainerRepoPath { get; set; } = "/repo";

    /// <summary>Extra raw arguments inserted into the `docker run` invocation
    /// (e.g. "--platform", "linux/amd64", or "--memory", "8g").</summary>
    public List<string> ExtraDockerArgs { get; set; } = new();

    /// <summary>Name of a Docker named volume mounted at CacheMountPath, persisted across
    /// runs even though each build uses a fresh `docker run --rm` container. Used by the
    /// default CMake-bootstrap ExtraEnvCommands so the downloaded CMake survives between
    /// builds instead of being re-fetched every single time. Set empty to disable the mount.</summary>
    public string CacheVolumeName { get; set; } = "rengine-linux-build-cache";

    /// <summary>Where CacheVolumeName is mounted inside the container.</summary>
    public string CacheMountPath { get; set; } = "/cache";
}

public sealed class EmscriptenOptions
{
    /// <summary>Full path to emsdk_env.bat from your emsdk checkout.</summary>
    public string EmsdkEnvScript { get; set; } = "";
}
