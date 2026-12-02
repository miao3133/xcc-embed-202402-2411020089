param([string]$Keil='E:\Keil_v5\UV4\UV4.exe',[string]$Python='E:\Users\Administrator\AppData\Local\Programs\WorkBuddy\resources\vendor\python\python.exe')
$ErrorActionPreference='Stop'
$projectRoot=Split-Path $PSScriptRoot -Parent
$project=Join-Path $projectRoot 'MDK-ARM\Lab7_SerialWeb.uvprojx'
$log=Join-Path $projectRoot 'Evidence\keil_build.log'
if(!(Test-Path -LiteralPath $Keil)){throw "Keil not found: $Keil"}
New-Item -ItemType Directory -Path (Split-Path $log) -Force | Out-Null
Set-Content -LiteralPath $log -Value '' -Encoding ascii
$process=Start-Process -FilePath $Keil -ArgumentList ('-r "{0}" -o "{1}" -j0' -f $project,$log) -WorkingDirectory (Split-Path $project) -WindowStyle Hidden -PassThru -Wait
if(Test-Path -LiteralPath $log){Get-Content -LiteralPath $log}
if($process.ExitCode -gt 1 -or $process.ExitCode -lt 0){
 Add-Content -LiteralPath $log -Value "uVision process failed with exit code $($process.ExitCode)."
 if(!(Test-Path -LiteralPath $Python)){throw "uVision failed. Run Tools/build_arm.py with your Python installation."}
 Write-Output 'uVision failed to start/build; rebuilding with the same installed Keil ARM Compiler 6 tools.'
 & $Python -X utf8 (Join-Path $PSScriptRoot 'build_arm.py')
 if($LASTEXITCODE){throw 'ARM Compiler command-line build failed'}
 return
}
if(!(Select-String -LiteralPath $log -Pattern '0 Error\(s\)' -Quiet)){throw 'Build log does not confirm success'}
