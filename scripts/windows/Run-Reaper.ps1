# Runs REAPER unattended: starts it with its own configuration and a ReaScript, answers the
# first-run audio prompt and an evaluation copy's reminder, and waits until the script writes its
# done file (or REAPER exits, or the timeout passes).
#
#   Run-Reaper.ps1 -Config build\reaper-test -Script scripts\windows\sineless-session.lua `
#                  -Done build\reaper-test\out\done.txt [-Project file.rpp] [-TimeoutSec 900]
#
# The configuration folder holds reaper.ini and is REAPER's resource folder; the user's own
# REAPER settings are not touched. Prints REAPER's process id.
#
# -Reaper defaults to the REAPER installed for this machine: REAPER (x64), or REAPER (arm64) on
# an ARM64 machine.
param(
    [string] $Reaper = '',
    [Parameter(Mandatory)] [string] $Config,
    [Parameter(Mandatory)] [string] $Script,
    [string] $Done,
    [string] $Project,
    [int] $TimeoutSec = 900,
    # How REAPER runs Sineless: its default (in REAPER's process, if it can) or in a process of its
    # own ("Run as > Dedicated process" in the FX browser).
    [ValidateSet('Default', 'Dedicated')] [string] $RunAs = 'Default',
    [switch] $KeepRunning
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Win32.ps1')

if (-not $Reaper) {
    $folder = if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') { 'REAPER (arm64)' } else { 'REAPER (x64)' }
    $Reaper = Join-Path $env:ProgramFiles "$folder\reaper.exe"
}
if (-not (Test-Path $Reaper)) { throw "REAPER is not at $Reaper; pass -Reaper <path to reaper.exe>." }
$Config = (Resolve-Path $Config).Path
# REAPER keeps "Run as" per plugin file in a file named for its own build (x64, and ARM64EC, whose
# reaper.exe reads the second name only); 2 is "Dedicated process". Both are written or removed,
# so the setting holds whichever build -Reaper is: the two executables cannot be told apart by
# their headers (both are x64 images).
$bridges = 'reaper-vstbridge64.ini', 'reaper-vstbridge64armwin.ini' | ForEach-Object { Join-Path $Config $_ }
foreach ($bridge in $bridges) {
    if ($RunAs -eq 'Dedicated') {
        Set-Content -Path $bridge -Value "[vst_dll_options]`r`nSineless.vst3=2 -1" -Encoding ASCII
    } elseif (Test-Path $bridge) {
        Remove-Item $bridge
    }
}
$arguments = @('-newinst', '-nosplash', '-cfgfile', "`"$Config\reaper.ini`"")
if ($Project) { $arguments += "`"$((Resolve-Path $Project).Path)`"" }
$arguments += "`"$((Resolve-Path $Script).Path)`""
if ($Done -and (Test-Path $Done)) { Remove-Item $Done }

$process = Start-Process -PassThru $Reaper -ArgumentList $arguments
Write-Host "REAPER pid $($process.Id)"
$deadline = (Get-Date).AddSeconds($TimeoutSec)
$answered = @()
while ((Get-Date) -lt $deadline -and -not $process.HasExited) {
    foreach ($window in Get-ProcessWindows $process.Id) {
        if (-not $window.Visible) { continue }
        if ($window.Class -eq '#32770' -and $window.Title -eq 'REAPER' -and
                  (Get-WindowText $window.Handle -Children) -match 'not yet selected an audio device') {
            Send-WindowKeys $window.Handle 'n' # The device is set in reaper.ini.
        } elseif ($window.Class -eq '#32770' -and $window.Title -like 'About REAPER*' -and
                  $answered -notcontains $window.Handle -and
                  (Get-WindowText $window.Handle -Children) -match 'Still Evaluating') {
            # An evaluation copy's reminder: its button counts down before it can be pressed.
            Start-Sleep -Seconds 7
            Send-WindowKeys $window.Handle '{ENTER}'
            $answered += $window.Handle
            Write-Host "Answered REAPER's evaluation reminder."
        } elseif ($window.Title -eq 'ReaScript Error') {
            $text = (Get-WindowText $window.Handle -Children) -split "`n" |
                Where-Object { $_ -and $_ -notin 'Close', 'Go to error', 'End script' }
            Write-Warning "ReaScript error: $($text -join ' ')"
            $deadline = Get-Date # Stop waiting; the script has ended.
        }
    }
    if ($Done -and (Test-Path $Done)) { break }
    Start-Sleep -Milliseconds 500
}
if ($Done -and -not (Test-Path $Done)) { Write-Warning "No $Done after $TimeoutSec s." }
if (-not $KeepRunning -and -not $process.HasExited) {
    $process.WaitForExit(30000) | Out-Null
    if (-not $process.HasExited) { Write-Warning 'REAPER did not quit; stopping it.'; $process.Kill() }
}
$process.Id
