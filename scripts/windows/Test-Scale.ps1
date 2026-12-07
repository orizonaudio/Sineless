# The editor checks at the current display scale: every editor test on windows-x64 (on an ARM64
# machine windows-arm64, and windows-x64 too with -X64), then Sineless's editor in REAPER at its
# default and its minimum size.
# Some of the tests can fail only on a display scaled above 100 % and skip at 100 %.
#
#   Test-Scale.ps1 [-X64] [-Config build\reaper-test] [-Results build\scale-results] [-Reaper <exe>]
#
# Build editor_tests and vst3_view_tests for the presets first. Results land in
# -Results\<scale>\: the test logs, the screenshots, and scale.txt. The display scale is a
# Windows setting: change it by hand (Settings > System > Display > Scale) between runs.
param(
    [switch] $X64,
    [switch] $ShotsOnly,
    [string] $Config = 'build\reaper-test',
    [string] $Results = 'build\scale-results',
    # reaper.exe, if not the one Run-Reaper.ps1 finds for this machine.
    [string] $Reaper = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Win32.ps1')
if (-not ('Sineless.WinDpi' -as [type])) {
    # A point of its own: System.Drawing's is in another assembly in PowerShell 7 than in 5.1.
    Add-Type -Namespace Sineless -Name WinDpi -MemberDefinition @'
[StructLayout(LayoutKind.Sequential)] public struct Point { public int X; public int Y; }
[DllImport("user32.dll")] public static extern IntPtr MonitorFromPoint(Point point, uint flags);
[DllImport("shcore.dll")] public static extern int GetDpiForMonitor(IntPtr monitor, int type, out uint x, out uint y);
'@
}
# The primary monitor's effective DPI: the desktop window's can be stale after a live change.
$monitor = [Sineless.WinDpi]::MonitorFromPoint((New-Object 'Sineless.WinDpi+Point'), 1)
$dpi = 0
$unused = 0
[Sineless.WinDpi]::GetDpiForMonitor($monitor, 0, [ref] $dpi, [ref] $unused) | Out-Null
$scale = [int][math]::Round($dpi * 100 / 96)
$target = Join-Path $Results "$scale"
New-Item -ItemType Directory -Force $target | Out-Null
"display scale $scale% (dpi $dpi), primary screen $([System.Windows.Forms.Screen]::PrimaryScreen.Bounds.Size)" |
    Tee-Object (Join-Path $target 'scale.txt')

$presets = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') {
    @('windows-arm64') + $(if ($X64) { @('windows-x64') } else { @() })
} else {
    @('windows-x64')
}
if ($ShotsOnly) { $presets = @() }
foreach ($preset in $presets) {
    # The editor's tests, then the VST3 view's: the sizes it asks its host for at this scale.
    foreach ($tests in 'editor_tests', 'vst3_view_tests') {
        $log = Join-Path $target "$($tests -replace '_', '-')-$preset.txt"
        & "build\$preset\bin\Release\$tests.exe" *> $log
        $summary = Select-String -Path $log -Pattern '^\[  (PASSED|FAILED)  \]|^\[  (FAILED|SKIPPED) +\]|display scale' |
            ForEach-Object Line
        "$tests, $preset (exit $LASTEXITCODE):"
        $summary | ForEach-Object { "  $_" }
    }
}

$out = Join-Path (Resolve-Path $Config).Path 'sineless-out'
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
$env:SINELESS_PHASE = 'shots'
$env:SINELESS_PREFIX = "p2-$scale-"
$run = @{ Config = $Config }
if ($Reaper) { $run.Reaper = $Reaper }
& (Join-Path $PSScriptRoot 'Run-Reaper.ps1') @run -RunAs Default -Done "$out\done.txt" `
    -Script (Join-Path $PSScriptRoot 'sineless-session.lua') -TimeoutSec 180 | Out-Null
Remove-Item Env:SINELESS_PHASE, Env:SINELESS_PREFIX
Copy-Item "$out\*.png", "$out\shots.log" $target
Copy-Item "$out\measure.txt" $target -ErrorAction SilentlyContinue # Missing: the check says so.
Select-String -Path "$target\shots.log" -Pattern 'window|FAILED' | ForEach-Object Line
# Which copy of Sineless the pictures are of, and that it ran in REAPER's own process.
$faults = @(& (Join-Path $PSScriptRoot 'Check-Modules.ps1') -Measure "$target\measure.txt" `
        -Config $Config -Mode Default)
if ($faults) { throw "The pictures are not of the run asked for: $($faults -join ' ')" }
