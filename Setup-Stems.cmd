@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Setup-Stems.ps1"
set "BEATSAMPLER_RESULT=%errorlevel%"
pause
exit /b %BEATSAMPLER_RESULT%
