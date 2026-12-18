# Builds Yeria-setup.exe for testers: a regular Windows setup wizard made with Inno Setup
# (free: winget install JRSoftware.InnoSetup). Usage: powershell -File tools\installer\make_installer.ps1 [-out <folder>]
param([string]$out = (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)))
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$dist = Join-Path $repo 'dist\Yeria'
if (-not (Test-Path (Join-Path $dist 'yeria.exe'))) { throw "Build and deploy first: build.bat Release deploy" }
$iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe") |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw "Inno Setup is missing: winget install JRSoftware.InnoSetup" }
$ver = (Select-String -Path (Join-Path $repo 'CMakeLists.txt') -Pattern 'project\(Yeria VERSION ([\d.]+)').Matches[0].Groups[1].Value
$outDir = [IO.Path]::GetFullPath($out)
& $iscc /Q "/DSrc=$dist" "/DOut=$outDir" "/DAppVer=$ver" (Join-Path $PSScriptRoot 'yeria.iss')
if ($LASTEXITCODE -ne 0) { throw "Inno Setup failed ($LASTEXITCODE)" }
$target = Join-Path $outDir 'Yeria-setup.exe'
"{0} ({1:N0} MB)" -f $target, ((Get-Item $target).Length / 1MB)
