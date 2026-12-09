#Requires -Version 7
param([Parameter(Mandatory)][string]$Ffmpeg,[Parameter(Mandatory)][string]$Output)
$ErrorActionPreference='Stop'
# Six 50-second sections give a captured video frame an unmistakable identity during a held drag.
$ffargs=@('-nostdin','-hide_banner','-loglevel','error','-n')
foreach($color in 'blue','red','lime','magenta','yellow','cyan'){
    $ffargs+=@('-f','lavfi','-i',"color=c=${color}:s=320x180:r=12:d=50")
}
$ffargs+=@('-f','lavfi','-i','anullsrc=r=48000:cl=stereo',
    '-filter_complex','[0:v][1:v][2:v][3:v][4:v][5:v]concat=n=6:v=1:a=0[v]',
    '-map','[v]','-map','6:a','-t','300','-c:v','libx264','-preset','veryfast','-g','24','-pix_fmt','yuv420p',
    '-c:a','aac','-b:a','32k','-movflags','+faststart',$Output)
& $Ffmpeg @ffargs
if($LASTEXITCODE){throw 'Failed to create the 300-second scrub fixture.'}
