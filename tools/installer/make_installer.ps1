# Builds setup.exe for testers with IExpress (part of Windows): one file that unpacks the
# program and runs install.ps1. Usage: powershell -File tools\installer\make_installer.ps1 [-out <folder>]
param([string]$out = (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'Yeria-setup.exe'))
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$dist = Join-Path $repo 'dist\Yeria'
if (-not (Test-Path (Join-Path $dist 'yeria.exe'))) { throw "Build and deploy first: build.bat Release deploy" }
$work = Join-Path $env:TEMP ('yeria-setup-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $work | Out-Null
try {
    # the program goes in one zip (IExpress keeps no folders)
    Compress-Archive -Path (Join-Path $dist '*') -DestinationPath (Join-Path $work 'yeria.zip')
    foreach ($f in 'install.ps1', 'uninstall.ps1', 'install.cmd') { Copy-Item (Join-Path $PSScriptRoot $f) $work }
    $target = [IO.Path]::GetFullPath($out)
    $sed = @"
[Version]
Class=IEXPRESS
SEDVersion=3
[Options]
PackagePurpose=InstallApp
ShowInstallProgramWindow=0
HideExtractAnimation=0
UseLongFileName=1
InsideCompressed=0
CAB_FixedSize=0
CAB_ResvCodeSigning=0
RebootMode=N
InstallPrompt=
DisplayLicense=
FinishMessage=
TargetName=$target
FriendlyName=Yeria
AppLaunched=cmd.exe /c install.cmd
PostInstallCmd=<None>
AdminQuietInstCmd=
UserQuietInstCmd=
SourceFiles=SourceFiles
[Strings]
FILE0="yeria.zip"
FILE1="install.ps1"
FILE2="uninstall.ps1"
FILE3="install.cmd"
[SourceFiles]
SourceFiles0=$work\
[SourceFiles0]
%FILE0%=
%FILE1%=
%FILE2%=
%FILE3%=
"@
    $sedPath = Join-Path $work 'yeria.sed'
    Set-Content -Path $sedPath -Value $sed -Encoding ASCII
    $p = Start-Process "$env:windir\System32\iexpress.exe" -ArgumentList '/N', '/Q', $sedPath -Wait -PassThru
    if (-not (Test-Path $target)) { throw "IExpress did not make $target (exit $($p.ExitCode))" }
    "{0} ({1:N0} MB)" -f $target, ((Get-Item $target).Length / 1MB)
} finally {
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
