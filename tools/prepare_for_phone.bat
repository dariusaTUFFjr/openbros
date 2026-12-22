@echo off
setlocal
set SCRIPT_DIR=%~dp0
if "%~1"=="" (
  echo Usage: prepare_for_phone.bat "C:\GOG Games\Battle Brothers" [Arm64CacheDir] [OutZip]
  exit /b 1
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%SCRIPT_DIR%prepare_for_phone.ps1" -GameDir "%~1" -CacheDir "%~2" -OutZip "%~3"
exit /b %ERRORLEVEL%
