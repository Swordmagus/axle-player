#Requires -Version 7
[CmdletBinding()]
param(
    [string]$NativeSource = (Split-Path -Parent $PSScriptRoot),
    [string]$SharedProject = (Split-Path -Parent $NativeSource),
    [string]$BuildRoot = (Join-Path $SharedProject 'artifacts/player-design/cache'),
    [string]$ReportDirectory = (Join-Path $SharedProject 'artifacts/source-diagnostics'),
    [string[]]$File,
    [string[]]$BuildLog,
    [string]$Clang = 'clang++',
    [switch]$Once
)
$ErrorActionPreference = 'Stop'
$driver = Join-Path $PSScriptRoot 'tools/source_diagnostics.py'
$arguments = @($driver, '--native', $NativeSource, '--shared', $SharedProject,
    '--cache', $BuildRoot, '--reports', $ReportDirectory, '--clang', $Clang)
foreach ($item in $File) { $arguments += @('--file', $item) }
foreach ($item in $BuildLog) { $arguments += @('--build-log', $item) }
if ($Once) { $arguments += '--once' }
& python -B @arguments
exit $LASTEXITCODE
