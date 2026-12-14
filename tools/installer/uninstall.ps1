# Yeria - removes what install.ps1 added (the user's own settings and files stay).
Add-Type -AssemblyName System.Windows.Forms
$title = 'הסרת יריעה'
# Hebrew message boxes: right to left, aligned to the right
function Show-Msg([string]$text, [string]$buttons = 'OK', [string]$icon = 'Information') {
    $opts = [System.Windows.Forms.MessageBoxOptions]::RtlReading -bor [System.Windows.Forms.MessageBoxOptions]::RightAlign
    return [System.Windows.Forms.MessageBox]::Show($text, $title, $buttons, $icon, [System.Windows.Forms.MessageBoxDefaultButton]::Button1, $opts)
}
if ((Show-Msg 'להסיר את יריעה מהמחשב? המסמכים שלכם לא יימחקו.' 'YesNo' 'Question') -ne 'Yes') { exit 1 }
Get-Process yeria -ErrorAction SilentlyContinue | Stop-Process -Force
$dest = Join-Path $env:LOCALAPPDATA 'Programs\Yeria'
foreach ($dir in @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('Programs'))) {
    Remove-Item -Force (Join-Path $dir 'יריעה.lnk') -ErrorAction SilentlyContinue
}
# Yeria takes itself out of Windows' menus (the same entries it wrote)
if (Test-Path "$dest\yeria.exe") { Start-Process -FilePath "$dest\yeria.exe" -ArgumentList '--unregister' -Wait }
Remove-Item -Recurse -Force 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Yeria' -ErrorAction SilentlyContinue
# this script is inside the folder: remove the folder a moment after it ends
Start-Process cmd.exe -WindowStyle Hidden -ArgumentList "/c timeout /t 2 >nul & rmdir /s /q `"$dest`""
(Show-Msg 'יריעה הוסרה.' 'OK' 'Information') | Out-Null
