# Yeria - removes what install.ps1 added (the user's own settings and files stay).
Add-Type -AssemblyName System.Windows.Forms
$title = 'הסרת יריעה'
if ([System.Windows.Forms.MessageBox]::Show('להסיר את יריעה מהמחשב? המסמכים שלכם לא יימחקו.', $title, 'YesNo', 'Question') -ne 'Yes') { exit 1 }
Get-Process yeria -ErrorAction SilentlyContinue | Stop-Process -Force
$dest = Join-Path $env:LOCALAPPDATA 'Programs\Yeria'
foreach ($dir in @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('Programs'))) {
    Remove-Item -Force (Join-Path $dir 'יריעה.lnk') -ErrorAction SilentlyContinue
}
$cls = 'HKCU:\Software\Classes'
Remove-Item -Recurse -Force "$cls\Yeria.PDF", "$cls\Applications\yeria.exe" -ErrorAction SilentlyContinue
Remove-ItemProperty "$cls\.pdf\OpenWithProgids" -Name 'Yeria.PDF' -ErrorAction SilentlyContinue
Remove-Item -Recurse -Force 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Yeria' -ErrorAction SilentlyContinue
Remove-Item -Recurse -Force 'HKCU:\Software\Yeria\Capabilities' -ErrorAction SilentlyContinue
Remove-ItemProperty 'HKCU:\Software\RegisteredApplications' -Name 'Yeria' -ErrorAction SilentlyContinue
# this script is inside the folder: remove the folder a moment after it ends
Start-Process cmd.exe -WindowStyle Hidden -ArgumentList "/c timeout /t 2 >nul & rmdir /s /q `"$dest`""
[System.Windows.Forms.MessageBox]::Show('יריעה הוסרה.', $title, 'OK', 'Information') | Out-Null
