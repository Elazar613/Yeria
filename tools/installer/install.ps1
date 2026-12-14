# Yeria - installs for this Windows user only (no administrator needed):
# the program in %LOCALAPPDATA%\Programs\Yeria, shortcuts on the desktop and in the Start menu,
# "Open with" for PDF files, and an entry in Windows' "Installed apps" to remove it.
# Run by setup.exe (made by make_installer.ps1) from the folder it unpacks to.
$ErrorActionPreference = 'Stop'
# what happened, for 'Report a problem' when an installation goes wrong
try { Start-Transcript -Path (Join-Path $env:TEMP 'Yeria-install.log') -Force | Out-Null } catch {}
Add-Type -AssemblyName System.Windows.Forms
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$dest = Join-Path $env:LOCALAPPDATA 'Programs\Yeria'
$title = 'התקנת יריעה'
# Hebrew message boxes: right to left, aligned to the right
function Show-Msg([string]$text, [string]$buttons = 'OK', [string]$icon = 'Information') {
    $opts = [System.Windows.Forms.MessageBoxOptions]::RtlReading -bor [System.Windows.Forms.MessageBoxOptions]::RightAlign
    return [System.Windows.Forms.MessageBox]::Show($text, $title, $buttons, $icon, [System.Windows.Forms.MessageBoxDefaultButton]::Button1, $opts)
}
try {
    # a running Yeria holds its files: ask to close it
    while (Get-Process yeria -ErrorAction SilentlyContinue) {
        $a = (Show-Msg 'יריעה פתוחה. סגרו אותה (שמרו את העבודה) ולחצו "אישור" כדי להמשיך.' 'OKCancel' 'Information')
        if ($a -ne 'OK') { exit 1 }
    }
    if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
    New-Item -ItemType Directory -Force $dest | Out-Null
    Expand-Archive -Path (Join-Path $here 'yeria.zip') -DestinationPath $dest -Force
    Copy-Item (Join-Path $here 'uninstall.ps1') $dest -Force
    $exe = Join-Path $dest 'yeria.exe'

    # shortcuts
    $shell = New-Object -ComObject WScript.Shell
    foreach ($dir in @([Environment]::GetFolderPath('Desktop'), (Join-Path ([Environment]::GetFolderPath('Programs')) ''))) {
        $lnk = $shell.CreateShortcut((Join-Path $dir 'יריעה.lnk'))
        $lnk.TargetPath = $exe
        $lnk.WorkingDirectory = $dest
        $lnk.Description = 'יריעה - עריכת PDF'
        $lnk.Save()
    }

    # "Open with", "Edit with Yeria" on the right-click menu, and a place among the programs
    # that can be the default for PDF files - written by Yeria itself, the same way its
    # Preferences do it
    Start-Process -FilePath $exe -ArgumentList '--register' -Wait

    # Windows' list of installed apps
    $un = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Yeria'
    New-Item -Force $un | Out-Null
    $ver = (Get-Item $exe).VersionInfo.ProductVersion
    $size = [int]((Get-ChildItem $dest -Recurse -File | Measure-Object Length -Sum).Sum / 1KB)
    $props = @{
        DisplayName = 'יריעה (Yeria)'; DisplayVersion = "$ver"; Publisher = 'Yeria'; DisplayIcon = "$exe"
        InstallLocation = "$dest"; EstimatedSize = $size; NoModify = 1; NoRepair = 1
        UninstallString = "powershell.exe -NoProfile -ExecutionPolicy Bypass -File `"$dest\uninstall.ps1`""
    }
    foreach ($k in $props.Keys) {
        $type = if ($props[$k] -is [int]) { 'DWord' } else { 'String' }
        New-ItemProperty -Force $un -Name $k -PropertyType $type -Value $props[$k] | Out-Null
    }
    (Show-Msg "יריעה הותקנה.`n`nיש קיצור דרך בשולחן העבודה ובתפריט התחל. בלחיצה ימנית על קובץ PDF יש עכשיו `"ערוך עם יריעה`" (ב-Windows 11 תחת `"הצג אפשרויות נוספות`"), ויריעה מופיעה גם ב`"פתח באמצעות`".`n`nכדי שכל קובצי ה-PDF ייפתחו ביריעה: בתוך יריעה: עריכה > הגדרות." 'OK' 'Information') | Out-Null
    Start-Process $exe
} catch {
    (Show-Msg "ההתקנה לא הצליחה:`n$($_.Exception.Message)" 'OK' 'Error') | Out-Null
    exit 1
}
