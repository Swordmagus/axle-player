#Requires -Version 7
# Live regression, separate from Test-Client. Schedule one engine at a time.
# Full receipts default to both engines. -ComponentOnly selects the staged MPC
# package. A standalone portable receipt (including Build-info.json) needs no VLC.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildReceipt,
    [Parameter(Mandatory)][string]$Fixture,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$LlvmMinGw='C:/Langs/C++/LLVM-MinGW/bin',
    [ValidateSet('directshow','mpc-native','vlc')][string[]]$Engine,
    [switch]$ComponentOnly,
    [switch]$RequireFull,
    [switch]$PreflightOnly
)
$ErrorActionPreference='Stop'
if(Test-Path -LiteralPath $OutputDirectory){throw 'Choose a fresh output directory.'}
$out=(New-Item -ItemType Directory -Path $OutputDirectory).FullName
$hashes=[ordered]@{}
$report=[ordered]@{status='preflight-failed';edition=$null;inputs=$hashes;results=@()}
function Save-SessionReport {
    $report | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath "$out/result.json" -Encoding utf8
}
function Add-SessionInput([string]$Path,[string]$Expected='') {
    if (!$Path -or !(Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Missing session input $Path" }
    $actual=(Get-FileHash -LiteralPath $Path).Hash
    if ($Expected -and $actual -ne $Expected) { throw "Changed session input $Path" }
    $hashes[$Path]=$actual
}
function Assert-SessionInputs {
    foreach($path in $hashes.Keys){
        if((Get-FileHash -LiteralPath $path).Hash -ne $hashes[$path]){throw "File changed: $path"}
    }
}

try {
    $BuildReceipt=(Resolve-Path -LiteralPath $BuildReceipt).Path
    Add-SessionInput $BuildReceipt
    Add-SessionInput $PSCommandPath
    $build=Get-Content -LiteralPath $BuildReceipt -Raw | ConvertFrom-Json
    $legacy=!!($build.executableSha256 -and $build.buildInputs)
    $portable=$ComponentOnly -or $legacy -or $build.edition -eq 'mpc-components' -or
        (!$build.edition -and !$build.worker -and !$build.workerSha256)
    $report.edition=if($portable){'mpc-components'}else{'full'}
    if($RequireFull -or (!$Engine -and !$portable)){ $Engine=@('vlc','directshow') }
    if(!$Engine){ $Engine=@('directshow') }
    $routes=@($Engine | ForEach-Object {
        if($_ -eq 'mpc-native'){'directshow'}else{$_.ToLowerInvariant()}
    } | Select-Object -Unique)
    $report.requested=$routes
    if($portable -and $routes -contains 'vlc'){
        $report.status='unsupported'
        $report.results=@([ordered]@{engine='vlc';status='unsupported';reason='This package supplies only native MPC. Use the full player to test VLC.'})
        throw $report.results[0].reason
    }

    $native=(Resolve-Path -LiteralPath "$PSScriptRoot/..").Path
    $runtimeHashes=@{}
    foreach($item in $build.materials.runtimeFiles){
        if($item.relativePath){ $runtimeHashes[$item.relativePath]=$item.Hash }
    }
    if($legacy){
        # The standalone submission stores relative source names and pairs the
        # import library and renderers with a separate checksum file.
        $parent=Split-Path $BuildReceipt
        $native=Join-Path $parent 'Source/native'
        $runtime=Join-Path $parent 'Player'
        $shell=Join-Path $runtime 'artifacts/native-gpui/MediaPlayer.GPUI.exe'
        $shellSha=$build.executableSha256
        $headerSha=($build.buildInputs | Where-Object file -eq 'Source/native/ui_gpui/bridge.h').sha256
        $checksums=Join-Path $parent 'SHA256SUMS.txt'
        Add-SessionInput $checksums
        foreach($line in Get-Content -LiteralPath $checksums){
            if($line -match '^([a-f0-9]{64})  Player/(.+)$'){$runtimeHashes[$Matches[2]]=$Matches[1]}
        }
        $implib=Join-Path $runtime 'artifacts/native-gpui/libMediaPlayer.PlaybackBridge.dll.a'
        $implibSha=$runtimeHashes['artifacts/native-gpui/libMediaPlayer.PlaybackBridge.dll.a']
        if (!$implibSha) { throw 'Missing portable import library hash.' }
    } else {
        $shell=$build.shell
        $shellSha=$build.shellSha256
        $runtime=$build.cache
        $implib=Join-Path (Split-Path $shell) 'libMediaPlayer.PlaybackBridge.dll.a'
        $implibSha=$build.importLibrarySha256
        $headerSha=($build.inputHashes | Where-Object { $_.Path -match '[\\/]ui_gpui[\\/]bridge\.h$' }).Hash
        if($ComponentOnly -and $build.componentPackage){
            $runtime=$build.componentPackage.root
            $shell=$build.componentPackage.shell
            $manifest=$build.componentPackage.manifest
            Add-SessionInput $manifest $build.componentPackage.manifestSha256
            $package=Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json
            if($package.engine -ne 'mpc-native'){throw 'Unexpected component package.'}
            foreach($file in $package.files){$runtimeHashes[$file.path]=$file.sha256}
        } elseif($ComponentOnly -and $build.worker){
            throw 'No MPC component package in the supplied full build.'
        }
    }
    $header=Join-Path $native 'ui_gpui/bridge.h'
    $source=Join-Path $PSScriptRoot 'tests/session_actions.cpp'
    $Fixture=(Resolve-Path -LiteralPath $Fixture).Path
    $bridge=Join-Path (Split-Path $shell) 'MediaPlayer.PlaybackBridge.dll'
    if(!$headerSha -or !$shellSha -or !$build.bridgeSha256){throw 'Missing session ABI or binary hashes in the receipt.'}
    Add-SessionInput $shell $shellSha
    Add-SessionInput $bridge $build.bridgeSha256
    Add-SessionInput $header $headerSha
    Add-SessionInput $source
    Add-SessionInput $implib $implibSha
    Add-SessionInput $Fixture
    if($routes -contains 'vlc'){
        if(!$build.worker -or !$build.workerSha256 -or !$build.vlcSha){throw 'Missing VLC worker or renderer in the full build receipt.'}
        Add-SessionInput $build.worker $build.workerSha256
        Add-SessionInput "$runtime/runtimes/vlc-x64/plugins/video_output/libdirect3d11_plugin.dll" $build.vlcSha
        foreach($name in 'libvlc.dll','libvlccore.dll'){
            $relative="runtimes/vlc-x64/$name"
            Add-SessionInput (Join-Path $runtime $relative) $runtimeHashes[$relative]
        }
    }
    if($routes -contains 'directshow'){
        $mpc='runtimes/mpc-hc-x64'
        $renderer="$mpc/MPCVR/MpcVideoRenderer64.ax"
        $rendererSha=if($legacy){$runtimeHashes[$renderer]}else{$build.mpcSha}
        if(!$rendererSha){throw "Missing renderer hash for $renderer"}
        Add-SessionInput (Join-Path $runtime $renderer) $rendererSha
        foreach($name in 'LAVSplitter.ax','LAVVideo.ax','LAVAudio.ax'){
            $relative="$mpc/LAVFilters64/$name"
            Add-SessionInput (Join-Path $runtime $relative) $runtimeHashes[$relative]
        }
        foreach($relative in $runtimeHashes.Keys){
            if($relative -match '^runtimes/mpc-hc-x64/(LAVFilters64/[^/]+\.(dll|manifest)|D3DX9_43\.dll)$'){
                Add-SessionInput (Join-Path $runtime $relative) $runtimeHashes[$relative]
            }
        }
    }
    if($PreflightOnly){
        $report.status='preflight-only'
        $report.results=@(foreach($route in $routes){[ordered]@{engine=$route;status='ready';executed=$false}})
        return
    }

    $report.status='compile-failed'
    $subtitle=Join-Path $out 'Session test.srt'
    @('1','00:00:00,000 --> 00:01:00,000','Session test caption','') |
        Set-Content -LiteralPath $subtitle -Encoding utf8
    Add-SessionInput $subtitle
    $probe=Join-Path $out 'SessionActions.exe'
    $compiler=Join-Path $LlvmMinGw 'clang++.exe'
    $flags=@('-std=c++20','-O2','-Wall','-Wextra','-static','-municode','-Wl,--no-insert-timestamp',
        '-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00','-DUNICODE','-D_UNICODE',"-I$native")
    & $compiler @flags $source $implib -luser32 -o $probe *> "$out/build.log"
    if($LASTEXITCODE){Get-Content "$out/build.log" -Tail 15;throw 'Probe compilation failed.'}
    Add-SessionInput $probe
    # Keep the exact DLL next to the probe so PATH cannot supply an older one.
    $localBridge=Join-Path $out 'MediaPlayer.PlaybackBridge.dll'
    Copy-Item -LiteralPath $bridge -Destination $localBridge
    Add-SessionInput $localBridge $build.bridgeSha256
    Assert-SessionInputs
    $report.status='failed'
    foreach($route in $routes){
        $log=Join-Path $out "$route.log"
        # Preserve all six argv slots on older PowerShell versions that elide "".
        $worker=if($route -eq 'vlc'){$build.worker}else{Join-Path $out 'unused-worker'}
        & $probe $runtime $worker $route $Fixture $subtitle *> $log
        $exit=$LASTEXITCODE
        Get-Content -LiteralPath $log | Out-Host
        $summary=(Get-Content -LiteralPath $log -Tail 1)
        $passed=0
        if($summary -match "^$route passed=(\d+) failed=0$"){$passed=[int]$Matches[1]}
        $minimum=if($route -eq 'vlc'){18}else{19}
        $status=if(!$exit -and $passed -ge $minimum){'passed'}else{'failed'}
        $report.results+=@([ordered]@{engine=$route;status=$status;checks=$passed;exit=$exit;log=$log;logHash=(Get-FileHash -LiteralPath $log).Hash})
        Save-SessionReport
        if($status -ne 'passed'){throw "Session regression failed for $route. See $log"}
    }
    Assert-SessionInputs
    $report.status='passed'
} catch {
    $report.reason=$_.Exception.Message
    throw
} finally { Save-SessionReport }
