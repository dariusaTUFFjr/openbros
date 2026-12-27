@echo off
setlocal
set SCRIPT_DIR=%~dp0
if "%~1"=="" (
  echo Usage: prepare_for_phone.bat "C:\GOG Games\Battle Brothers" [Arm64CacheDir] [OutZip]
  exit /b 1
)
rem A \ before the closing quote would swallow the quote.
set "GAME=%~1"
if "%GAME:~-1%"=="\" set "GAME=%GAME:~0,-1%"
rem Without a cache folder of finished ARM64 code, translate the game now (needs WSL).
set TRANSLATE=
if "%~2"=="" set TRANSLATE=-RunWslCrossCompile
powershell -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT_DIR%prepare_for_phone.ps1" -GameDir "%GAME%" -CacheDir "%~2" -OutZip "%~3" %TRANSLATE%
exit /b %ERRORLEVEL%
