using System.Diagnostics;

namespace REngine.BuildOrchestrator.Execution;

/// <summary>Lightweight "is this CLI on PATH and runnable" check, shared by every
/// preflight check that needs one (docker, cmake, ...). Not a substitute for actually
/// running the real command — just turns "file not found" into a clear message up front
/// instead of a raw Win32Exception deep inside a build.</summary>
public static class ExecutableCheck
{
    /// <summary>Full path of a Python interpreter that really runs a script, or null. Skips the Microsoft Store stubs in
    /// ...\WindowsApps (python.exe / python3.exe there exist on PATH but cannot run anything when Python is not installed
    /// from the Store); the Python launcher (py.exe) is found like any other.</summary>
    public static string? FindPython()
    {
        var dirs = (Environment.GetEnvironmentVariable("PATH") ?? "")
            .Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries)
            .Where(d => !d.Contains("WindowsApps", StringComparison.OrdinalIgnoreCase));

        foreach (var name in new[] { "python", "python3", "py" })
        {
            foreach (var dir in dirs)
            {
                var candidate = Path.Combine(dir.Trim().Trim('"'), OperatingSystem.IsWindows() ? name + ".exe" : name);
                if (!File.Exists(candidate) || !IsAvailable(candidate, "-c pass")) continue;
                // py.exe follows a script's "#!/usr/bin/env python3" line, which finds the Store stub again: use the interpreter it stands for.
                return name == "py" ? InterpreterOf(candidate) ?? candidate : candidate;
            }
        }
        return null;
    }

    private static string? InterpreterOf(string launcher)
    {
        try
        {
            var psi = new ProcessStartInfo(launcher, "-3 -c \"import sys; print(sys.executable)\"")
            {
                RedirectStandardOutput = true, RedirectStandardError = true, UseShellExecute = false, CreateNoWindow = true,
            };
            using var process = Process.Start(psi);
            if (process is null) return null;
            var output = process.StandardOutput.ReadToEnd().Trim();
            process.WaitForExit(5000);
            return process.ExitCode == 0 && File.Exists(output) ? output : null;
        }
        catch { return null; }
    }

    public static bool IsAvailable(string exe, string versionArg = "--version")
    {
        try
        {
            var psi = new ProcessStartInfo(exe, versionArg)
            {
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                UseShellExecute = false,
                CreateNoWindow = true,
            };
            using var process = Process.Start(psi);
            if (process is null) return false;
            process.WaitForExit(5000);
            return process.HasExited && process.ExitCode == 0;
        }
        catch
        {
            // Not on PATH, or couldn't be launched.
            return false;
        }
    }
}
