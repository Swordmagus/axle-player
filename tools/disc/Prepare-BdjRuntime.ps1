#Requires -Version 7
<#
Build-time only. The unmodified Temurin Windows x64 JRE archive and VLC's
two matching libbluray helper JARs are inputs, never repository contents.
The destination must be a new bdj directory adjacent to the runtime.
VerifyOnly checks an existing bundle without writing it.
#>
[CmdletBinding(DefaultParameterSetName='Build')]
param(
    [Parameter(Mandatory)][string]$ReleaseRoot,
    [Parameter(Mandatory,ParameterSetName='Build')][string]$JreZip,
    [Parameter(Mandatory,ParameterSetName='Build')][string]$VlcAccess,
    [Parameter(Mandatory,ParameterSetName='Verify')][switch]$VerifyOnly
)
$ErrorActionPreference='Stop'
$root=(Resolve-Path -LiteralPath $ReleaseRoot).Path
$to=Join-Path $root 'bdj'
if($to -match '[^\x20-\x7e]|;' -or ($to+'/jre/bin/server/jvm.dll').Length -ge 260){
    throw 'libbluray requires a shorter local ASCII path without semicolons.'
}
$locked=Import-Csv -LiteralPath "$PSScriptRoot/bdj-files.csv"
function Test-BdjBundle([string]$Folder){
    $items=@(Get-ChildItem -LiteralPath $Folder -Force -Recurse)
    if((Get-Item -LiteralPath $Folder).LinkType -or @($items|Where-Object LinkType).Count -or
       @($items|Where-Object {!$_.PSIsContainer}).Count -ne $locked.Count){
        throw 'Unexpected files or links in BD-J runtime.'
    }
    foreach($entry in $locked){
        $p=Join-Path $Folder $entry.path
        if((Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash -ne $entry.hash){throw "Changed BD-J dependency $($entry.path)"}
    }
    $sig=Get-AuthenticodeSignature -LiteralPath "$Folder/jre/bin/server/jvm.dll"
    if($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch 'CN=Eclipse Foundation,'){
        throw 'JVM publisher verification failed.'
    }
}
if(!$VerifyOnly){
    if(Test-Path -LiteralPath $to){throw 'A bdj directory already exists. Use -VerifyOnly to inspect it.'}
    $zip=(Resolve-Path -LiteralPath $JreZip).Path
    if((Get-FileHash -LiteralPath $zip).Hash -ne '739D8F2FD286DC2736D55CC8C9260980BAEFD275AD48CDA242335BB0F08E0795'){
        throw 'Expected Temurin JRE 17.0.21.1+2 x64 Windows zip.'
    }
    $temp=New-Item -ItemType Directory -Path (Join-Path $root ('prepare-bdj-'+[guid]::NewGuid().ToString('N')))
    $bundle=New-Item -ItemType Directory -Path "$temp/bdj"
    [IO.Compression.ZipFile]::ExtractToDirectory($zip,"$temp/unpacked")
    $jre=@(Get-ChildItem -LiteralPath "$temp/unpacked" -Directory)
    if($jre.Count -ne 1 -or $jre[0].LinkType -or !$jre[0].FullName.StartsWith($temp.FullName+'\') -or
       !$bundle.FullName.StartsWith($temp.FullName+'\')){throw 'Unexpected archive layout.'}
    Move-Item -LiteralPath $jre[0].FullName -Destination "$bundle/jre"
    foreach($file in $locked|Where-Object path -like '*.jar'){
        Copy-Item -LiteralPath (Join-Path $VlcAccess $file.path) -Destination $bundle.FullName
    }
    Test-BdjBundle $bundle.FullName
    if($to -ne (Join-Path $root 'bdj') -or (Test-Path -LiteralPath $to)){throw 'Destination changed.'}
    [IO.Directory]::Move($bundle.FullName,$to)
}
Test-BdjBundle $to
Write-Output "Verified $($locked.Count) BD-J dependencies and the JVM publisher."
