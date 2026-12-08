#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildReceipt,
    [Parameter(Mandatory)][string]$Recorder,
    [Parameter(Mandatory)][string]$CaptureRoot,
    [Parameter(Mandatory)][ValidatePattern('^[a-z0-9][a-z0-9-]{0,35}$')][string]$Take,
    [string]$Python = 'python',
    [switch]$CheckOnly
)
$ErrorActionPreference = 'Stop'
$binding = (Resolve-Path -LiteralPath $BuildReceipt).Path
$driver = (Resolve-Path -LiteralPath $Recorder).Path
$root = (Resolve-Path -LiteralPath $CaptureRoot).Path
$checker = Join-Path $PSScriptRoot 'tests/score_corner_commands.py'
$build = Get-Content -Raw -LiteralPath $binding | ConvertFrom-Json
if ((Get-FileHash -LiteralPath $build.shell).Hash -ne $build.shellSha256) {
    throw 'The executable differs from the selected build receipt.'
}
$cases = @(
    @{ Engine = 'vlc'; Edge = 'bottom-right'; Suffix = 'br-v' }
    @{ Engine = 'mpc-native'; Edge = 'top-left'; Suffix = 'tl-m' }
)
$failures = @()
foreach ($case in $cases) {
    $label = "$Take-$($case.Suffix)"
    $capture = Join-Path $root "viewport-$label"
    $options = @{
        BuildReceipt = $binding
        Take = $label
        Engine = $case.Engine
        Edge = $case.Edge
        Sweep = $true
        DriveGrip = $true
    }
    if ($CheckOnly) {
        & $driver @options -CheckOnly
        continue
    }
    if (Test-Path -LiteralPath $capture) { throw "A fresh take name is required for $capture" }
    try {
        & $driver @options | Out-Host
    } catch {
        $failures += "$label native capture: $($_.Exception.Message)"
    }
    if (Test-Path -LiteralPath (Join-Path $capture 'receipt.json')) {
        & $Python -B $checker $capture --shell-sha256 $build.shellSha256 --output (Join-Path $capture 'right-commands.json')
        if ($LASTEXITCODE) { $failures += "$label right-command geometry" }
    } else {
        $failures += "$label missing capture receipt"
    }
}
if ($failures) { throw ($failures -join [Environment]::NewLine) }
