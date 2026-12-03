@echo off
setlocal
set "HERE=%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -Command "$s=New-Object -ComObject WScript.Shell; $d=[Environment]::GetFolderPath('Desktop'); $l=$s.CreateShortcut($d+'\Stokbrot Editor.lnk'); $l.TargetPath='%HERE%bin\stok_editor.exe'; $l.WorkingDirectory='%HERE%bin'; $l.IconLocation='%HERE%bin\stok_editor.exe,0'; $l.Save(); $l=$s.CreateShortcut($d+'\Stokbrot Manual.lnk'); $l.TargetPath='%HERE%Stokbrot_Engine_Manual.pdf'; $l.Save()"
echo.
echo   Shortcuts "Stokbrot Editor" and "Stokbrot Manual" are on your desktop.
pause
