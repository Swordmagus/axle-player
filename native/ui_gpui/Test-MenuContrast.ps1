# Invoked by Test-UI.ps1 -MenuContrast after the shell, bridge, worker and source checks.
$button=[System.Windows.Automation.ControlType]::Button
$item=[System.Windows.Automation.ControlType]::MenuItem
$radio=[System.Windows.Automation.ControlType]::RadioButton
$menu=[System.Windows.Automation.ControlType]::Menu
$desc=[System.Windows.Automation.TreeScope]::Descendants
$all=[System.Windows.Automation.Condition]::TrueCondition
if(!('GpuiContrastEnvironment' -as [type])){Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class GpuiContrastEnvironment {
    [StructLayout(LayoutKind.Sequential)] struct HC { public uint size, flags; public IntPtr name; }
    [DllImport("user32.dll",EntryPoint="SystemParametersInfoW")] static extern bool Read(uint action,uint bytes,ref HC hc,uint flags);
    [DllImport("user32.dll")] static extern uint GetSysColor(int index);
    public static string[] Contrast() {
        var hc=new HC{size=(uint)Marshal.SizeOf(typeof(HC))};
        if(!Read(0x42,hc.size,ref hc,0))throw new InvalidOperationException("SPI_GETHIGHCONTRAST failed.");
        return new[]{hc.flags.ToString(),hc.name==IntPtr.Zero?null:Marshal.PtrToStringUni(hc.name)};
    }
    public static string Role(int i) {uint c=GetSysColor(i); return String.Format("#{0:X2}{1:X2}{2:X2}",c&255,c>>8&255,c>>16&255);}
}
'@}
$state=[GpuiContrastEnvironment]::Contrast();$hc=([uint32]$state[0] -band 1) -ne 0
$dpi=[GpuiWindowKeys]::GetDpiForWindow($handle);$scale=$dpi/96.
$roles=[ordered]@{WINDOW=5;WINDOWTEXT=8;MENU=4;MENUTEXT=7;GRAYTEXT=17;HIGHLIGHT=13;HIGHLIGHTTEXT=14;BTNFACE=15;BTNTEXT=18;MENUHILIGHT=29;MENUBAR=30}
$colors=[ordered]@{};foreach($r in $roles.GetEnumerator()){$colors[$r.Key]=[GpuiContrastEnvironment]::Role($r.Value)}
$reportFile=Join-Path $folder 'menu-contrast.json'
$record=[ordered]@{shellSha256=$build.shellSha256;bridgeSha256=$build.bridgeSha256;workerSha256=$build.workerSha256;engine=$backend;pid=$player.Id;hwnd=$handle.ToInt64();
    receiptSha256=(Get-FileHash -LiteralPath $BuildReceipt).Hash;fixtureSha256=(Get-FileHash -LiteralPath $Fixture).Hash;driverSha256=(Get-FileHash -LiteralPath $PSCommandPath).Hash;
    sourceHashes=@($build.inputHashes|Where-Object {$_.Path -match '[\\/](appearance\.rs|controls\.rs|main\.rs|menu_bar\.rs|transport_flyout\.rs|player\.patch|display_color\.cpp)$'});
    dpi=$dpi;expectedDpi=$ExpectedDpi;expectedContrast=$ExpectedContrast;contrastOn=$hc;spiFlags=[uint32]$state[0];spiScheme=$state[1];roles=$colors;
    activeThemeFile=(Get-ItemPropertyValue 'HKCU:/Software/Microsoft/Windows/CurrentVersion/Themes' 'CurrentTheme' -ErrorAction SilentlyContinue);
    panels=[Collections.Generic.List[object]]::new();pointerPath=[Collections.Generic.List[object]]::new();failures=[Collections.Generic.List[string]]::new()}
function Save-Contrast { $record|ConvertTo-Json -Depth 11 | Set-Content -LiteralPath $reportFile -Encoding utf8 }
function Check-Contrast([bool]$Pass,[string]$Reason){if(!$Pass){$record.failures.Add($Reason)}}
Save-Contrast
if($dpi -ne $ExpectedDpi -or $hc -ne ($ExpectedContrast -eq 'On')){throw "Current HWND DPI=$dpi, SPI contrast=$hc. This requested matrix cell was not exercised."}
$src=Join-Path $PSScriptRoot 'tests/MenuContrast.cpp';$display=Join-Path $PSScriptRoot 'gpui_windows/display_color.cpp'
$probe=if($ContrastProbe){(Resolve-Path -LiteralPath $ContrastProbe).Path}else{Join-Path $out 'MenuContrast.exe'}
if(!(Test-Path -LiteralPath $probe)){
    if(!$ProjectionHeaders){$ProjectionHeaders=@("$PSScriptRoot/../../tools/ui-framework-probe/projection-os","$PWD/tools/ui-framework-probe/projection-os")|Where-Object {Test-Path -LiteralPath "$_/winrt/Windows.Graphics.Capture.h"}|Select-Object -First 1}
    if(!$ProjectionHeaders){throw 'Supply -ProjectionHeaders with the existing cppwinrt OS projection.'}
    $compiler=(Get-Command clang++ -CommandType Application|Select-Object -First 1).Source
    & $compiler -std=c++20 -O2 -static -municode -fms-extensions -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 '-Wl,--no-insert-timestamp' -I $ProjectionHeaders $src -o $probe -ld3d11 -ldxgi -lole32 -loleaut32 -lruntimeobject -luuid -luser32
    if($LASTEXITCODE){throw 'Owned FP16 menu probe did not compile.'}
    @{source=(Get-FileHash $src).Hash;display=(Get-FileHash $display).Hash;exe=(Get-FileHash $probe).Hash;compiler=(Get-FileHash $compiler).Hash}|ConvertTo-Json|Set-Content "$probe.json" -Encoding utf8
}
$stamp=Get-Content -LiteralPath "$probe.json" -Raw|ConvertFrom-Json
if($stamp.source -ne (Get-FileHash $src).Hash -or $stamp.display -ne (Get-FileHash $display).Hash -or $stamp.exe -ne (Get-FileHash $probe).Hash){throw 'Probe or its linked color-query source differs from its build.'}
& $probe selftest
if($LASTEXITCODE){throw 'Numeric FP16/sRGB self-test failed.'}
$record.probe=$stamp

function Box($element){$r=$element.Current.BoundingRectangle
    if($r.IsEmpty -or ![double]::IsFinite($r.Left+$r.Top+$r.Width+$r.Height)){throw 'Missing UIA bounds.'}
    return ,([int[]]@([Math]::Round($r.Left),[Math]::Round($r.Top),[Math]::Round($r.Right),[Math]::Round($r.Bottom)))}
function Rect-In($a,$b,[int]$t=1){return $a[0] -ge $b[0]-$t -and $a[1] -ge $b[1]-$t -and $a[2] -le $b[2]+$t -and $a[3] -le $b[3]+$t}
function Menu-Of($row){$n=$row;while($n -and $n.Current.ControlType -ne $menu){$n=[System.Windows.Automation.TreeWalker]::ControlViewWalker.GetParent($n)};return $n}
function Find-MenuRow($name,$type,[string]$panelName){
    $stable=@{key='';since=0};$clock=[Diagnostics.Stopwatch]::StartNew()
    $match=[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::NameProperty,$name)
    Wait-For {
        try{
            $panel=if($panelName){Find-Control $panelName -Type $menu}else{$candidate=Find-Control $name -Type $type;if($candidate){Menu-Of $candidate}}
            if(!$panel){return}
            $node=@($panel.FindAll($desc,$match)|Where-Object {$_.Current.ProcessId -eq $player.Id -and !$_.Current.IsOffscreen -and $_.Current.ControlType -eq $type})|Select-Object -First 1
            if(!$node){return};$p=Box $panel;$r=Box $node
            if(!(Rect-In $r $p)){return}
            if($panelName -in 'Media','Playback','Audio','Video','Subtitle','View'){
                $heading=Find-Control $panelName -Type $item;if(!$heading){return};$headingBox=Box $heading
                if([Math]::Abs($p[1]-$headingBox[3]-3*$scale) -gt 2){return}
            }elseif($panelName){
                $h=[GpuiWindowKeys]::PhysicalPanelAt($handle,$player.Id,(($r[0]+$r[2])/2),(($r[1]+$r[3])/2))
                if($h -eq [IntPtr]::Zero -or $h -eq $handle){return};$actual=[GpuiWindowKeys]::PhysicalBox($h,$player.Id,$false)
                if(!(Rect-In $actual $p) -or !(Rect-In $p $actual)){return}
            }
            $key=($p+$r) -join ',';if($key -ne $stable.key){$stable.key=$key;$stable.since=$clock.ElapsedMilliseconds;return}
            if($clock.ElapsedMilliseconds-$stable.since -ge 100){return $node}
        }catch [System.Windows.Automation.ElementNotAvailableException]{}
    } "stationary '$name' inside '$panelName'"
}
function Open-From($name,$type){$el=Wait-For {Find-Control $name -Enabled -Type $type} "trigger '$name'";$b=Box $el;$null=Invoke-Control $name $type;return ,$b}
function Dismiss([int]$count=1){for($i=0;$i -lt $count;$i++){Send-OwnedKey 0x1b};$null=Wait-For {@([GpuiWindowKeys]::MenuWindows($handle,$player.Id)).Count -eq 0 -and !($root.FindFirst($desc,[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ControlTypeProperty,$menu)))} 'all menus closed'}
function Move-Owned([int]$x,[int]$y,[string]$label){
    $position=[GpuiWindowKeys]::PhysicalPointer()
    if($pointer.last -and ($position -join ',') -ne ($pointer.last -join ',')){throw 'Pointer moved outside the test path.'}
    $hit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$x,$y);$expected=[GpuiWindowKeys]::PhysicalPanelAt($handle,$player.Id,$x,$y)
    if($hit[2] -ne 1 -or $expected.ToInt64() -ne $hit[0] -or ![GpuiWindowKeys]::MatchesOwnerBand($handle,$expected,$player.Id)){
        $record.refusedPointer=@{label=$label;point=@($x,$y);hitHwnd=$hit[0];hitPid=$hit[1];expectedHwnd=$expected.ToInt64();ownerClient=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false)}
        Save-Contrast;throw "Unowned or covered pointer target at $label ($x,$y)."
    }
    $h=[GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$x,$y)
    if($h -ne $expected -or ([GpuiWindowKeys]::PhysicalPointer() -join ',') -ne "$x,$y"){throw 'Physical pointer failed to reach its owned target.'}
    $pointer.last=@($x,$y);$record.pointerPath.Add(@{label=$label;x=$x;y=$y;hwnd=$h.ToInt64();tick=[Diagnostics.Stopwatch]::GetTimestamp()})
}
function At-Row($row,[string]$label){$b=Box $row;Move-Owned (($b[0]+$b[2])/2) (($b[1]+$b[3])/2) $label}
function To-Child($child,[string]$label){
    $b=Box $child;$x=[int](($b[0]+$b[2])/2);$y=[int](($b[1]+$b[3])/2)
    $from=$pointer.last;$steps=[int][Math]::Ceiling([Math]::Abs($x-$from[0])/(16*$scale))
    for($j=1;$j -le $steps;$j++){Move-Owned ($from[0]+($x-$from[0])*$j/$steps) $from[1] $label;Start-Sleep -Milliseconds 8}
    $steps=[int][Math]::Ceiling([Math]::Abs($y-$from[1])/(16*$scale))
    for($j=1;$j -le $steps;$j++){Move-Owned $x ($from[1]+($y-$from[1])*$j/$steps) $label;Start-Sleep -Milliseconds 8}
}

