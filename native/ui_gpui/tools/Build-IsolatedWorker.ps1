#Requires -Version 7
# Compile and link only. The reference Geometry build uses a locked plugin index.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$RuntimeReceipt,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$NativeSource="$PSScriptRoot/../..",
    [string]$LlvmMinGw='C:/Langs/C++/LLVM-MinGW/bin',
    [switch]$BaselineControl
)
$ErrorActionPreference='Stop'
. "$PSScriptRoot/../Build-Inputs.ps1"
$RuntimeReceipt=(Resolve-Path -LiteralPath $RuntimeReceipt).Path
$base=Get-Content -LiteralPath $RuntimeReceipt -Raw | ConvertFrom-Json
$cache=(Resolve-Path -LiteralPath $base.cache).Path
$original="$cache/native/src"
$recipe="$cache/Run.cpp"
if ((Get-FileHash -LiteralPath $recipe).Hash -ne '5FDF44F0C949D1F3AB8DFA29EC3E0F27CA06F59F51FA9647DF70D949C66736DC') {
    throw 'Use the audited Geometry build cache with the matching worker recipe.'
}
if ((Get-FileHash -LiteralPath $base.worker).Hash -ne $base.workerSha256) {throw 'Baseline VLC worker changed.'}
if ($BaselineControl) { $NativeSource="$cache/native" }
$NativeSource=(Resolve-Path -LiteralPath $NativeSource).Path
$src=Join-Path $NativeSource 'src'
$LlvmMinGw=(Resolve-Path -LiteralPath $LlvmMinGw).Path
$clang=Join-Path $LlvmMinGw 'clang++.exe'
$windres=Join-Path $LlvmMinGw 'llvm-windres.exe'
if (Test-Path -LiteralPath $OutputDirectory) { throw 'Use a new worker output directory.' }
$out=(New-Item -ItemType Directory -Path $OutputDirectory).FullName
$stage=Join-Path $out 'inputs'
$binary=Join-Path $out 'MediaPlayer.VlcWorker.exe'
$resource=Join-Path $out 'worker-res.o'
$version=(& $clang --version | Out-String).Trim()
if ($LASTEXITCODE -or $version -notmatch 'Target: x86_64-w64-windows-gnu') {throw 'Expected LLVM-MinGW for Windows x64.'}
$tools=@(Get-ChildItem -LiteralPath $LlvmMinGw -File | Where-Object {
    $_.Name -match '^(clang\+\+\.exe|clang-\d+\.exe|libclang-cpp\.dll|libLLVM-.*\.dll|llvm-(windres|readobj|rc|cvtres)\.exe|x86_64-w64-windows-gnu\.cfg|ld\.lld\.exe)$'
} | Select-Object -ExpandProperty FullName)
$tools+=@($RuntimeReceipt,$recipe,$PSCommandPath,"$PSScriptRoot/../Build-Inputs.ps1","$original/vlc_worker.manifest",
    "$original/vlc_worker.rc","$cache/artifacts/native-winui/worker-res.o")
$materials=@(Get-FileHash -LiteralPath $tools | Select-Object Path,Hash)
$defines=@('-std=c++20','-O2','-DNDEBUG','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00',
    '-DWINVER=0x0A00','-DNTDDI_VERSION=0x0A00000B','-DMEDIA_LOCKED_VLC_PLUGIN_INDEX')
