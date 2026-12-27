# Runs the automated AI scenarios headless and reports. See Debug/AiTests/AiTest.h.
#
#   .\run_ai_tests.ps1                         every built scenario
#   .\run_ai_tests.ps1 -Filter sense,combat     tiers or scenario names
#   .\run_ai_tests.ps1 -Runs 5                 repeat each scenario (random generators are not seedable)
#   .\run_ai_tests.ps1 -Exe path\to\StealthAction.exe
#   .\run_ai_tests.ps1 -NoRender              no GPU work (-renderapi noop); the scenarios never look at pixels
#
# Results: SaveData/ai_tests/summary.log, result.json, trace_<scenario>.csv. Exit code 1 when a scenario failed, 2 when the game
# crashed or did not finish.

param(
	[string[]]$Filter = @("all"),
	[int]$Runs = 1,
	[int]$TimeoutSeconds = 1800,
	[string]$Exe = "",
	[switch]$NoRender
)

$gameDir = Resolve-Path (Join-Path $PSScriptRoot "..\..")
$repo = Resolve-Path (Join-Path $gameDir "..\..\..")

if ($Exe -eq "") {
	$candidates = @(
		(Join-Path $repo "source\Debug\StealthAction.exe"),
		(Join-Path $repo "Build\StealthAction\windows\bin\StealthAction.exe")
	)
	$Exe = $candidates | Where-Object { Test-Path $_ } | Sort-Object { (Get-Item $_).LastWriteTime } -Descending | Select-Object -First 1
}

if (-not $Exe -or -not (Test-Path $Exe)) {
	Write-Error "StealthAction.exe not found; build it or pass -Exe"
	exit 2
}

$resultDir = Join-Path $gameDir "SaveData\ai_tests"
if (Test-Path $resultDir) { Remove-Item (Join-Path $resultDir "*") -Force -ErrorAction SilentlyContinue }

# The game runs from its own folder so that GameData is found (staged copies of new data files only appear after a relink).
$arguments = @("-headless", "-no_map", "-ai_test", ($Filter -join ","), "-ai_runs", "$Runs")
if ($NoRender) { $arguments += @("-renderapi", "noop") }
Write-Host "$Exe $($arguments -join ' ')"

$started = Get-Date
$process = Start-Process -FilePath $Exe -ArgumentList $arguments -WorkingDirectory $gameDir -PassThru -WindowStyle Hidden

# A crash makes the engine write CrashDump_*.dmp in its working directory and then wait: stop it at once and take the dump out
# of the repository (to the temp folder), so a crash is a failed run and not a hang with a stray file.
$crashed = $false
while (-not $process.WaitForExit(1000)) {
	$dumps = Get-ChildItem $gameDir -Filter "CrashDump_*.dmp" -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -ge $started }
	if ($dumps) {
		Start-Sleep -Seconds 5 # the dump is still being written
		Stop-Process -Id $process.Id -Force
		foreach ($dump in $dumps) { Move-Item $dump.FullName $env:TEMP -Force }
		Write-Error "the game crashed; the dump is in $env:TEMP ($($dumps.Name -join ', '))"
		$crashed = $true
		break
	}
	if (((Get-Date) - $started).TotalSeconds -gt $TimeoutSeconds) {
		Write-Warning "timeout after $TimeoutSeconds s, stopping the game"
		Stop-Process -Id $process.Id -Force
		break
	}
}

$summary = Join-Path $resultDir "summary.log"
$result = Join-Path $resultDir "result.json"

if ($crashed) { exit 2 }

if (-not (Test-Path $result)) {
	Write-Error "no result.json: the run did not finish (see log.txt in $gameDir)"
	exit 2
}

Get-Content $summary
$json = Get-Content $result -Raw | ConvertFrom-Json
Write-Host ""
Write-Host "passed $($json.passed), failed $($json.failed)"

if ($json.failed -gt 0) { exit 1 }
exit 0
