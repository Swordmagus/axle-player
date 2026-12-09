#Requires -Version 7
[CmdletBinding()]
param([Parameter(Mandatory)][string]$OutputDirectory, [string]$Compiler='clang++', [string]$WindowsProjection)
$ErrorActionPreference='Stop'
$project=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
if(!$WindowsProjection){$WindowsProjection=Join-Path $project 'tools/ui-framework-probe/projection-os'}
$headers=(Resolve-Path -LiteralPath $WindowsProjection).Path
$compiler=(Get-Command -CommandType Application $Compiler).Source
$source=Join-Path $PSScriptRoot 'tests/PopupMotion.cpp'
$sourceHash=(Get-FileHash -LiteralPath $source).Hash
$dest=[IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($OutputDirectory)).FullName
$exe=Join-Path $dest 'PopupMotion.exe'
& $compiler -std=c++20 -O2 -static -municode -fms-extensions -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 '-Wl,--no-insert-timestamp' -I $headers $source -ld3d11 -ldxgi -ldwmapi -lwindowscodecs -lole32 -loleaut32 -lruntimeobject -luuid -luser32 -lgdi32 -o $exe
if ($LASTEXITCODE -ne 0 -or (Get-FileHash -LiteralPath $source).Hash -ne $sourceHash) {throw 'Menu FP16 sampler compilation failed or its source changed.'}
& $exe selftest
if ($LASTEXITCODE -ne 0) {throw 'Menu FP16 sampler numeric self-test failed.'}
[ordered]@{sourceSha256=$sourceHash;samplerSha256=(Get-FileHash -LiteralPath $exe).Hash;compilerSha256=(Get-FileHash -LiteralPath $compiler).Hash} |
    ConvertTo-Json | Set-Content -LiteralPath (Join-Path $dest 'sampler-build.json') -Encoding utf8
