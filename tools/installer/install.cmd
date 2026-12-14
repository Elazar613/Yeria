@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" > "%TEMP%\Yeria-install-cmd.log" 2>&1