$include="$cache/upstream/vlc/include"
$deps=@(Get-BridgeDependencies $clang ($defines+@('-I',$include,'-I',$src)) @("$src/vlc_worker.cpp","$src/vlc_backend.cpp") "$out/dependencies.log")
$inputs=@(Get-InputRecords ($deps+@("$src/vlc_worker.manifest","$src/vlc_worker.rc")) ([ordered]@{
    native=$NativeSource;upstream="$cache/upstream"
}))
if (!$BaselineControl -and !($inputs.relativePath -contains 'native/src/backend_runtime.h')) {
    throw 'The repaired worker must use the local loader policy.'
}
foreach ($row in $inputs) {
    $destination=Join-Path $stage $row.relativePath
    New-Item -ItemType Directory -Path (Split-Path $destination) -Force | Out-Null
    $file=$row.Path
    if ($row.relativePath -eq 'native/src/vlc_worker.manifest') {
        # Reuse the PMv2 resource byte for byte after verifying that only the
        # checkout's line endings differ. The original resource is read only.
        $canonical="$original/vlc_worker.manifest"
        if ([IO.File]::ReadAllText($file).ReplaceLineEndings() -cne [IO.File]::ReadAllText($canonical).ReplaceLineEndings()) {
            throw 'VLC worker manifest declaration changed.'
        }
        $file=$canonical
    }
    Copy-Item -LiteralPath $file -Destination $destination
    $row | Add-Member -NotePropertyName stagedHash -NotePropertyValue (Get-FileHash -LiteralPath $destination).Hash
    if ($row.stagedHash -ne (Get-FileHash -LiteralPath $file).Hash) { throw "Worker input copy failed for $file" }
}
$rc=@('vlc_worker.rc','-O','coff','-o',$resource)
$flags=$defines+@('-municode','-mwindows','-static','-Wl,--no-insert-timestamp','-Wall','-Wextra','-Werror',
    '-I','../../upstream/vlc/include','-I','.','vlc_worker.cpp','vlc_backend.cpp',$resource,
    '-lole32','-loleaut32','-lruntimeobject','-luuid','-luser32','-lshell32','-ladvapi32','-o',$binary)
Push-Location -LiteralPath "$stage/native/src"
try {
    & $windres @rc *> "$out/resource.log"
    if ($LASTEXITCODE) {Get-Content "$out/resource.log" -Tail 16;throw 'Worker resource compilation failed.'}
    $resourceHash=(Get-FileHash -LiteralPath $resource).Hash
    if ($resourceHash -ne (Get-FileHash -LiteralPath "$cache/artifacts/native-winui/worker-res.o").Hash) {
        throw 'Compiled worker resource differs from the Geometry build.'
    }
    & $clang @flags *> "$out/compile.log"
    if ($LASTEXITCODE) {Get-Content "$out/compile.log" -Tail 30;throw 'Worker compilation failed.'}
} finally { Pop-Location }
foreach ($inputFile in ($materials+$inputs)) {
    if ((Get-FileHash -LiteralPath $inputFile.Path).Hash -ne $inputFile.Hash) { throw "Changed worker input $($inputFile.Path)" }
}
foreach ($row in $inputs) {
    if ((Get-FileHash -LiteralPath (Join-Path $stage $row.relativePath)).Hash -ne $row.stagedHash) {
        throw "Changed worker stage $($row.relativePath)"
    }
}
$imports=@(& "$LlvmMinGw/llvm-readobj.exe" --coff-imports $binary | ForEach-Object {
    if ($_ -match '^  Name: (.*\.dll)$') { $Matches[1] }
})
if ($LASTEXITCODE -or !$imports) {throw 'Could not inspect worker imports.'}
$hash=(Get-FileHash -LiteralPath $binary).Hash
$record=[ordered]@{
    scope='Worker compile, link and inspection only'; control=[bool]$BaselineControl
    cache=$cache; worker=$binary; workerSha256=$hash; vlcSha=$base.vlcSha; mpcSha=$base.mpcSha
    baseReceipt=$RuntimeReceipt; baseReceiptSha256=(Get-FileHash -LiteralPath $RuntimeReceipt).Hash
    baselineWorkerSha256=$base.workerSha256; resourceSha256=$resourceHash; compiler=$version
    resources=$rc; flags=$flags; imports=$imports; inputHashes=$inputs; materials=$materials
    sourceIdVersion=2; sourceId=Get-SourceIdentity $inputs
}
$receipt=Join-Path $out 'runtime-receipt.json'
$record | ConvertTo-Json -Depth 7 | Set-Content -LiteralPath $receipt -Encoding utf8
if ($BaselineControl -and $hash -ne $base.workerSha256) { throw "Baseline rebuild differs from the reference. See $receipt" }
[pscustomobject]@{receipt=$receipt;workerSha256=$hash;bytes=(Get-Item -LiteralPath $binary).Length}
