# Exercised exclusively under the launcher's private test root. Never touch
# configured player locations or use the current user's actual video library.
$root=Wait-AccessiblePlayer 'Music library'
$button=[System.Windows.Automation.ControlType]::Button
$empty=[IO.Directory]::CreateDirectory((Join-Path $folder 'Empty')).FullName
$missing=Join-Path $folder 'Unavailable'
$null=Invoke-Control 'Video library'
$null=Wait-For {Find-Control 'Alpha' -Enabled} 'the initial readable directory'
$null=Wait-For {Find-Control 'Bravo' -Enabled} 'the second initial readable directory'
function Refresh-Roots([string[]]$locations){
    if((Find-Control 'Dismiss error')){$null=Invoke-Control 'Dismiss error' -Type $button}
    $null=Invoke-Control 'Settings'
    $null=Wait-For {Find-Control 'Refresh libraries' -Enabled} 'the library settings'
    $rows=@("H`t1")
    foreach($location in $locations){$rows+="D`t$location"}
    [IO.File]::WriteAllLines($libraryFile,$rows,[Text.UTF8Encoding]::new($false))
    $null=Invoke-Control 'Refresh'
    $null=Invoke-Control 'Video library'
}
function Assert-Alert([string]$name,[int]$count,[bool]$truncated) {
    $suffix=if($truncated){'The scan reached its limit. Choose fewer or smaller folders.'}else{'Check folder access or reconnect the drive and refresh.'}
    $text="Showing partial library results. Unavailable locations: $count. $suffix"
    $alert=Wait-For {Find-Control $text} "$name library warning"
    $rect=$alert.Current.BoundingRectangle
    if($rect.IsEmpty -or $rect.Width -le 0 -or $rect.Height -le 0){throw 'The library warning is not visible'}
    $proof.checks.Add("$name displayed the expected warning")
}
Refresh-Roots @($empty)
$null=Wait-For {(Find-Control 'Add folder' -Enabled) -and !(Find-Control 'Alpha')} 'the empty video action'
if(Find-Control 'Dismiss error'){throw 'A readable empty root reported a failure'}
$proof.checks.Add('Empty folder offers Add folder with no warning')
Refresh-Roots @($missing)
Assert-Alert 'Missing' 1 $false
$null=Wait-For {Find-Control 'Add folder' -Enabled} 'the add folder action on an unavailable location'
Refresh-Roots @($video,$missing)
Assert-Alert 'Mixed' 1 $false
$null=Wait-For {Find-Control 'Zulu' -Enabled} 'readable entries alongside inaccessible ones'
$proof.checks.Add('The readable entries survived a missing second folder')
# The limit counts stored folder records even when they refer to one root.
Refresh-Roots (@($video)*257)
Assert-Alert 'Truncated' 0 $true
$null=Wait-For {Find-Control 'Alpha' -Enabled} 'readable entries after truncation'
Refresh-Roots @($secondVideo)
$null=Wait-For {(Find-Control 'Bravo' -Enabled) -and !(Find-Control 'Alpha')} 'successful recovery and removal of stale entries'
if(Find-Control 'Dismiss error'){throw 'A stale warning survived recovery'}
$proof.checks.Add('Refresh restored the available location without a stale warning')
