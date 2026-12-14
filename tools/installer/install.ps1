# Yeria - installs for this Windows user only (no administrator needed):
# the program in %LOCALAPPDATA%\Programs\Yeria, shortcuts on the desktop and in the Start menu,
# "Open with" for PDF files, and an entry in Windows' "Installed apps" to remove it.
# Run by setup.exe (made by make_installer.ps1) from the folder it unpacks to.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$dest = Join-Path $env:LOCALAPPDATA 'Programs\Yeria'
$title = 'התקנת יריעה'
try {
    # a running Yeria holds its files: ask to close it
    while (Get-Process yeria -ErrorAction SilentlyContinue) {
        $a = [System.Windows.Forms.MessageBox]::Show('יריעה פתוחה. סגרו אותה (שמרו את העבודה) ולחצו "אישור" כדי להמשיך.', $title, 'OKCancel', 'Information')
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

    # "Open with" for PDF files (this user only; the default program is not changed)
    $cls = 'HKCU:\Software\Classes'
    New-Item -Force "$cls\Yeria.PDF\shell\open\command" | Out-Null
    Set-ItemProperty "$cls\Yeria.PDF" -Name '(default)' -Value 'PDF document (Yeria)'
    New-Item -Force "$cls\Yeria.PDF\DefaultIcon" | Out-Null
    Set-ItemProperty "$cls\Yeria.PDF\DefaultIcon" -Name '(default)' -Value "`"$exe`",0"
    Set-ItemProperty "$cls\Yeria.PDF\shell\open\command" -Name '(default)' -Value "`"$exe`" `"%1`""
    New-Item -Force "$cls\.pdf\OpenWithProgids" | Out-Null
    New-ItemProperty -Force "$cls\.pdf\OpenWithProgids" -Name 'Yeria.PDF' -PropertyType String -Value '' | Out-Null
    New-Item -Force "$cls\Applications\yeria.exe\SupportedTypes" | Out-Null
    New-ItemProperty -Force "$cls\Applications\yeria.exe\SupportedTypes" -Name '.pdf' -PropertyType String -Value '' | Out-Null
    New-Item -Force "$cls\Applications\yeria.exe\shell\open\command" | Out-Null
    Set-ItemProperty "$cls\Applications\yeria.exe\shell\open\command" -Name '(default)' -Value "`"$exe`" `"%1`""

    # known to Windows as a PDF program, so it can be chosen as the default in Settings > Apps > Default apps
    $cap = 'HKCU:\Software\Yeria\Capabilities'
    New-Item -Force "$cap\FileAssociations" | Out-Null
    Set-ItemProperty $cap -Name 'ApplicationName' -Value 'יריעה (Yeria)'
    Set-ItemProperty $cap -Name 'ApplicationDescription' -Value 'עריכת PDF, טפסים, חתימות והמרות'
    Set-ItemProperty "$cap\FileAssociations" -Name '.pdf' -Value 'Yeria.PDF'
    New-Item -Force 'HKCU:\Software\RegisteredApplications' | Out-Null
    Set-ItemProperty 'HKCU:\Software\RegisteredApplications' -Name 'Yeria' -Value 'Software\Yeria\Capabilities'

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
    [System.Windows.Forms.MessageBox]::Show('יריעה הותקנה. יש קיצור דרך בשולחן העבודה ובתפריט התחל, ואפשר לפתוח בה קובצי PDF דרך "פתח באמצעות".', $title, 'OK', 'Information') | Out-Null
    Start-Process $exe
} catch {
    [System.Windows.Forms.MessageBox]::Show("ההתקנה לא הצליחה:`n$($_.Exception.Message)", $title, 'OK', 'Error') | Out-Null
    exit 1
}