function Test-PhysicalSamplePoint($target){
    $xy=[GpuiWindowKeys]::PhysicalPointer();$hit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$xy[0],$xy[1])
    return @{xy=$xy;hitHwnd=$hit[0];hitPid=$hit[1];owned=($hit[2] -eq 1);tick=[Diagnostics.Stopwatch]::GetTimestamp();
        exact=(($xy -join ',') -eq ($pointer.last -join ',') -and $hit[0] -eq $target.ToInt64() -and $hit[2] -eq 1 -and ![GpuiWindowKeys]::PhysicalLeft())}
}

function Sample-Panel([string]$tag,$hoverRow,$anchor,[string]$kind,[int]$widthDip,[int]$textInset=35){
    # This is a settled geometry/palette check. Stationary cadence and first paint have separate tests.
    Start-Sleep -Milliseconds 300
    $hot=$hoverRow.Current.Name;$type=$hoverRow.Current.ControlType
    $expectedName=switch($tag){More{'More options'};Languages{'Languages and subtitles'};Track{'Subtitles'};LibraryOpen{''};default{$tag}}
    $hoverRow=Find-MenuRow $hot $type $expectedName
    $panel=Menu-Of $hoverRow;if(!$panel -or ($expectedName -and $panel.Current.Name -ne $expectedName)){throw "Menu provider changed at $tag"};$p=Box $panel
    $target=[GpuiWindowKeys]::PhysicalPanelAt($handle,$player.Id,([int](($p[0]+$p[2])/2)),([int](($p[1]+$p[3])/2)))
    if($target -eq [IntPtr]::Zero){throw "Missing verified window at $tag"}
    $b=[GpuiWindowKeys]::PhysicalBox($target,$player.Id,$false);$work=[GpuiWindowKeys]::PhysicalBox($target,$player.Id,$true)
    $isPane=$kind -in 'bottom','child';Check-Contrast (($target -ne $handle) -eq $isPane) "$tag HWND host"
    $actualDpi=[GpuiWindowKeys]::GetDpiForWindow($target);Check-Contrast ($actualDpi -eq $dpi) "$tag effective DPI ($actualDpi)"
    $entry=[ordered]@{name=$tag;providerMenu=$panel.Current.Name;kind=$kind;hot=$hot;identity=(Read-OwnedWindow $target);dpi=$actualDpi;anchor=$anchor;bounds=$p;client=$b;workArea=$work;rows=@()}
    $record.panels.Add($entry);Save-Contrast
    Check-Contrast ((Rect-In $p $work) -and (Rect-In $p $b)) "$tag visible panel bounds"
    if($isPane){Check-Contrast ((Rect-In $b $p) -and (Rect-In $p $b)) "$tag outer popup vs UIA panel"}
    if($widthDip){Check-Contrast ([Math]::Abs($p[2]-$p[0]-$widthDip*$scale) -le 2) "$tag $widthDip DIP width"}
    if($kind -eq 'title'){
        $x=[Math]::Max($b[0]+8*$scale,[Math]::Min($anchor[0],$b[2]-8*$scale-($p[2]-$p[0])))
        Check-Contrast ([Math]::Abs($p[0]-$x) -le 2 -and [Math]::Abs($p[1]-$anchor[3]-3*$scale) -le 2) "$tag title anchor"
    }elseif($kind -eq 'bottom'){
        # track_menu_anchor measures the outer 44-DIP transport cell. UIA exposes its centered 36-DIP button.
        $pad=[int][Math]::Round(4*$scale);$w=$p[2]-$p[0];$h=$p[3]-$p[1]
        Check-Contrast ([Math]::Abs($anchor[2]-$anchor[0]-36*$scale) -le 1 -and [Math]::Abs($anchor[3]-$anchor[1]-36*$scale) -le 1) "$tag UIA button face is 36 DIP"
        $cell=[int[]]@(($anchor[0]-$pad),($anchor[1]-$pad),($anchor[2]+$pad),($anchor[3]+$pad))
        $safe=[int[]]@(($work[0]+$pad),($work[1]+$pad),($work[2]-$pad),($work[3]-$pad))
        $x=[Math]::Clamp([Math]::Truncate(($cell[0]+$cell[2]-$w)/2),[double]$safe[0],[double]($safe[2]-$w))
        $above=$cell[1]-$pad-$h;$below=$cell[3]+$pad;$y=if($above -lt $safe[1] -and $safe[3]-$below -gt $cell[1]-$safe[1]){$below}else{$above}
        $y=[Math]::Clamp([double]$y,[double]$safe[1],[double]($safe[3]-$h));$entry.registeredAnchor=$cell;$entry.safeWork=$safe;$entry.expectedXY=@($x,$y)
        Check-Contrast ([Math]::Abs($x-$p[0]) -le 2 -and [Math]::Abs($y-$p[1]) -le 2) "$tag centered/clamped bottom anchor"
    }elseif($kind -eq 'child'){
        $seam=[Math]::Min([Math]::Abs($p[0]-$anchor[2]),[Math]::Abs($p[2]-$anchor[0]));Check-Contrast ($seam -le 2) "$tag cascade side seam"
    }
    $rows=@($panel.FindAll($desc,$all)|Where-Object {$_.Current.ProcessId -eq $player.Id -and $_.Current.ControlType -in @($item,$radio)})
    $spec=[Collections.Generic.List[string]]::new();$proofRows=[Collections.Generic.List[object]]::new();$visible=0
    foreach($n in $rows){$c=$n.Current;$rect=$c.BoundingRectangle
        if($rect.IsEmpty){continue};$raw=Box $n
        $clip=[int[]]@([Math]::Max($raw[0],$p[0]),[Math]::Max($raw[1],$p[1]),[Math]::Min($raw[2],$p[2]),[Math]::Min($raw[3],$p[3]))
        $exposed=$clip[2] -gt $clip[0] -and $clip[3] -gt $clip[1]
        $r=[ordered]@{name=$c.Name;enabled=$c.IsEnabled;offscreen=$c.IsOffscreen;bounds=$raw;visible=$exposed;roi=$null;pixelId=$null}
        $proofRows.Add($r);if(!$exposed){continue};$visible++
        if($clip[3]-$clip[1] -lt 12*$scale){$r.partial=$true;continue}
        $focused=$c.Name -eq $hot;$rowHeight=$raw[3]-$raw[1];$center=($raw[1]+$raw[3])/2
        $roi=[int[]]@(($clip[0]+$textInset*$scale),([Math]::Max($clip[1]+1,$center-$rowHeight*.32)),([Math]::Min($clip[2]-6*$scale,$clip[0]+($clip[2]-$clip[0])*.78)),([Math]::Min($clip[3]-1,$center+$rowHeight*.32)))
        if($roi[2] -le $roi[0] -or $roi[3] -le $roi[1]){throw "Empty label sampling area in $tag/$($c.Name)."}
        $bg=if(!$hc){-1}elseif($focused){13}else{4};$fg=if(!$hc){-1}elseif(!$c.IsEnabled){17}elseif($focused){14}else{7}
        $r.pixelId=$spec.Count;$r.roi=$roi;$r.backgroundRole=$bg;$r.inkRole=$fg;$spec.Add("$($r.pixelId) $($roi -join ' ') $bg $fg")
        if($c.Name -eq 'Cast to device'){Check-Contrast (!$c.IsEnabled) "$tag disabled Cast to device UIA state"}
    }
    if($kind -eq 'title' -and $hc){
        foreach($name in 'Media','Playback','Audio','Video','Subtitle','View'){
            $heading=Find-Control $name -Type $item;$raw=Box $heading
            $roi=[int[]]@(($raw[0]+3*$scale),($raw[1]+4*$scale),($raw[2]-3*$scale),($raw[3]-4*$scale))
            $bg=if($name -eq $tag){13}else{5};$fg=if($name -eq $tag){14}else{8}
            $proofRows.Add(@{name="Heading $name";enabled=$true;visible=$true;bounds=$raw;roi=$roi;pixelId=$spec.Count;backgroundRole=$bg;inkRole=$fg})
            $spec.Add("$($spec.Count) $($roi -join ' ') $bg $fg")
        }
    }
    $entry.rows=$proofRows.ToArray();$entry.visible=$visible
    $fixed=@{Media=8;Playback=19;Audio=6;Video=4;Subtitle=4;View=8;More=6;Speed=10;Languages=3;LibraryOpen=4}
    if($fixed.ContainsKey($tag)){Check-Contrast ($rows.Count -eq $fixed[$tag]) "$tag exposes all $($fixed[$tag]) source rows"}
    Check-Contrast (@($entry.rows|Where-Object {$_.visible -and $_.name -eq $hot -and $null -ne $_.pixelId}).Count -eq 1) "$tag requested row is visible and sampled"
    $tsv=Join-Path $folder "$tag-rows.txt";[IO.File]::WriteAllLines($tsv,$spec)
    $entry.pointerAttempts=[Collections.Generic.List[object]]::new()
    for($attempt=0;$attempt -lt 2;$attempt++){
        $before=Test-PhysicalSamplePoint $target
        $output=& $probe $player.Id $handle.ToInt64() $target.ToInt64() $shell $tsv
        if($LASTEXITCODE){throw "Owned FP16 capture failed for $tag ($LASTEXITCODE)."};$sample=$output|ConvertFrom-Json
        if($sample.hwnd -ne $target.ToInt64() -or $sample.dpi -ne $dpi -or $sample.contrast -ne $hc -or $sample.rows.Count -ne $spec.Count){throw "Environment, identity or sample count changed in $tag."}
        $after=Test-PhysicalSamplePoint $target;$entry.frame=$sample
        $entry.pointerAttempts.Add(@{before=$before;after=$after;systemRelative100ns=$sample.systemRelative100ns});Save-Contrast
        if($before.exact -and $after.exact){break}
        if($attempt){throw "The physical pointer left $tag during sampling. See pointerAttempts."}
        $entry.interruptedFrame=$sample
        # Only observe a transient cover or movement. Never move the pointer back or continue with an outside point.
        $watch=[Diagnostics.Stopwatch]::StartNew();$stableMs=0
        do{Start-Sleep -Milliseconds 25;$at=Test-PhysicalSamplePoint $target
            if(!$at.exact){$stableMs=$watch.ElapsedMilliseconds}
        }while($watch.ElapsedMilliseconds -lt 900 -and $watch.ElapsedMilliseconds-$stableMs -lt 120)
        if(!$at.exact -or $watch.ElapsedMilliseconds-$stableMs -lt 120){throw "Pointer did not return to the exact owned $tag point. See pointerAttempts."}
        $checkRow=Find-MenuRow $hot $type $expectedName
        if(((Box (Menu-Of $checkRow)) -join ',') -ne ($p -join ',') -or ((Box $checkRow) -join ',') -ne ((Box $hoverRow) -join ',')){throw "The original $tag row moved after pointer interruption."}
    }
    foreach($m in $sample.rows){if(!$m.pass){$which=@($entry.rows|Where-Object {$null -ne $_.pixelId -and $_.pixelId -eq $m.id})[0];Check-Contrast $false "$tag/$($which.name) visible ink, face or opacity"}}
    if(!$hc -and $sample.rows.Count -gt 1){
        $selected=@($entry.rows|Where-Object {$_.name -eq $hot -and $null -ne $_.pixelId})[0]
        $face=[int]$sample.rows[$selected.pixelId].faceRgb
        $neighbors=@($sample.rows|Where-Object {$_.id -ne $selected.pixelId}|Group-Object faceRgb|Sort-Object Count -Descending)
        $rest=[int]$neighbors[0].Name
        $delta=(@(0,8,16)|ForEach-Object {[Math]::Abs((($face -shr $_) -band 255) - (($rest -shr $_) -band 255))}|Measure-Object -Maximum).Maximum
        $entry.hoverVsRest=@{hoverRgb=$face;restRgb=$rest;maxChannelDifference=$delta;restRows=$neighbors[0].Count}
        Check-Contrast ($delta -ge 2) "$tag pointer row differs from the ordinary resting face by at least two sRGB codes"
    }
    Save-Contrast
    return ,$p
}

