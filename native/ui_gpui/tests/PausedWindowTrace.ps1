# Validate only the command history of the single-fixture paused-return driver.
# A foreground change alone is allowed. A play/pause pair or engine round trip
# invalidates the interval even if its last state looks identical to the first.
function Test-PausedWindowTrace {
    param(
        [Parameter(Mandatory)][AllowEmptyString()][AllowEmptyCollection()][string[]]$Lines,
        [Parameter(Mandatory)][ValidateSet('vlc','directshow')][string]$Engine
    )
    $queue=$false
    $ready=$false
    $paused=$false
    foreach($line in $Lines){
        if($line -match '^queue-start '){
            if($queue -or $line -ne 'queue-start 0'){return $false}
            $queue=$true
        }elseif($line -match '^video-ready '){
            if(!$queue -or $ready -or !$line.StartsWith("video-ready $Engine ")){return $false}
            $ready=$true
        }elseif($line -match '^command .* accepted true\b'){
            if(!$ready -or $paused -or $line -notmatch '^command Pause \S+ accepted true\b'){return $false}
            $paused=$true
        }elseif($line -match '^route selection |^menu Some\('){
            return $false
        }
    }
    return $paused
}
