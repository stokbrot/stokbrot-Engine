@echo off
setlocal
set "HERE=%~dp0"
set "GAMES=%USERPROFILE%\Documents\Stokbrot Games"
echo.
echo   STOKBROT ENGINE - new project
echo   -----------------------------
echo   The project is created in: %GAMES%
echo.
set /p NAME=  Name of your game (letters and digits, no spaces): 
if "%NAME%"=="" exit /b 1
if not exist "%GAMES%" mkdir "%GAMES%"
"%HERE%bin\stok_editor.exe" --new-project "%NAME%" --dir "%GAMES%"
if errorlevel 1 (
  echo.
  echo   Could not create the project. See the message above.
  pause
  exit /b 1
)
echo.
echo   Created %GAMES%\%NAME%
if defined STOK_NO_LAUNCH exit /b 0
start "" "%HERE%bin\stok_editor.exe" --project "%GAMES%\%NAME%"
