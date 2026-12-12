#Requires -Version 7
$ErrorActionPreference='Stop'
. "$PSScriptRoot/PausedWindowTrace.ps1"
$queue='queue-start 0'
$video='video-ready vlc 251660400'
$native='video-ready directshow 251660400'
$pause='command Pause 0 accepted true'
$initial=@($queue,$video,$pause)
$tests=@(
    @{name='VLC stays paused';lines=$initial;valid=$true},
    @{name='Native stays paused';lines=@($queue,$native,$pause);valid=$true;engine='directshow'},
    @{name='Ordinary focus changes';lines=$initial+@('owner-active 0','','chrome eligible false','owner-active 1');valid=$true},
    @{name='Rejected operation';lines=$initial+'command Play 0 accepted false';valid=$true},
    @{name='No session';lines=@()},
    @{name='Wrong backend';lines=$initial;engine='directshow'},
    @{name='Missing pause';lines=@($queue,$video)},
    @{name='Missing source';lines=@($video,$pause)},
    @{name='Pause before first frame';lines=@($queue,$pause,$video)},
    @{name='Step during startup';lines=@($queue,$video,'command NextFrame 0 accepted true',$pause)},
    @{name='Skip while held';lines=$initial+'command Forward30 0 accepted true'},
    @{name='Play and pause again';lines=$initial+@('command Play 0 accepted true',$pause)},
    @{name='Engine round trip';lines=$initial+@('route selection directshow reason explicit',$native,'route selection vlc reason explicit',$video)},
    @{name='Switch requested';lines=$initial+'route selection directshow reason explicit'},
    @{name='Second stream';lines=$initial+$video},
    @{name='Reopened source';lines=$initial+$queue},
    @{name='User opened a menu';lines=$initial+'menu Some(View)'}
)
foreach($test in $tests){
    $engine=if($test.engine){$test.engine}else{'vlc'}
    $value=Test-PausedWindowTrace -Lines $test.lines -Engine $engine
    if($value -isnot [bool] -or $value -ne [bool]$test.valid){throw "Unexpected pause check for $($test.name)"}
}
Write-Host "$($tests.Count) paused-window trace cases passed."
