# The caller opens a deliberately malformed Matroska in a fresh private profile.
$button=[System.Windows.Automation.ControlType]::Button
$menuItem=[System.Windows.Automation.ControlType]::MenuItem
$directory=Join-Path $profile 'userdata/diagnostics'
$expectedEvent=if($backend -eq 'vlc'){'worker-launch'}else{'source-rejected'}
$root=Wait-AccessiblePlayer 'View'
$null=Wait-For {
    $paths=@(Get-ChildItem -LiteralPath $directory -Filter 'report-??.jsonl' -File -ErrorAction SilentlyContinue)
    if($paths.Count){Select-String -LiteralPath $paths.FullName -SimpleMatch ('"event":"'+$expectedEvent+'"') -Quiet}
} 'a native error observed on the malformed fixture' 18000
function Read-ReportPanel([switch]$Escape) {
    $folderButton=Wait-For {Find-Control 'Open report folder' -Type $button -Enabled} 'the report panel actions'
    $group=[System.Windows.Automation.ControlType]::Group
    $condition=[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ControlTypeProperty,$group)
    $null=Wait-For {
        foreach($tree in Get-PlayerTrees){
            foreach($entry in $tree.FindAll([System.Windows.Automation.TreeScope]::Subtree,$condition)){
                if($entry.Current.Name.Contains($expectedEvent) -and $entry.Current.ProcessId -eq $player.Id){return $true}
            }
        }
    } 'the native failure in the themed dialog'
    if($Escape){Send-OwnedKey 0x1b}
    else{
        $closeMatch=[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::NameProperty,'Close')
        $scope=[System.Windows.Automation.TreeWalker]::ControlViewWalker.GetParent($folderButton)
        $invoked=$false
        while($scope -and !$invoked -and $scope.Current.ProcessId -eq $player.Id){
            foreach($close in $scope.FindAll([System.Windows.Automation.TreeScope]::Descendants,$closeMatch)){
                $action=$null
                if($close.Current.ControlType -eq $button -and $close.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern,[ref]$action)){
                    $action.Invoke();$invoked=$true;break
                }
            }
            $scope=[System.Windows.Automation.TreeWalker]::ControlViewWalker.GetParent($scope)
        }
        if(!$invoked){throw 'Missing accessible Close action in the bug report.'}
    }
    $null=Wait-For {!(Find-Control 'Open report folder' -Type $button)} 'closing the report dialog'
}
$null=Invoke-Control 'View'
$null=Invoke-Control 'Bug reports' -Type $menuItem
Read-ReportPanel
$proof.checks.Add('View opens the themed bug report and displays the actual native failure')
$null=Invoke-Control 'Back' -Type $button
$null=Invoke-Control 'Settings'
$null=Invoke-Control 'Bug reports' -Type $button
Read-ReportPanel -Escape
$proof.checks.Add('Library Settings opens the same report and returns keyboard control')
$null=Wait-For {
    $paths=@(Get-ChildItem -LiteralPath $directory -Filter 'report-??.jsonl' -File)
    @(Select-String -LiteralPath $paths.FullName -SimpleMatch '"event":"heartbeat"').Count -ge 2
} 'two independent ten-second heartbeat writes' 24000
$proof.checks.Add('The open app persisted two ten-second checks')