$origin=[GpuiWindowKeys]::PhysicalPointer();$pointer=@{last=$null}
try{
    $traceName=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
    $null=Wait-For {Select-String -LiteralPath $trace -SimpleMatch "video-ready $traceName" -Quiet} 'playing picture' 19000
    $work=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$true)
    Set-Client ([int][Math]::Min(920*$scale,$work[2]-$work[0]-8)) ([int][Math]::Min(800*$scale,$work[3]-$work[1]-8))
    [GpuiWindowKeys]::KeepOnMonitor($handle,$player.Id);$null=[GpuiWindowKeys]::ActivateOwned($handle,$player.Id)
    Send-OwnedKey 0x24;$root=Wait-AccessiblePlayer 'More options';$null=Invoke-Control 'Pause' $button;$null=Wait-For {Find-Control 'Play' -Enabled -Type $button} 'paused fixture'
    Assert-MenuBar
    foreach($case in @(@('Media','Open file(s)…'),@('Playback','Go to time…'),@('Audio','Increase volume'),@('Video','Fullscreen'),@('Subtitle','Add subtitle file…'),@('View','Settings'))){
        $a=Open-From $case[0] $item;$r=Find-MenuRow $case[1] $item $case[0];At-Row $r $case[1];$null=Sample-Panel $case[0] $r $a 'title' 250;Dismiss
    }
    $a=Open-From 'More options' $button;$r=Find-MenuRow 'Properties' $item 'More options';At-Row $r 'Properties';$p=Sample-Panel 'More' $r $a 'bottom' 208
    $parent=Find-MenuRow 'Speed' $item 'More options';At-Row $parent 'Speed';$child=Find-MenuRow '1.5×' $item 'Speed'
    To-Child $child 'Speed into 1.5×';$null=Sample-Panel 'Speed' $child $p 'child' 120;Dismiss 2
    $a=Open-From 'Languages and subtitles' $button;$r=Find-MenuRow 'Open subtitle file…' $item 'Languages and subtitles';At-Row $r 'Open subtitle file…';$p=Sample-Panel 'Languages' $r $a 'bottom' 146 9
    $parent=Find-MenuRow 'Subtitles' $item 'Languages and subtitles';At-Row $parent 'Subtitles';$sub=Wait-For {Find-Control 'Subtitles' -Type $menu} 'physical Subtitle track cascade'
    $choice=Wait-For {@($sub.FindAll($desc,$all)|Where-Object {$_.Current.ControlType -eq $radio -and !$_.Current.IsOffscreen -and $_.Current.IsEnabled})|Select-Object -Last 1} 'last visible subtitle track';$child=Find-MenuRow $choice.Current.Name $radio 'Subtitles'
    To-Child $child 'Subtitles into track';$null=Sample-Panel 'Track' $child $p 'child' 0;Dismiss 2
    $null=Invoke-Control 'Back' $button;$a=Open-From 'Open options' $button;$r=Find-MenuRow 'Open folder…' $item;At-Row $r 'Library Open folder…';$null=Sample-Panel 'LibraryOpen' $r $a 'library' 250;Dismiss
}finally{
    if($pointer.last){[GpuiWindowKeys]::RestorePhysicalPointer($pointer.last[0],$pointer.last[1],$origin[0],$origin[1])}
    $record.savedRasterBytes=0;$record.numericSamplePixels=($record.panels|ForEach-Object {$_.frame.rows}|Measure-Object -Property pixels -Sum).Sum;Save-Contrast
}
if($record.failures.Count){throw "$($record.failures.Count) menu contrast/geometry assertions failed. See $reportFile"}
$proof.checks.Add("Actual $dpi DPI, Windows contrast $hc, six title menus, More/Speed, Languages/track and library Open passed row-color and bounds checks.")
