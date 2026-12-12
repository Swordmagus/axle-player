#Requires -Version 7
[CmdletBinding()]
param([Parameter(Mandatory)][string]$BuildReceipt,
      [Parameter(Mandatory)][string]$Fixture,
      [Parameter(Mandatory)][string]$OutputDirectory,
      [string]$DvdFolder,[uri]$LoopbackStream,[string]$HdrRemux,
      [ValidateSet('Local','Portable','Compatibility','RetryQueue','Corrupt','PinnedFailure','Dvd','Network','PortableNetwork','Tracker','HdrRemux')]
      [string[]]$Cases=@('Local','Portable','Compatibility','RetryQueue','Corrupt','PinnedFailure','PortableNetwork'))
$ErrorActionPreference='Stop'
$receipt=(Resolve-Path -LiteralPath $BuildReceipt).Path
$build=Get-Content -LiteralPath $receipt -Raw|ConvertFrom-Json
$fixturePath=(Resolve-Path -LiteralPath $Fixture).Path
if($Cases -contains 'Tracker'){Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes}
if($Cases -contains 'Dvd'){$DvdFolder=(Resolve-Path -LiteralPath $DvdFolder).Path}
if($Cases -contains 'Network' -and (!$LoopbackStream -or !$LoopbackStream.IsLoopback -or
        $LoopbackStream.Scheme -notin 'http','https' -or $LoopbackStream.UserInfo)){
    throw 'Supply a running loopback HTTP(S) video fixture for the Network case.'
}
if(Test-Path -LiteralPath $OutputDirectory){throw 'Choose a fresh evidence directory.'}
$out=[IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($OutputDirectory)).FullName
function Pin([string]$Path,[string]$Sha) {
    if($Sha -notmatch '^[a-fA-F0-9]{64}$' -or (Get-FileHash -LiteralPath $Path).Hash -ne $Sha){throw "Changed input $Path"}
}
function Get-MpcSettingsState([string]$Directory) {
    foreach($name in 'mpc-hc64.ini','mpc-hc64.history.ini','default.mpcpl'){
        $path=Join-Path $Directory $name
        if(Test-Path -LiteralPath $path -PathType Leaf){
            $file=Get-Item -LiteralPath $path
            "$name $($file.LastWriteTimeUtc.Ticks) $((Get-FileHash -LiteralPath $path).Hash)"
        }else{"$name absent"}
    }
}
function Remove-VerifiedTestCode([string]$Root,[string]$Private,[string]$Source) {
    $base=[IO.Path]::GetFullPath($Root)
    $expected=[IO.Path]::Combine($base,'Compatibility','profile','userdata','mpc-compatibility','portable')
    if([IO.Path]::GetFullPath($Private) -ne $expected){throw 'Unexpected private test directory.'}
    $records=@(foreach($file in Get-ChildItem -LiteralPath $expected -Recurse -File){
        if($file.Extension -notin '.exe','.dll','.ax','.cso'){continue}
        $relative=[IO.Path]::GetRelativePath($expected,$file.FullName)
        if([IO.Path]::IsPathRooted($relative) -or $relative.StartsWith('..')){throw 'Unexpected module path.'}
        for($dir=$file.Directory;$dir -and $dir.FullName -ne $base;$dir=$dir.Parent){
            if($dir.Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Refusing to clean through a directory link.'}
        }
        if(!$dir -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw 'Refusing to clean outside test output.'}
        $sha=(Get-FileHash -LiteralPath $file.FullName).Hash
        Pin (Join-Path $Source $relative) $sha
        [pscustomobject]@{name=$relative;bytes=$file.Length;sha256=$sha}
    })
    $manifest=Join-Path $base 'Compatibility/private-code.json'
    if(!$records.Count -or (Test-Path -LiteralPath $manifest)){throw 'Expected a fresh private-code manifest.'}
    $records|ConvertTo-Json -Depth 3|Set-Content -LiteralPath $manifest -Encoding utf8
    foreach($record in $records){Remove-Item -LiteralPath (Join-Path $expected $record.name) -ErrorAction Stop}
    [pscustomobject]@{manifest=$manifest;files=$records.Count;bytes=($records|Measure-Object bytes -Sum).Sum}
}
function Read-Trace([string]$Path) {
    if(!(Test-Path -LiteralPath $Path)){return ''}
    $stream=[IO.File]::Open($Path,'Open','Read',([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
    $reader=[IO.StreamReader]::new($stream)
    try{$reader.ReadToEnd()}finally{$reader.Dispose()}
}
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class RoutingWindow {
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr w,out uint pid);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr w,StringBuilder buf,int cap);
    [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr w,uint m,IntPtr a,IntPtr b);
    public static bool Close(IntPtr hwnd,uint pid,string title) {
        var text=new StringBuilder(255);
        return hwnd!=IntPtr.Zero && GetWindowThreadProcessId(hwnd,out uint actual)!=0 && actual==pid &&
            GetWindowText(hwnd,text,255)>0 && text.ToString()==title && PostMessageW(hwnd,16,IntPtr.Zero,IntPtr.Zero);
    }
}
'@
$pins=[ordered]@{}
foreach($inputFile in $PSCommandPath,$receipt,$fixturePath){$pins[$inputFile]=(Get-FileHash -LiteralPath $inputFile).Hash}
$pins[$build.shell]=$build.shellSha256
$pins[$build.worker]=$build.workerSha256
$pins[(Join-Path (Split-Path $build.shell) 'MediaPlayer.PlaybackBridge.dll')]=$build.bridgeSha256
if($Cases -contains 'Portable' -or $Cases -contains 'PortableNetwork'){
    if(!$build.componentPackage.shell){throw 'Portable cases require the component package in this receipt.'}
    $pins[$build.componentPackage.shell]=$build.shellSha256
    $pins[(Join-Path (Split-Path $build.componentPackage.shell) 'MediaPlayer.PlaybackBridge.dll')]=$build.bridgeSha256
}
if($Cases -contains 'Tracker'){
    Pin $fixturePath 'ABC6D0C3DAC6ED067457F0F5203286171BB4196889D18435A1331A4383E8450E'
    $vlcRoot=[IO.Path]::GetFullPath((Join-Path (Split-Path $build.shell) '../../runtimes/vlc-x64'))
    foreach($leaf in 'libvlc.dll','libvlccore.dll','plugins/demux/libmod_plugin.dll'){
        $dll=Join-Path $vlcRoot $leaf
        $pins[$dll]=(Get-FileHash -LiteralPath $dll).Hash
    }
}
foreach($suffix in 'ui_gpui/src/main.rs','playback_client/src/routing.rs','src/playback_controller.cpp') {
    $match=@($build.inputHashes|Where-Object {$_.Path.Replace('\','/').EndsWith("/$suffix")})
    if($match.Count -ne 1){throw "Missing or ambiguous source in build receipt: $suffix"}
    $pins[$match[0].Path]=$match[0].Hash
}
foreach($pin in $pins.GetEnumerator()){Pin $pin.Key $pin.Value}
if($Cases -contains 'Compatibility'){
    $header=@($build.inputHashes|Where-Object {$_.Path.Replace('\','/').EndsWith('/ui_gpui/bridge.h')})
    if($header.Count -ne 1){throw 'Compatibility requires the private-runtime bridge.'}
    Pin $header[0].Path $header[0].Hash
    if(!(Select-String -LiteralPath $header[0].Path -SimpleMatch 'mp_set_mpc_runtime(' -Quiet)){
        throw 'Use a build with private MPC-HC compatibility settings for this test.'
    }
    $sharedMpc=Join-Path $build.cache 'runtimes/mpc-hc-x64'
    $sourceMpc=Get-FileHash -LiteralPath (Join-Path $sharedMpc 'mpc-hc64.exe')
    $pins[$sourceMpc.Path]=$sourceMpc.Hash
}
$proof=[ordered]@{shell=$build.shellSha256;inputs=$pins;cases=@()}
foreach($name in $Cases){
    $folder=[IO.Directory]::CreateDirectory((Join-Path $out $name)).FullName
    $trace=Join-Path $folder 'playback.log'
    $title="Routing $name $([guid]::NewGuid().ToString('N'))"
    $profile=Join-Path $folder 'profile'
    $portable=$name -in 'Portable','PortableNetwork'
    $shell=if($portable){$build.componentPackage.shell}else{$build.shell}
    $start=[Diagnostics.ProcessStartInfo]::new($shell);$start.UseShellExecute=$false
    $start.WorkingDirectory=Split-Path $shell
    foreach($arg in '--test-window-title',$title,'--trace',$trace,'--profile-root',$profile){$start.ArgumentList.Add($arg)}
    $source=$fixturePath;$options=@();$marker='video-ready vlc [1-9]';$expected=@('route attempt Local vlc reason ordinary-local')
    switch($name){
        'HdrRemux' {
            $film=Get-Item -LiteralPath $HdrRemux
            $source=$film.FullName
            $proof.film=@{name=$film.Name;bytes=$film.Length;modifiedUtc=$film.LastWriteTimeUtc.ToString('o')}
            $marker='video-ready (vlc|directshow) [1-9]'
        }
        'Tracker' {$marker='queue-end 0\r?$'}
        'Portable' {$marker='video-ready directshow [1-9]';$expected=@('route attempt Local directshow reason available-package-engine')}
        'Compatibility' {$options=@('--backend','mpc');$marker='video-ready mpc [1-9]';$expected=@('route attempt Local mpc reason explicit')}
        {$_ -in 'RetryQueue','PinnedFailure'} {
            # Real CreateProcessW rejection. Use a private, non-executable image
            # so neither the installed worker nor the verified runtime is touched.
            $invalid=Join-Path $folder 'invalid test worker.exe'
            [IO.File]::WriteAllText($invalid,'This QA input is deliberately not a Windows executable.')
            $options=@('--worker',$invalid)
            if($name -eq 'PinnedFailure'){
                $options+=@('--backend','vlc');$marker='route (failed terminal|rejected)';$expected=@('route attempt Local vlc reason explicit')
            }else{
                $marker='queue-end 1'
                $expected=@('route attempt Local vlc reason ordinary-local','route attempt Local directshow reason host-startup-failure')*2
            }
        }
        'Corrupt' {
            $source=Join-Path $folder 'invalid media.mp4';[IO.File]::WriteAllText($source,'This is an invalid local video fixture.')
            $marker='route (failed terminal|rejected|ended)'
        }
        'Dvd' {$source=$DvdFolder;$marker='video-ready directshow [1-9]';$expected=@('route attempt Dvd directshow reason authored-dvd')}
        'Network' {$source=$LoopbackStream.AbsoluteUri;$marker='video-ready vlc [1-9]';$expected=@('route attempt Address vlc reason media-address')}
        'PortableNetwork' {$source='http://127.0.0.1:1/test.mp4';$marker='route ineligible Address';$expected=@()}
    }
    foreach($arg in $options){$start.ArgumentList.Add($arg)}
    $start.ArgumentList.Add($(if($name -eq 'Dvd'){'--dvd'}else{'--open'}))
    $start.ArgumentList.Add($source)
    if($name -eq 'RetryQueue'){$start.ArgumentList.Add($source)}
    if($name -eq 'Compatibility'){$sharedBefore=@(Get-MpcSettingsState $sharedMpc)}
    $player=[Diagnostics.Process]::Start($start);$hwnd=[IntPtr]::Zero
    $run=[ordered]@{name=$name;pid=$player.Id;exit=$null;error=$null;attempts=@()}
    if($name -eq 'Tracker'){
        $run.samples=[Collections.Generic.List[object]]::new()
        $run.referenceSeconds=7.68 # 64 rows × six ticks × 2.5/125 s
        $findSlider=[System.Windows.Automation.PropertyCondition]::new(
            [System.Windows.Automation.AutomationElement]::NameProperty,'Playback position')
        $lastSample=-200
    }
    $proof.cases+=@($run)
    try{
        $watch=[Diagnostics.Stopwatch]::StartNew()
        do{
            $player.Refresh()
            if($player.HasExited){throw 'Player exited before the expected observation.'}
            if($player.MainWindowHandle -ne [IntPtr]::Zero -and $player.MainWindowTitle -eq $title -and
                    $player.MainModule.FileName -eq $shell){$hwnd=$player.MainWindowHandle}
            $text=Read-Trace $trace
            if($name -eq 'Tracker' -and $hwnd -ne [IntPtr]::Zero -and $watch.ElapsedMilliseconds-$lastSample -ge 200){
                $lastSample=$watch.ElapsedMilliseconds
                try{
                    $root=[System.Windows.Automation.AutomationElement]::FromHandle($hwnd)
                    if($root.Current.ProcessId -ne $player.Id){throw 'Tracker accessibility owner changed.'}
                    $slider=$root.FindFirst([System.Windows.Automation.TreeScope]::Descendants,$findSlider)
                    $pattern=$null
                    if($slider -and $slider.TryGetCurrentPattern([System.Windows.Automation.RangeValuePattern]::Pattern,[ref]$pattern)){
                        $v=$pattern.Current
                        if($v.Maximum -gt 0){$run.samples.Add([ordered]@{ms=$lastSample;position=$v.Value;duration=$v.Maximum})}
                    }
                } catch [System.Windows.Automation.ElementNotAvailableException] {}
            }
            if($watch.Elapsed.TotalSeconds -gt 38){throw "Timed out waiting for '$marker'. Use a 2–4 s local AV fixture for RetryQueue."}
            Start-Sleep -Milliseconds 55
        } until($hwnd -ne [IntPtr]::Zero -and $text -match "(?m)^$marker")
        Start-Sleep -Milliseconds 250
        $text=Read-Trace $trace
        $lines=@($text -split '\r?\n');$run.attempts=@($lines|Where-Object {$_ -like 'route attempt *'})
        if($name -eq 'HdrRemux'){
            $decisions=@($lines|Where-Object {$_ -like 'route decision *'})
            $complete=($decisions.Count -eq 1 -and $decisions[0] -match 'probe=Observed ')
            $bounded=($decisions.Count -eq 1 -and $decisions[0] -match 'probe=Limited ' -and
                $decisions[0] -match 'probe_scope=bounded-hdr-header\b' -and
                $decisions[0] -match 'bytes=(\d+) reads=(\d+)' -and
                [long]$Matches[1] -gt 0 -and [long]$Matches[1] -le 1048576 -and [int]$Matches[2] -in 1..16)
            if((!$complete -and !$bounded) -or
                $decisions[0] -notmatch 'size=3840x2160 depth=10 ' -or $decisions[0] -notmatch 'hdr10_base=HDR10-signalled '){
                throw 'Automatic routing did not identify the real 4K HDR10 remux.'
            }
            $decision=$decisions[0]
            if($decision -notmatch 'decision_us=(\d+) engine=(vlc|directshow) reason=(\S+)'){throw 'Missing route timing or reason.'}
            $run.decisionUs=[long]$Matches[1];$chosen=$Matches[2];$reason=$Matches[3]
            $expected=@("route attempt Local $chosen reason $reason")
            $expectedEngine=if($decision -match 'display_class=sdr-709'){'vlc'}else{'directshow'}
            if($expectedEngine -ne $chosen -or !($lines -match "^video-ready $chosen [1-9]")){throw 'The decoded picture and output-specific route disagree.'}
            $run.decision=$decision
        }
        if(($run.attempts -join '|') -cne ($expected -join '|')){throw "Unexpected engine attempts: $($run.attempts -join ', ')"}
        if($name -eq 'Tracker'){
            if(!($lines -match '^route ready$') -or !($lines -match '^queue-eof 0$') -or
                !($lines -match '^queue-end 0$') -or ($lines -match '^route (failed|retry|rejected)')){
                throw 'Automatic playback did not finish the tracker through VLC.'
            }
            # Some module loaders report duration at whole-second precision.
            $samples=@($run.samples|Where-Object {[Math]::Abs($_.duration-$run.referenceSeconds) -le 1})
            if($samples.Count -lt 2){throw 'The player did not report the generated module duration.'}
            $advanced=$false
            foreach($s in $samples){
                if($s.position-$samples[0].position -ge 2 -and $s.ms-$samples[0].ms -ge 1000){$advanced=$true;break}
            }
            if(!$advanced){throw 'The player did not report two seconds of forward module playback before EOF.'}
        }
        if($name -eq 'Compatibility'){
            $private=Join-Path $profile 'userdata/mpc-compatibility/portable'
            $exe=Join-Path $private 'mpc-hc64.exe'
            $child=@(Get-CimInstance -ClassName Win32_Process -Filter "ParentProcessId = $($player.Id) AND Name = 'mpc-hc64.exe'")
            if($child.Count -ne 1 -or $child[0].ExecutablePath -ne $exe){throw 'MPC-HC is not running from this profile.'}
            Pin $exe $sourceMpc.Hash
            if(!(Test-Path -LiteralPath (Join-Path $private 'mpc-hc64.ini') -PathType Leaf)){throw 'Private MPC-HC INI missing.'}
            $run.privateMpcChild=@{pid=$child[0].ProcessId;image=$exe;sha256=$sourceMpc.Hash}
        }
        if($name -eq 'RetryQueue'){
            $queue=@($lines|Where-Object {$_ -match '^queue-(start|eof|end) '})
            if(($queue -join '|') -cne 'queue-start 0|queue-eof 0|queue-start 1|queue-eof 1|queue-end 1'){throw 'Retry lost or repeated a queue slot.'}
            if(!($lines -match '^video-ready directshow [1-9]')){throw 'The fallback did not produce a video surface.'}
        }
        $run.events=@($lines|Where-Object {$_ -match '^(route |queue-|video-ready )'})
    }catch{$run.error=$_.Exception.Message;throw}
    finally{
        if(!$player.HasExited){
            $player.Refresh()
            if($hwnd -eq [IntPtr]::Zero){$hwnd=$player.MainWindowHandle}
            $run.closePosted=$player.MainModule.FileName -eq $shell -and [RoutingWindow]::Close($hwnd,$player.Id,$title)
        }
        if(!$player.WaitForExit(12000)){
            $run.forcedClose=$true;$player.Kill($true);$player.WaitForExit()
        }
        $run.exit=$player.ExitCode;$player.Dispose()
        if($name -eq 'Compatibility'){
            $run.sharedBefore=$sharedBefore
            $run.sharedAfter=@(Get-MpcSettingsState $sharedMpc)
            $run.sharedSettingsIntact=($run.sharedBefore -join '|') -ceq ($run.sharedAfter -join '|')
            if($run.closePosted -and !$run.forcedClose -and $run.exit -eq 0 -and $run.privateMpcChild -and $run.sharedSettingsIntact){
                try {
                    $childId=$run.privateMpcChild.pid
                    $stillOwned=@(Get-CimInstance -ClassName Win32_Process -Filter "ProcessId = $childId AND ParentProcessId = $($run.pid) AND Name = 'mpc-hc64.exe'")
                    if($stillOwned.Count){throw 'Owned compatibility child remains alive.'}
                    $run.privateCodeCleanup=Remove-VerifiedTestCode $out $private $sharedMpc
                }catch{$run.cleanupError=$_.Exception.Message}
            }
        }
        if(Test-Path -LiteralPath $trace){$run.traceSha256=(Get-FileHash -LiteralPath $trace).Hash}
        $proof|ConvertTo-Json -Depth 6|Set-Content -LiteralPath (Join-Path $out 'result.json') -Encoding utf8
        if(!$run.closePosted -or $run.forcedClose -or $run.exit -ne 0){throw "The $name test player did not close normally."}
        if($name -eq 'Compatibility' -and !$run.sharedSettingsIntact){throw 'Shared MPC-HC settings changed during the test.'}
        if($run.cleanupError){throw $run.cleanupError}
    }
}
foreach($pin in $pins.GetEnumerator()){Pin $pin.Key $pin.Value}
