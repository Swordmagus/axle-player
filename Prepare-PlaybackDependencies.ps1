#Requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$LockFile,
    [Parameter(Mandatory)][string]$Dependencies,
    [Parameter(Mandatory)][string]$Overlay,
    [Parameter(Mandatory)][string]$NativeSourceDirectory,
    [Parameter(Mandatory)][string]$CacheBuilderSource,
    [Parameter(Mandatory)][string]$Compiler,
    [Parameter(Mandatory)][string]$OutputDirectory
)
# Author-side packaging. The ordinary Run.exe consumes the resulting lock and index.
$ErrorActionPreference='Stop'
$work=[IO.Path]::GetFullPath($OutputDirectory)
if(Test-Path -LiteralPath $work){throw 'Specify a new empty output directory.'}
$runtime=Join-Path $work 'runtimes/vlc-x64'
$null=[IO.Directory]::CreateDirectory($runtime)
$dependencies=(Resolve-Path -LiteralPath $Dependencies).Path
$overlay=(Resolve-Path -LiteralPath $Overlay).Path
$rows=[IO.File]::ReadAllLines((Resolve-Path -LiteralPath $LockFile))
if($rows.Count -lt 2 -or $rows[0] -cnotmatch '^v[\w.-]+$'){throw 'Invalid base release identity.'}
$final=[Collections.Generic.List[string]]::new()
$removed=[Collections.Generic.List[string]]::new()
$final.Add($rows[0])
$direct=[Collections.Generic.SortedSet[string]]::new([StringComparer]::Ordinal)
foreach($file in Get-ChildItem -LiteralPath $NativeSourceDirectory -Recurse -File | Where-Object Extension -in '.cpp','.h','.inl','.inc'){
    foreach($match in [regex]::Matches([IO.File]::ReadAllText($file.FullName),'(?m)^\s*#\s*include\s*[<"](winrt/[^">]+)[">]')){
        $null=$direct.Add($match.Groups[1].Value)
    }
}
if(!$direct.Count){throw 'No Windows projection entry headers found in the native sources.'}
$probe="$work/projection-inputs.cpp"
[IO.File]::WriteAllLines($probe,[string[]]@($direct|ForEach-Object{'#include <'+$_+'>'}),[Text.UTF8Encoding]::new($false))
$projectionRoot="$dependencies/tools/ui-framework-probe"
$trace="$work/projection-includes.log"
& $Compiler -std=c++20 -fms-extensions -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DNTDDI_VERSION=0x0A00000B -DUNICODE -D_UNICODE -I "$projectionRoot/projection-winui" -I "$projectionRoot/projection-os" -H -E $probe -o NUL 2>&1 | Out-File -LiteralPath $trace -Encoding utf8NoBOM
if($LASTEXITCODE){throw "Projection dependency scan failed. See $trace"}
$headers=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
foreach($line in [IO.File]::ReadLines($trace)){
    if($line.Replace('\','/') -match '^\.+ .*?/(projection-(?:os|winui)/[^:]+)$'){
        $null=$headers.Add('tools/ui-framework-probe/'+$Matches[1].Trim())
    }
}
if($headers.Count -lt $direct.Count){throw 'Projection dependency scan incomplete.'}
$discardedHeaders=0
$indexRel='runtimes/vlc-x64/plugins/plugins.dat'
$indexRow=-1
$shipping=$null
$seen=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
$plugins=[Collections.Generic.List[string]]::new()
foreach($row in $rows | Select-Object -Skip 1) {
    $entry=$row.Split([char]9)
    $path=$entry[1]
    if($entry.Count -notin 2,3 -or $entry[0] -cnotmatch '^[a-f0-9]{64}$' -or
       $path -cnotmatch '^(runtimes|upstream|tools|artifacts)/' -or $path -match '[:\\]|(^|/)\.{1,2}(/|$)|//|/$' -or
       !$seen.Add($path)){throw 'Invalid or duplicate source lock row.'}
    if($entry.Count -eq 3){
        if($entry[2] -cnotmatch '^v[\w.-]+$' -or !$path.StartsWith('runtimes/') -or
           ($null -ne $shipping -and $entry[2] -cne $shipping)){throw 'Inconsistent alternate runtime release in source lock.'}
        $shipping=$entry[2]
    }
    if($path.StartsWith('tools/ui-framework-probe/projection-') -and !$headers.Contains($path)){
        ++$discardedHeaders;continue
    }
    # Keep demux, decoder, disc access, subtitles, stream access, playlist resolvers,
    # audio/video outputs and the dummy control interface used by embedded libVLC.
    if($path -match '^runtimes/vlc-x64/(locale|msi|skins)/|^runtimes/vlc-x64/lua/(http|intf|extensions)/|^runtimes/vlc-x64/(vlc\.exe|vlc\.ico|vlc-cache-gen\.exe|axvlc\.dll)$|^runtimes/vlc-x64/plugins/gui/|^runtimes/vlc-x64/plugins/control/(?!libdummy_plugin\.dll$)|^runtimes/vlc-x64/plugins/access/[^/]+\.jar$|^runtimes/mpc-hc-x64/(CrashReporter|Lang|Toolbars)/') {
        $removed.Add($path);continue
    }
    if($path -eq $indexRel){$indexRow=$final.Count;$final.Add('');continue}
    $final.Add($row)
    $origin=if($entry.Count -eq 3){Join-Path $overlay $path}
        elseif($path -cmatch '^(upstream|tools)/'){Join-Path $dependencies $path}
        else{Join-Path $dependencies "releases/$($rows[0])/$path"}
    if((Get-FileHash -LiteralPath $origin -Algorithm SHA256).Hash -ne $entry[0]){throw "Incorrect retained input $path"}
    if(!$path.StartsWith('runtimes/vlc-x64/')){continue}
    $dest=Join-Path $work $path
    $null=[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($dest))
    [IO.File]::Copy($origin,$dest)
    if((Get-FileHash -LiteralPath $dest -Algorithm SHA256).Hash -ne $entry[0]){throw "Incorrect private runtime file $path"}
    if($path -match '^runtimes/vlc-x64/plugins/(.+_plugin\.dll)$'){$plugins.Add($Matches[1].Replace('/','\'))}
}
if($indexRow -lt 0 -or !$shipping -or $shipping -notmatch '^v[\w.-]+$'){throw 'Missing index or alternate release identity.'}
$helper=Join-Path $work 'build-vlc-index.exe'
& $Compiler -std=c++20 -O2 -static -municode -DUNICODE -D_UNICODE -I "$dependencies/upstream/vlc/include" $CacheBuilderSource -o $helper
if($LASTEXITCODE){throw 'Could not compile the private VLC module index builder.'}
$start=[Diagnostics.ProcessStartInfo]::new($helper)
$start.UseShellExecute=$false
$start.CreateNoWindow=$true
$start.WorkingDirectory=$work
$start.ArgumentList.Add($runtime)
$null=$start.Environment.Remove('VLC_PLUGIN_PATH')
foreach($name in 'APPDATA','LOCALAPPDATA'){
    $dir=Join-Path $work "profile/$name"
    $null=[IO.Directory]::CreateDirectory($dir)
    $start.Environment[$name]=$dir
}
$process=[Diagnostics.Process]::Start($start)
try {
    if(!$process.WaitForExit(60000)){
        $process.Kill($true);$process.WaitForExit();throw 'Private index builder timed out.'
    }
    if($process.ExitCode){throw "Private VLC index builder returned $($process.ExitCode)."}
} finally {$process.Dispose()}
$index=Join-Path $work $indexRel
if(!$plugins.Count){throw 'No locked VLC plugin inputs.'}
$contents=[Text.Encoding]::UTF8.GetString([IO.File]::ReadAllBytes($index)).Replace('/','\')
foreach($plugin in $plugins){if(!$contents.Contains($plugin,[StringComparison]::OrdinalIgnoreCase)){throw "Generated module index omits $plugin"}}
$hash=(Get-FileHash -LiteralPath $index -Algorithm SHA256).Hash.ToLowerInvariant()
$final[$indexRow]=[string]::Join([char]9,@($hash,$indexRel,$shipping))
$utf8=[Text.UTF8Encoding]::new($false)
[IO.File]::WriteAllText("$work/Dependencies.lock",($final -join "`n")+"`n",$utf8)
[IO.File]::WriteAllText("$work/omitted-runtime-paths.txt",($removed -join "`n")+"`n",$utf8)
[ordered]@{inputLockSHA256=(Get-FileHash -LiteralPath $LockFile -Algorithm SHA256).Hash.ToLowerInvariant();indexSHA256=$hash;index=$index;indexedPlugins=$plugins.Count;entries=$final.Count-1;removedRuntime=$removed.Count;
    directProjectionHeaders=$direct.Count;retainedProjectionHeaders=$headers.Count;omittedProjectionHeaders=$discardedHeaders;
    lockSHA256=(Get-FileHash -LiteralPath "$work/Dependencies.lock" -Algorithm SHA256).Hash.ToLowerInvariant()}|ConvertTo-Json|Tee-Object -LiteralPath "$work/index-receipt.json"
