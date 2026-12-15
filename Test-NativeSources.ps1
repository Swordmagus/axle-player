#Requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ResultsDirectory,
    [string]$SourceDirectory=$PSScriptRoot,
    [string]$Compiler='clang++.exe',
    [string]$Dependencies,
    [string]$PlaybackRuntime,
    [string]$AudioFixture,
    [string]$VideoFixture,
    [ValidateRange(1,65535)][int]$VideoWidth=640,
    [ValidateRange(1,65535)][int]$VideoHeight=360
)
$ErrorActionPreference='Stop'
$source=(Resolve-Path -LiteralPath $SourceDirectory).Path
$lock=Join-Path $source 'Dependencies.lock'
if(Test-Path -LiteralPath $lock){
    $text=[IO.File]::ReadAllBytes($lock)
    if(!$text.Length -or $text[-1] -ne 10 -or [array]::IndexOf($text,[byte]13) -ge 0 -or $text[0] -eq 239){
        throw 'Dependencies.lock must use UTF-8 without BOM and LF, including the final line ending. Regenerate release pins after normalizing.'
    }
}
$results=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($ResultsDirectory)
if(Test-Path -LiteralPath $results){throw 'Choose a new results directory.'}
$null=[IO.Directory]::CreateDirectory($results)
$compilerCommand=(Get-Command $Compiler -CommandType Application -ErrorAction Stop).Source
$projection=$null
$dependencyRoot=$null
if($Dependencies){
    $dependencyRoot=(Resolve-Path -LiteralPath $Dependencies).Path
    $projection=(Resolve-Path -LiteralPath (Join-Path $dependencyRoot 'tools/ui-framework-probe')).Path
}
if($PlaybackRuntime){
    if(!$projection -or !$AudioFixture -or !$VideoFixture){throw 'Playback integration requires -Dependencies, -AudioFixture and -VideoFixture.'}
    $PlaybackRuntime=(Resolve-Path -LiteralPath $PlaybackRuntime).Path
    $AudioFixture=(Resolve-Path -LiteralPath $AudioFixture).Path
    $VideoFixture=(Resolve-Path -LiteralPath $VideoFixture).Path
}
$records=[Collections.Generic.List[object]]::new()
function Sha([string]$path){(Get-FileHash -LiteralPath $path).Hash.ToLowerInvariant()}
function Record([string]$name,[string]$file,[string]$output,[string]$kind){
    $records.Add([ordered]@{test=$name;kind=$kind;sourceSha256=Sha $file;artifactSha256=Sha $output;exitCode=0})
}
function CheckedProcess([string]$File,[string[]]$Arguments,[string]$Log,[int]$Seconds){
    $si=[Diagnostics.ProcessStartInfo]::new($File)
    $si.UseShellExecute=$false;$si.WorkingDirectory=$source;$si.CreateNoWindow=$true
    $si.RedirectStandardOutput=$true;$si.RedirectStandardError=$true
    foreach($arg in $Arguments){$si.ArgumentList.Add($arg)}
    $p=[Diagnostics.Process]::Start($si)
    try{
        $stdout=$p.StandardOutput.ReadToEndAsync();$stderr=$p.StandardError.ReadToEndAsync()
        if(!$p.WaitForExit($Seconds*1000)){$p.Kill($true);$p.WaitForExit();throw "$File timed out after $Seconds seconds; see $Log."}
        if($p.ExitCode){throw "$File returned $($p.ExitCode); see $Log."}
    } finally {
        if($stdout -and $stderr){[IO.File]::AppendAllText($Log,$stdout.GetAwaiter().GetResult()+$stderr.GetAwaiter().GetResult(),[Text.UTF8Encoding]::new($false))}
        $p.Dispose()
    }
}
$flags=@('-std=c++20','-O2','-Wall','-Wextra','-Werror','-fstack-protector-strong','-ftrivial-auto-var-init=zero','-D_FORTIFY_SOURCE=2','-Wformat','-Wformat-security','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00','-DNTDDI_VERSION=0x0A00000B','-DNOMINMAX=','-Inative/src')
$linkFlags=@('-Wl,--dynamicbase','-Wl,--high-entropy-va','-Wl,--nxcompat')
$winrt=@()
if($projection){$winrt=@('-fms-extensions','-isystem',"$projection/projection-winui",'-isystem',"$projection/projection-os")}
Push-Location -LiteralPath $source
try {
    $runner=Join-Path $results 'RunTests.exe'
    $launcherResource=Join-Path $results 'RunTests-res.o'
    $windres=Join-Path (Split-Path $compilerCommand) 'llvm-windres.exe'
    CheckedProcess $windres @('Run.rc','-O','coff','-o',$launcherResource) "$results/RunTests.log" 120
    CheckedProcess $compilerCommand @('-std=c++20','-O2','-Wall','-Wextra','-Werror','-static','-municode','RunTests.cpp',$launcherResource,'-ladvapi32','-lbcrypt','-lshell32','-o',$runner) "$results/RunTests.log" 600
    CheckedProcess $runner @((Join-Path $results 'disposable-cache')) "$results/RunTests.log" 60
    $junction=Join-Path $results 'junction-to-test-cache'
    $null=New-Item -ItemType Junction -Path $junction -Target (Join-Path $results 'disposable-cache')
    try { CheckedProcess $runner @('--check-junction',$junction) "$results/RunTests.log" 60 }
    finally { [IO.Directory]::Delete($junction) }
    Record 'RunTests' 'RunTests.cpp' $runner 'executed'
    $cases=@('ab_repeat_test','pending_seek_acknowledgement_test','presentation_policy_tests','playback_time_tests','transport_visibility_tests',
      'video_geometry_tests','playback_corner_cache_test','vlc_worker_protocol_tests','vlc_worker_request_queue_tests','isolated_vlc_resize_tests',
      'mpc_status_layout_test','mpc_picture_session_tests','mpc_composition_handoff','mpc_composition_color','playlist_creation_test',
      'playlist_editing_test','library_tests','ab_restart_tests','control_acknowledgement_test','frame_index_pattern_tests','timing_commands_tests',
      'controller_restore_audit','transport_commands_tests','resource_replay_test','resource_checkpoint_io_test','video_surface_paint_test',
      'owned_process_cleanup_test','isolated_vlc_link_probe','scrub_preview_test','security_hardening_tests')
    if($projection){
        $cases+=@('transport_visibility_animation_compile','timing_backend_idle_test','directshow_shutdown_tests','vlc_delivery_tests')
    }
    if($PlaybackRuntime){$cases+=@('directshow_control_recovery','vlc_composition_output')}
    foreach($name in $cases){
        $file="native/tests/$name.cpp"
        $program=Join-Path $results "$name.exe"
        $log=Join-Path $results "$name.log"
        $extra=@();$arguments=@()
        if($name -in 'playlist_creation_test','playlist_editing_test','library_tests','resource_checkpoint_io_test','scrub_preview_test','security_hardening_tests'){
            $extra+='-municode'
            $fixtureDir=Join-Path $results "$name-fixture"
            if($name -eq 'scrub_preview_test'){$null=[IO.Directory]::CreateDirectory($fixtureDir)}
            $arguments+=$fixtureDir
        }
        if($name -eq 'security_hardening_tests'){
            $extra+=@('native/src/media_probe.cpp','-ladvapi32','-lbcrypt','-luuid')
        }
        if($name -eq 'controller_restore_audit'){$extra+='native/src/playback_controller.cpp'}
        if($name -eq 'transport_visibility_animation_compile'){$extra+=$winrt+@('-lruntimeobject','-loleaut32')}
        if($name -in 'directshow_shutdown_tests','directshow_control_recovery'){
            # The backend's includes reach two levels above their search root.
            $extra+=@('-fms-extensions','-DFLUENTMEDIA_DIRECTSHOW_TEST_HOOKS','-Wno-unused-parameter',
                '-isystem',$projection,'native/src/directshow_backend.cpp','-lstrmiids','-lshlwapi','-loleaut32','-luuid','-lwindowscodecs')
        }
        if($name -eq 'directshow_control_recovery'){
            $extra+='-municode'
            $arguments+=@("$PlaybackRuntime/runtimes/mpc-hc-x64",$AudioFixture)
        }
        if($name -eq 'timing_backend_idle_test'){
            $extra+=@('-I',"$dependencyRoot/upstream/vlc/include",'native/src/vlc_backend.cpp','native/src/mpc_backend.cpp')
        }
        if($name -in 'isolated_vlc_link_probe','vlc_composition_output'){
            $extra+=@('native/src/isolated_vlc_backend.cpp','-ldcomp','-luuid','-lshell32','-ladvapi32','-lbcrypt')
        }
        if($name -eq 'vlc_delivery_tests'){
            $extra+=@('-municode','-I',"$dependencyRoot/upstream/vlc/include",'native/src/vlc_backend.cpp',
                'native/src/isolated_vlc_backend.cpp','-lshell32','-ladvapi32','-lbcrypt')
        }
        if($name -eq 'vlc_composition_output'){
            $extra+='-municode'
            $arguments+=@("$PlaybackRuntime/runtimes/vlc-x64","$PlaybackRuntime/artifacts/native-winui/MediaPlayer.VlcWorker.exe",$VideoFixture,$VideoWidth,$VideoHeight)
        }
        CheckedProcess $compilerCommand ($flags+$linkFlags+@('-static',$file)+$extra+@('-lgdi32','-luser32','-ldwmapi','-lole32','-o',$program)) $log 600
        CheckedProcess $program $arguments $log 60
        Record $name $file $program 'executed'
    }
    if($projection){
        foreach($file in Get-ChildItem -LiteralPath native/tests -Filter '*_compile.cpp' -File | Where-Object BaseName -ne 'transport_visibility_animation_compile'){
            $object=Join-Path $results ($file.BaseName+'.o')
            $log=Join-Path $results ($file.BaseName+'.log')
            CheckedProcess $compilerCommand ($flags+$winrt+@('-c',$file.FullName,'-o',$object)) $log 600
            Record $file.BaseName $file.FullName $object 'compile-only'
        }
    }
    $records.ToArray()|ConvertTo-Json -Depth 4|Set-Content -LiteralPath "$results/tests.json" -Encoding utf8NoBOM
    Get-ChildItem -LiteralPath native/tests -Filter '*.cpp' -File | Where-Object BaseName -NotIn $records.test |
        ForEach-Object Name | Set-Content -LiteralPath "$results/other-fixtures.txt" -Encoding utf8NoBOM
    [pscustomobject]@{executed=@($records|Where-Object kind -eq 'executed').Count;compileOnly=@($records|Where-Object kind -eq 'compile-only').Count;
        projectionChecks=[bool]$projection;receipt="$results/tests.json"}
} finally {Pop-Location}
