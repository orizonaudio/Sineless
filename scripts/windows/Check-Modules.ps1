# What REAPER loaded in a run, read from the run's measure.txt (Measure-Reaper.ps1 -Modules lists
# the modules). Warns when a Sineless module is under none of the configuration's plugin paths:
# REAPER also scans the system's VST3 folder and loads a Sineless installed there before the
# build. Returns a line for each fault, and nothing for a run as asked: no Sineless module listed
# (neither the mode nor the copy that ran is known), or Sineless not where the mode puts it (a
# "Run as" setting REAPER did not read would pass as the default mode).
#
#   Check-Modules.ps1 -Measure build\reaper-results\default\measure.txt -Config build\reaper-test `
#                     -Mode Default
param(
    [Parameter(Mandatory)] [string] $Measure,
    [Parameter(Mandatory)] [string] $Config,
    [Parameter(Mandatory)] [ValidateSet('Default', 'Dedicated')] [string] $Mode
)
$ErrorActionPreference = 'Stop'
$lines = if (Test-Path $Measure) { @(Get-Content $Measure) } else { @() }
# "  module in reaper_host64 (1234): C:\...\Sineless.vst3"
$modules = @($lines | Select-String '^\s*module in (\S+) \(\d+\): (.*Sineless\.vst3)\s*$' | ForEach-Object {
        [pscustomobject]@{
            Process = $_.Matches[0].Groups[1].Value
            Path    = $_.Matches[0].Groups[2].Value.Replace('/', '\')
        }
    })
if (-not $modules) {
    return 'no Sineless module is listed: neither the mode nor the copy that ran is known.'
}

# The folders REAPER is told to find Sineless in (the build under test): a list, compared without
# regard to case, with either slash and with or without one at the end. REAPER's own entries for
# installed plugins name them with environment variables (%COMMONPROGRAMFILES%\VST3): those are
# left out, so a Sineless loaded from there counts as the installed copy.
$pluginPaths = @(Get-Content (Join-Path $Config 'reaper.ini') | Select-String '^vstpath\w*=(.+)$' |
        ForEach-Object { $_.Matches[0].Groups[1].Value -split ';' } |
        Where-Object { $_.Trim() -and $_ -notmatch '%' } |
        ForEach-Object { $_.Trim().Replace('/', '\').TrimEnd('\') + '\' })
foreach ($path in $modules.Path | Sort-Object -Unique) {
    $fromBuild = $pluginPaths | Where-Object { $path.StartsWith($_, [StringComparison]::OrdinalIgnoreCase) }
    if (-not $fromBuild) {
        Write-Warning "REAPER ran $path, not the build in $($pluginPaths -join ', '): uninstall or move the installed Sineless to test the build."
    }
}

$ownProcess = [bool]($modules | Where-Object Process -like 'reaper_host*')
if ($ownProcess -ne ($Mode -eq 'Dedicated')) {
    "Sineless ran $(if ($ownProcess) { 'in a process of its own' } else { "in REAPER's process" }), not as $Mode asks."
}
